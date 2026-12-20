/*
 * test_chipset_host.c
 *
 * Native macOS host verification suite for XpVtx's portable Virtual PC Chipset
 * (pc_chipset.c) and Display Compositor (vga_render.c).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include "../include/pc_machine.h"

static uint8_t gFakeHdd[1024 * 512];
static uint8_t gFakeIso[64 * 2048];
static int gRemapCalls = 0;

static void on_remap(void *ctx) {
    (void)ctx;
    gRemapCalls++;
}

static int mem_hdd_io(void *ctx, uint64_t off, uint32_t len, void *buf, int is_write) {
    (void)ctx;
    if (off + len > sizeof(gFakeHdd)) return -1;
    if (is_write) memcpy(gFakeHdd + off, buf, len);
    else          memcpy(buf, gFakeHdd + off, len);
    return 0;
}

static int mem_cd_io(void *ctx, uint64_t off, uint32_t len, void *buf, int is_write) {
    (void)ctx;
    if (is_write || off + len > sizeof(gFakeIso)) return -1;
    memcpy(buf, gFakeIso + off, len);
    return 0;
}

static uint32_t pci_cfg_read32(PC_MACHINE *m, uint8_t dev, uint8_t fn, uint8_t reg) {
    uint32_t addr = 0x80000000U | ((uint32_t)dev << 11) | ((uint32_t)fn << 8) | (reg & 0xFCU);
    pc_io_write(m, 0x0CF8, 4, addr);
    return pc_io_read(m, 0x0CFC, 4);
}

static void pci_cfg_write32(PC_MACHINE *m, uint8_t dev, uint8_t fn, uint8_t reg, uint32_t val) {
    uint32_t addr = 0x80000000U | ((uint32_t)dev << 11) | ((uint32_t)fn << 8) | (reg & 0xFCU);
    pc_io_write(m, 0x0CF8, 4, addr);
    pc_io_write(m, 0x0CFC, 4, val);
}

int main(void) {
    printf("=== XpVtx Virtual PC Chipset & VGA/VBE Renderer Verification ===\n");

    uint32_t ram_sz = 64U * 1024U * 1024U;
    uint8_t *ram     = calloc(1, ram_sz);
    uint8_t *bios    = calloc(1, BIOS_ROM_SIZE);
    uint8_t *vgabios = calloc(1, VGABIOS_ROM_SIZE);
    uint8_t *planes  = calloc(1, 4 * VGA_PLANE_SIZE);
    uint8_t *lfb     = calloc(1, VBE_VRAM_SIZE);
    uint32_t *gop    = calloc(1280 * 720, sizeof(uint32_t));
    assert(ram && bios && vgabios && planes && lfb && gop);

    /* Put reset jump signature at top of SeaBIOS */
    bios[BIOS_ROM_SIZE - 16] = 0xEA;
    vgabios[0] = 0x55; vgabios[1] = 0xAA;

    for (size_t i = 0; i < sizeof(gFakeHdd); i++) gFakeHdd[i] = (uint8_t)((i * 7 + 3) & 0xFF);
    gFakeHdd[510] = 0x55; gFakeHdd[511] = 0xAA;
    for (size_t i = 0; i < sizeof(gFakeIso); i++) gFakeIso[i] = (uint8_t)((i * 13 + 9) & 0xFF);

    static PC_MACHINE pc;
    pc_machine_init(&pc, ram, ram_sz, bios, vgabios, planes, lfb);
    pc.OnEptRemap = on_remap;
    pc_machine_attach_hdd(&pc, sizeof(gFakeHdd) / 512, mem_hdd_io, NULL);
    pc_machine_attach_cdrom(&pc, sizeof(gFakeIso) / 2048, mem_cd_io, NULL);

    /* 1. Verify PCI Device IDs & Dynamic BAR Sizing / Relocation (just like SeaBIOS!) */
    assert(pci_cfg_read32(&pc, 0, 0, 0x00) == 0x12378086U); /* i440FX */
    assert(pci_cfg_read32(&pc, 1, 0, 0x00) == 0x70008086U); /* PIIX3 ISA */
    assert(pci_cfg_read32(&pc, 1, 1, 0x00) == 0x70108086U); /* PIIX3 BM-IDE */
    assert(pci_cfg_read32(&pc, 1, 3, 0x00) == 0x71138086U); /* PIIX4 ACPI PM */
    assert(pci_cfg_read32(&pc, 2, 0, 0x00) == 0x11111234U); /* Bochs StdVGA */

    /* Size BAR0 (16 MB prefetchable) and relocate to 0xFD000000 */
    pci_cfg_write32(&pc, 2, 0, 0x10, 0xFFFFFFFFU);
    assert(pci_cfg_read32(&pc, 2, 0, 0x10) == 0xFF000008U);
    pci_cfg_write32(&pc, 2, 0, 0x10, 0xFD000008U);
    assert(pc.VbeLfbGpa == 0xFD000000U);

    /* Size BAR6 Expansion ROM (64 KB) and map at 0xFEBE0001 */
    pci_cfg_write32(&pc, 2, 0, 0x30, 0xFFFFF800U);
    assert(pci_cfg_read32(&pc, 2, 0, 0x30) == 0xFFFF0000U);
    pci_cfg_write32(&pc, 2, 0, 0x30, 0xFEBE0001U);
    assert(pc.VgaRomMapped == 1 && pc.VgaRomGpa == 0xFEBE0000U);
    assert(gRemapCalls >= 2);
    printf("[OK] PCI Config Space, i440FX/PIIX3/PIIX4/StdVGA BAR sizing & dynamic EPT remap\n");

    /* 2. Verify ATA PIO IDENTIFY + READ + WRITE + PIIX3 Bus-Master DMA PRDT */
    pc_io_write(&pc, 0x1F6, 1, 0xE0); /* Master LBA */
    pc_io_write(&pc, 0x1F7, 1, 0xEC); /* IDENTIFY */
    assert((pc_io_read(&pc, 0x1F7, 1) & 0x08) != 0);
    uint16_t id_words[256];
    for (int i = 0; i < 256; i++) id_words[i] = (uint16_t)pc_io_read(&pc, 0x1F0, 2);
    assert(id_words[60] == (sizeof(gFakeHdd) / 512));

    /* Bus-Master IDE DMA Read of 2 sectors (LBA 0..1) into Guest RAM 0x20000 */
    uint32_t prdt_gpa = 0x18000U;
    *(uint32_t *)(ram + prdt_gpa + 0) = 0x00020000U; /* Target GPA */
    *(uint32_t *)(ram + prdt_gpa + 4) = 0x80000400U; /* 1024 bytes + EOT */
    pc_io_write(&pc, pc.BmIdeIoBase + 4, 4, prdt_gpa);
    pc_io_write(&pc, pc.BmIdeIoBase + 0, 1, 0x08);   /* DMA Write-to-RAM direction */
    pc_io_write(&pc, 0x1F2, 1, 2);
    pc_io_write(&pc, 0x1F3, 1, 0);
    pc_io_write(&pc, 0x1F4, 1, 0);
    pc_io_write(&pc, 0x1F5, 1, 0);
    pc_io_write(&pc, 0x1F6, 1, 0xE0);
    pc_io_write(&pc, 0x1F7, 1, 0xC8);                /* READ DMA */
    pc_io_write(&pc, pc.BmIdeIoBase + 0, 1, 0x09);   /* Start BM-IDE! */
    assert(memcmp(ram + 0x20000U, gFakeHdd, 1024) == 0);
    printf("[OK] PIIX3 ATA PIO IDENTIFY + Bus-Master PRDT DMA transfers\n");

    /* 3. Verify ATAPI Packet CD-ROM READ(10) on Secondary Master (0x170) */
    pc_io_write(&pc, 0x176, 1, 0xA0);
    pc_io_write(&pc, 0x174, 1, 0x00);
    pc_io_write(&pc, 0x175, 1, 0x08); /* 2048 byte limit */
    pc_io_write(&pc, 0x177, 1, 0xA0); /* ATAPI PACKET */
    uint8_t cdb[12] = { 0x28, 0, 0, 0, 0, 2, 0, 0, 1, 0, 0, 0 }; /* READ(10) LBA=2, Count=1 */
    for (int i = 0; i < 6; i++) pc_io_write(&pc, 0x170, 2, *(uint16_t *)(cdb + i * 2));
    uint8_t cd_sec[2048];
    for (int i = 0; i < 1024; i++) *(uint16_t *)(cd_sec + i * 2) = (uint16_t)pc_io_read(&pc, 0x170, 2);
    assert(memcmp(cd_sec, gFakeIso + 2 * 2048, 2048) == 0);
    printf("[OK] ATAPI CD-ROM Packet READ(10) 2048-byte sector transfer\n");

    /* 4. Verify 8259A PIC + PIT IRQ0 + CMOS RTC Periodic IRQ8 + ACPI PM Timer */
    /* Initialize Master PIC at vector 0x20, Slave PIC at vector 0x28 */
    pc_io_write(&pc, 0x20, 1, 0x11); pc_io_write(&pc, 0x21, 1, 0x20);
    pc_io_write(&pc, 0x21, 1, 0x04); pc_io_write(&pc, 0x21, 1, 0x01);
    pc_io_write(&pc, 0x21, 1, 0xFA); /* Unmask IRQ0 + IRQ2(cascade) */
    pc_io_write(&pc, 0xA0, 1, 0x11); pc_io_write(&pc, 0xA1, 1, 0x28);
    pc_io_write(&pc, 0xA1, 1, 0x02); pc_io_write(&pc, 0xA1, 1, 0x01);
    pc_io_write(&pc, 0xA1, 1, 0xFE); /* Unmask Slave IRQ0 (RTC IRQ8 -> vec 0x28) */

    /* Enable CMOS Status B PIE (bit 6) like Windows XP HalInitSystem */
    pc_io_write(&pc, 0x70, 1, 0x0B);
    pc_io_write(&pc, 0x71, 1, 0x42);

    uint32_t pm0 = pc_io_read(&pc, 0x608, 4);
    pc_tick_timers(&pc, 60000ULL); /* Advance 60 ms */
    uint32_t pm1 = pc_io_read(&pc, 0x608, 4);
    assert(pm1 > pm0 + 200000U);   /* ~214,772 ticks at 3.579545 MHz */
    assert(pc_has_pending_irq(&pc));
    int vec1 = pc_ack_pending_irq(&pc);
    assert(vec1 == 0x20); /* IRQ0 highest priority */
    pc_io_write(&pc, 0x20, 1, 0x20); /* EOI master */
    int vec2 = pc_ack_pending_irq(&pc);
    assert(vec2 == 0x28); /* RTC IRQ8 via slave cascade! */
    pc_io_write(&pc, 0xA0, 1, 0x20);
    pc_io_write(&pc, 0x20, 1, 0x20);
    printf("[OK] Dual 8259A PIC, PIT IRQ0, RTC Periodic IRQ8 (XP HAL), and 3.58 MHz ACPI PM_TMR\n");

    /* 5. Verify IOAPIC + Local APIC IRQ0 -> GSI 2 ISO Redirection */
    pc_io_write(&pc, 0x21, 1, 0xFF); /* Mask legacy 8259A */
    pc_io_write(&pc, 0xA1, 1, 0xFF);
    /* Program IOAPIC GSI 2 -> vector 0xD1 */
    pc_mmio_write(&pc, 0xFEC00000ULL, 4, 0x10U + 2U * 2U);
    pc_mmio_write(&pc, 0xFEC00010ULL, 4, 0x000000D1U);
    pc_mmio_write(&pc, 0xFEC00000ULL, 4, 0x10U + 2U * 2U + 1U);
    pc_mmio_write(&pc, 0xFEC00010ULL, 4, 0x00000000U);
    pc_tick_timers(&pc, 120000ULL);
    assert(pc_ack_pending_irq(&pc) == 0xD1);
    pc_mmio_write(&pc, 0xFEE000B0ULL, 4, 0); /* LAPIC EOI */
    printf("[OK] IOAPIC (IRQ0->GSI2 override) + Local APIC vector delivery & EOI\n");

    /* 6. Verify Planar VGA 4-Plane Write Mode 2 (Windows XP 640x480x16 boot splash!) + VBE Render */
    pc_io_write(&pc, 0x3C4, 1, 0x02); pc_io_write(&pc, 0x3C5, 1, 0x0F); /* Map Mask: all 4 planes */
    pc_io_write(&pc, 0x3C4, 1, 0x04); pc_io_write(&pc, 0x3C5, 1, 0x06); /* Planar (Chain-4 off) */
    pc_io_write(&pc, 0x3CE, 1, 0x06); pc_io_write(&pc, 0x3CF, 1, 0x05); /* Graphics + A0000 64KB */
    assert(pc.PlanarA0000Active == 1);
    pc_io_write(&pc, 0x3CE, 1, 0x05); pc_io_write(&pc, 0x3CF, 1, 0x02); /* Write Mode 2 */
    pc_io_write(&pc, 0x3CE, 1, 0x08); pc_io_write(&pc, 0x3CF, 1, 0xAA);    /* Bit mask 10101010 */
    pc_mmio_write(&pc, 0xA0000ULL, 1, 0x0CU); /* Color 12 (Light Red = planes 2 & 3) */
    assert(planes[0 * VGA_PLANE_SIZE + 0] == 0x00);
    assert(planes[2 * VGA_PLANE_SIZE + 0] == 0xAA);
    assert(planes[3 * VGA_PLANE_SIZE + 0] == 0xAA);

    pc_render_frame(&pc, gop, 1280, 720, 1280, 0, "XpVtx Unit Test HUD");

    /* Switch to Bochs VBE 1024x768x32bpp and render */
    pc_io_write(&pc, 0x01CE, 2, VBE_DISPI_INDEX_XRES);   pc_io_write(&pc, 0x01CF, 2, 1024);
    pc_io_write(&pc, 0x01CE, 2, VBE_DISPI_INDEX_YRES);   pc_io_write(&pc, 0x01CF, 2, 768);
    pc_io_write(&pc, 0x01CE, 2, VBE_DISPI_INDEX_BPP);    pc_io_write(&pc, 0x01CF, 2, 32);
    pc_io_write(&pc, 0x01CE, 2, VBE_DISPI_INDEX_ENABLE); pc_io_write(&pc, 0x01CF, 2, 0x41);
    ((uint32_t *)lfb)[0] = 0x003388FFU;
    pc_render_frame(&pc, gop, 1280, 720, 1280, 0, "XpVtx VBE 1024x768x32");
    printf("[OK] Planar VGA 4-Plane Latch Engine + Bochs VBE 1024x768x32 + HUD Compositor\n");

    /* 7. Verify i8042 PS/2 Windows XP i8042prt init sequence:
     *    - Mask CmdByte IRQs & disable KBD/AUX -> stale byte in OBF -> unmask CmdByte + IOAPIC GSI 1 & 12
     *    - Verify rising-edge IRQ1 & IRQ12 delivery, translated 0xF2 ID (0xAB 0x41), and IntelliMouse wheel! */
    pc_io_write(&pc, 0x64, 1, 0xAD); /* Disable KBD */
    pc_io_write(&pc, 0x64, 1, 0xA7); /* Disable AUX */
    pc_io_write(&pc, 0x64, 1, 0x60); pc_io_write(&pc, 0x60, 1, 0x40); /* Translate on, IRQ1=0, IRQ12=0 */
    /* Program IOAPIC GSI 1 -> vec 0x91 (masked initially), GSI 12 -> vec 0x92 (masked initially) */
    pc_mmio_write(&pc, 0xFEC00000ULL, 4, 0x10U + 1U * 2U);     pc_mmio_write(&pc, 0xFEC00010ULL, 4, 0x00010091U);
    pc_mmio_write(&pc, 0xFEC00000ULL, 4, 0x10U + 12U * 2U);    pc_mmio_write(&pc, 0xFEC00010ULL, 4, 0x00010092U);

    /* Send keyboard 0xF2 Identify while IRQs masked -> automatically enables KBD clock & returns FA AB 41 */
    pc_io_write(&pc, 0x60, 1, 0xF2);
    assert(pc_io_read(&pc, 0x60, 1) == 0xFA);
    assert(pc_io_read(&pc, 0x60, 1) == 0xAB);
    /* Leave 0x41 unread in OBF=1, then enable IRQ1 & IRQ12 in CmdByte AND unmask IOAPIC GSI 1 & 12! */
    assert((pc_io_read(&pc, 0x64, 1) & 0x01) == 0x01);
    pc_io_write(&pc, 0x64, 1, 0x60); pc_io_write(&pc, 0x60, 1, 0x47);
    pc_mmio_write(&pc, 0xFEC00000ULL, 4, 0x10U + 1U * 2U);     pc_mmio_write(&pc, 0xFEC00010ULL, 4, 0x00000091U);
    pc_mmio_write(&pc, 0xFEC00000ULL, 4, 0x10U + 12U * 2U);    pc_mmio_write(&pc, 0xFEC00010ULL, 4, 0x00000092U);
    assert(pc_ack_pending_irq(&pc) == 0x91); /* Must NOT deadlock when OBF was already 1! */
    assert(pc_io_read(&pc, 0x60, 1) == 0x41);
    pc_mmio_write(&pc, 0xFEE000B0ULL, 4, 0);

    /* IntelliMouse 200 -> 100 -> 80 knock + Enable Reporting (0xF4) + Mouse Packet IRQ12 */
    const uint8_t mseq[] = { 0xF3, 200, 0xF3, 100, 0xF3, 80, 0xF2, 0xF4 };
    for (size_t i = 0; i < sizeof(mseq); i++) {
        pc_io_write(&pc, 0x64, 1, 0xD4);
        pc_io_write(&pc, 0x60, 1, mseq[i]);
        assert(pc_ack_pending_irq(&pc) == 0x92);
        assert(pc_io_read(&pc, 0x60, 1) == 0xFA);
        pc_mmio_write(&pc, 0xFEE000B0ULL, 4, 0);
        if (mseq[i] == 0xF2) {
            assert(pc_ack_pending_irq(&pc) == 0x92);
            assert(pc_io_read(&pc, 0x60, 1) == 0x03); /* IntelliMouse wheel ID = 3! */
            pc_mmio_write(&pc, 0xFEE000B0ULL, 4, 0);
        }
    }
    pc_ps2_push_mouse_ex(&pc, 12, -5, -1, 1);
    for (int b = 0; b < 4; b++) {
        assert(pc_ack_pending_irq(&pc) == 0x92);
        (void)pc_io_read(&pc, 0x60, 1);
        pc_mmio_write(&pc, 0xFEE000B0ULL, 4, 0);
    }
    /* Flood AuxBuf with 200 packets without draining and verify atomic whole-packet framing (no partial packet)! */
    for (int i = 0; i < 200; i++) pc_ps2_push_mouse_ex(&pc, 7, -3, 0, 0);
    int drained = 0;
    while (pc.Ps2.Status & 0x01U) {
        if (drained % 4 == 0) assert((pc_io_read(&pc, 0x60, 1) & 0x08U) == 0x08U); /* Byte 0 sync bit! */
        else                  (void)pc_io_read(&pc, 0x60, 1);
        drained++;
        if (pc_has_pending_irq(&pc)) { (void)pc_ack_pending_irq(&pc); pc_mmio_write(&pc, 0xFEE000B0ULL, 4, 0); }
    }
    assert(drained > 0 && (drained % 4) == 0);
    printf("[OK] i8042 PS/2 IRQ1/IRQ12 OBF/IOAPIC unmask sync, translated 0xF2, and atomic packet framing\n");

    printf("=== ALL XPVTX CHIPSET & RENDERER TESTS PASSED! ===\n");
    free(ram); free(bios); free(vgabios); free(planes); free(lfb); free(gop);
    return 0;
}
