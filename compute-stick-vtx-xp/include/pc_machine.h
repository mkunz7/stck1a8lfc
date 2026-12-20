#ifndef PC_MACHINE_H
#define PC_MACHINE_H

#include <stdint.h>
#include <stddef.h>

/* =========================================================================
 * Portable Legacy PC Virtual Chipset Model (i440FX + PIIX3/PIIX4 + Bochs VBE)
 * Shared by macOS host unit tests and Bare-Metal UEFI VT-x + EPT Hypervisor.
 * ========================================================================= */

#define VGA_PLANE_SIZE    (64U * 1024U)          /* 4 planes x 64 KB = 256 KB */
#define VBE_VRAM_SIZE     (16U * 1024U * 1024U)  /* 16 MB Linear Framebuffer */
#define BIOS_ROM_SIZE     (256U * 1024U)         /* 256 KB SeaBIOS */
#define VGABIOS_ROM_SIZE  (64U * 1024U)          /* 64 KB padded SeaVGABIOS */

typedef int (*DISK_IO_FN)(void *ctx, uint64_t byte_offset, uint32_t byte_len, void *buf, int is_write);
typedef void (*EPT_REMAP_FN)(void *ctx);

/* 8259A Single PIC State */
typedef struct {
    uint8_t Imr;        /* Interrupt Mask Register */
    uint8_t Irr;        /* Interrupt Request Register */
    uint8_t Isr;        /* In-Service Register */
    uint8_t VectorBase; /* ICW2 vector offset (e.g. 0x08 / 0x70, then 0x30 / 0x38 in NT) */
    uint8_t IcwStep;
    uint8_t Icw1;
    uint8_t Icw3;
    uint8_t Icw4;
    uint8_t ReadIsr;    /* OCW3: 1 = read ISR, 0 = read IRR */
    uint8_t AutoEoi;
    uint8_t Elcr;       /* Edge/Level Control Register (0x4D0 / 0x4D1) */
} PIC8259;

/* 8254 PIT Channel State */
typedef struct {
    uint16_t Reload;
    uint16_t Latch;
    uint8_t  Mode;
    uint8_t  AccessMode; /* 1=lobyte, 2=hibyte, 3=lo/hi */
    uint8_t  RwFlip;
    uint8_t  Latched;
    uint8_t  Bcd;
    uint8_t  OutPin;
    uint64_t StartTick1193182; /* Timestamp in 1.193182 MHz PIT ticks */
} PIT_CHAN;

/* ATA / ATAPI Drive State */
typedef struct {
    int       Present;
    int       IsCdrom;
    uint64_t  TotalSectors; /* 512B sectors for HDD, 2048B sectors for CD-ROM */
    DISK_IO_FN IoFn;
    void     *IoCtx;
} IDE_DRIVE;

/* IDE Channel (Primary 0x1F0 / Secondary 0x170) */
typedef struct {
    IDE_DRIVE Drives[2];
    uint8_t   DriveSel;     /* 0 or 1 */
    uint8_t   Status;       /* BSY|DRDY|DF|DSC|DRQ|ERR */
    uint8_t   Error;
    uint8_t   Feature;
    uint8_t   SecCount;
    uint8_t   SecNum;
    uint8_t   CylLow;
    uint8_t   CylHigh;
    uint8_t   DevHead;
    uint8_t   DevCtrl;      /* nIEN bit 1, SRST bit 2 */
    /* High bytes for LBA48 */
    uint8_t   HobSecCount;
    uint8_t   HobSecNum;
    uint8_t   HobCylLow;
    uint8_t   HobCylHigh;
    uint8_t   IrqLine;      /* 14 for primary, 15 for secondary */
    uint8_t   MultiSectors; /* SET MULTIPLE MODE count (default 16) */

    /* Active PIO transfer state */
    uint8_t   CurCmd;
    uint8_t   PioWrite;
    uint8_t   AtapiCmdPhase;
    uint8_t   SenseKey;
    uint8_t   Asc;
    uint32_t  DataIdx;
    uint32_t  DataLen;
    uint32_t  DrqChunkBytes; /* Bytes per DRQ IRQ block (512 * mult, or ATAPI byte count) */
    uint64_t  TransferLba;
    uint32_t  TransferRemSectors;

    /* PIIX3 Bus-Master IDE DMA registers (8 bytes per channel) */
    uint8_t   BmCmd;
    uint8_t   BmStatus;
    uint32_t  BmPrdtAddr;

    uint8_t   Buffer[65536];
} IDE_CHANNEL;

/* i8042 PS/2 Controller (Keyboard IRQ1 + AUX Mouse IRQ12) */
typedef struct {
    uint8_t  Status;
    uint8_t  CmdByte;
    uint8_t  PendingCtrlCmd;
    uint8_t  OutPort;
    uint8_t  OutData;        /* 1-byte i8042 output latch read by port 0x60 */
    uint8_t  Irq1Asserted;   /* Active high state of IRQ 1 output wire */
    uint8_t  Irq12Asserted;  /* Active high state of IRQ 12 output wire */
    uint8_t  KbdScanningOff; /* 1 when 0xF5 disabled keyboard scanning */
    uint8_t  KbdLastCmd;
    uint8_t  MouseLastCmd;
    uint8_t  MouseReporting;
    uint8_t  MouseSampleRate;
    uint8_t  MouseResolution;
    uint8_t  MouseDeviceId;  /* 0 = standard 3-byte PS/2, 3 = IntelliMouse 4-byte wheel */
    uint8_t  MouseKnockSeq;  /* Tracks 200 -> 100 -> 80 IntelliMouse wheel knock */
    uint64_t ObfSinceUs;     /* Timestamp when OBF (Status & 0x01) was latched */

    uint8_t KbdBuf[128];
    uint8_t KbdHead, KbdTail, KbdCount;

    uint8_t AuxBuf[240]; /* Exact multiple of both 3-byte PS/2 and 4-byte IntelliMouse packets! */
    uint8_t AuxHead, AuxTail, AuxCount;
} PS2_8042;

/* Standard VGA + Bochs VBE DISPI Display Engine */
typedef struct {
    uint8_t  MiscOut;
    uint8_t  SeqIdx;
    uint8_t  Seq[8];
    uint8_t  CrtcIdx;
    uint8_t  Crtc[32];
    uint8_t  GcIdx;
    uint8_t  Gc[16];
    uint8_t  AttrIdx;
    uint8_t  AttrFlipFlop; /* 0 = index, 1 = data */
    uint8_t  Attr[32];
    uint8_t  DacMask;
    uint8_t  DacReadIdx;
    uint8_t  DacReadComp;
    uint8_t  DacWriteIdx;
    uint8_t  DacWriteComp;
    uint8_t  DacPal[256 * 3]; /* 6-bit VGA RGB (0..63) */
    uint8_t  Latches[4];      /* 4-plane 8-bit EGA/VGA read latches */
    uint8_t  InputStatus1Toggle;

    /* Bochs VBE DISPI (0x01CE / 0x01CF) */
    uint16_t VbeIndex;
    uint16_t VbeRegs[16];
} VGA_STATE;

/* Complete Virtual PC Machine Instance */
typedef struct {
    uint8_t     *Ram;           /* Guest system RAM (0 .. RamSize-1) */
    uint32_t     RamSize;       /* e.g. 256 MB or 384 MB */
    uint8_t     *BiosRom;       /* 256 KB pristine SeaBIOS image (mapped at 0xFFFC0000) */
    uint8_t     *VgaBiosRom;    /* 64 KB padded SeaVGABIOS image */
    uint8_t     *VgaPlanes;     /* 256 KB (4 x 64 KB) planar EGA/VGA memory */
    uint8_t     *VbeLfb;        /* 16 MB linear framebuffer */

    /* Dynamic PCI BAR guest physical addresses */
    uint32_t     VbeLfbGpa;     /* Default 0xE0000000, updated to 0xFD000000 by SeaBIOS */
    uint32_t     VgaMmioGpa;    /* BAR2 4 KB QEMU stdvga MMIO regs */
    uint32_t     VgaRomGpa;     /* BAR6 64 KB Expansion ROM GPA when bit 0 enabled */
    int          VgaRomMapped;
    int          PlanarA0000Active; /* 1 when 0xA0000..0xAFFFF needs EPT planar MMIO trap */

    uint16_t     BmIdeIoBase;   /* PIIX3 00:01.1 BAR4 (e.g. 0xC040) */
    uint16_t     PmIoBase;      /* PIIX4 00:01.3 PMBASE (e.g. 0x0600) */
    uint8_t      Port92;        /* Fast A20 & Reset */
    uint8_t      Port61;        /* Speaker / PIT ch2 gate / refresh toggle */
    uint8_t      PostCode80;    /* Latest port 0x80 POST code */
    uint8_t      ApmCnt;        /* Port 0xB2 APM control (SMI_CMD) */
    uint8_t      ApmSts;        /* Port 0xB3 APM status */
    uint16_t     Pm1En;         /* PIIX4 PM1_EN  (PMBASE+2) */
    uint16_t     Pm1Cnt;        /* PIIX4 PM1_CNT (PMBASE+4), bit0 = SCI_EN */
    int          ResetRequested;
    int          ShutdownRequested;

    /* PCI Configuration Space (32 devices * 8 funcs -> we model Bus 0 slots 0,1,2) */
    uint32_t     PciAddrReg;
    uint8_t      PciConfig[8][256]; /* [0]=00:00.0, [1]=00:01.0, [2]=00:01.1, [3]=00:01.3, [4]=00:02.0 */

    /* Core ISA Subsystems */
    PIC8259      PicMaster;
    PIC8259      PicSlave;
    PIT_CHAN     Pit[3];
    uint64_t     LastPitCheckTick;
    uint64_t     LastRtcPeriodicUs;

    uint8_t      CmosIdx;
    uint8_t      Cmos[128];

    PS2_8042     Ps2;
    IDE_CHANNEL  Ide[2];
    VGA_STATE    Vga;

    /* Single-CPU Local APIC (0xFEE00000) & IOAPIC (0xFEC00000) */
    uint32_t     LapicRegsStorage[256];
    uint32_t    *LapicRegs;
    uint64_t     LapicTimerStartUs;
    uint64_t     LapicTimerLastPeriod;
    int          LapicTimerFired;
    uint32_t     IoapicSel;
    uint32_t     IoapicId;
    uint64_t     IoapicRedir[24];
    int          PendingApicVector; /* -1 if none, else 0x10..0xFF */

    /* Timing base (microseconds since VM boot, updated by host via RDTSC) */
    uint64_t     UptimeUs;
    uint16_t     HostYear;
    uint8_t      HostMonth, HostDay, HostHour, HostMin, HostSec;

    /* SeaBIOS debug port 0x402 log capture */
    char         BiosLog[16384];
    uint32_t     BiosLogLen;
    char         LastBiosLine[96];
    uint32_t     LastBiosLineLen;

    /* Telemetry counters */
    uint64_t     IoExitCount;
    uint64_t     MmioExitCount;
    uint64_t     IdeReadSectors;
    uint64_t     IdeWriteSectors;

    /* Callback notifying VT-x EPT manager when PCI BARs or VGA A0000 mode change */
    EPT_REMAP_FN OnEptRemap;
    void        *EptCtx;
} PC_MACHINE;

/* VBE DISPI register indices */
#define VBE_DISPI_INDEX_ID          0x0
#define VBE_DISPI_INDEX_XRES        0x1
#define VBE_DISPI_INDEX_YRES        0x2
#define VBE_DISPI_INDEX_BPP         0x3
#define VBE_DISPI_INDEX_ENABLE      0x4
#define VBE_DISPI_INDEX_BANK        0x5
#define VBE_DISPI_INDEX_VIRT_WIDTH  0x6
#define VBE_DISPI_INDEX_VIRT_HEIGHT 0x7
#define VBE_DISPI_INDEX_X_OFFSET    0x8
#define VBE_DISPI_INDEX_Y_OFFSET    0x9
#define VBE_DISPI_INDEX_VIDEO_MEM_64K 0xA

#define VBE_DISPI_ENABLED           0x01
#define VBE_DISPI_LFB_ENABLED       0x40
#define VBE_DISPI_NOCLEARMEM        0x80

/* Chipset lifecycle & execution APIs */
void     pc_machine_init(PC_MACHINE *m, uint8_t *ram, uint32_t ram_size,
                         uint8_t *bios_rom, uint8_t *vgabios_rom,
                         uint8_t *vga_planes, uint8_t *vbe_lfb);
void     pc_machine_attach_hdd(PC_MACHINE *m, uint64_t total_sectors, DISK_IO_FN fn, void *ctx);
void     pc_machine_attach_cdrom(PC_MACHINE *m, uint64_t total_2k_sectors, DISK_IO_FN fn, void *ctx);

uint32_t pc_io_read(PC_MACHINE *m, uint16_t port, uint8_t size);
void     pc_io_write(PC_MACHINE *m, uint16_t port, uint8_t size, uint32_t val);

uint32_t pc_mmio_read(PC_MACHINE *m, uint64_t gpa, uint8_t size);
void     pc_mmio_write(PC_MACHINE *m, uint64_t gpa, uint8_t size, uint32_t val);

void     pc_tick_timers(PC_MACHINE *m, uint64_t now_us);
int      pc_has_pending_irq(PC_MACHINE *m);
int      pc_ack_pending_irq(PC_MACHINE *m); /* Returns CPU vector 0..255 or -1 */
uint32_t pc_get_tpr_threshold(const PC_MACHINE *m); /* VT-x TPR shadow threshold 0..15 */

void     pc_ps2_push_key(PC_MACHINE *m, uint8_t scancode, int extended_e0);
void     pc_ps2_push_mouse(PC_MACHINE *m, int16_t dx, int16_t dy, uint8_t buttons);
void     pc_ps2_push_mouse_ex(PC_MACHINE *m, int16_t dx, int16_t dy, int8_t dz, uint8_t buttons);

/* Render active VGA/VBE display + optional 1-line HUD onto 32-bit BGRX/RGBX GOP buffer */
void     pc_render_frame(PC_MACHINE *m, uint32_t *fb_out, uint32_t fb_w, uint32_t fb_h,
                         uint32_t fb_pitch_pixels, int is_rgbx, const char *hud_text);

#endif /* PC_MACHINE_H */
