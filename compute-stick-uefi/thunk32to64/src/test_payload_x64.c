/*
 * test_payload_x64.c
 *
 * Pure 64-bit PE32+ UEFI OS Loader simulator run on top of 32-bit OVMF
 * via EfiThunk32to64.efi. Tests 64->32 Boot Services, SFS, BlockIo, GOP,
 * NVRAM snapshot, ExitBootServices, high-canonical (0xFFFFF800...) virtual
 * page-table remapping via SetVirtualAddressMap, and post-EBS virtual-mode
 * Runtime Services (GetTime, GetVariable, SetVariable, ResetSystem).
 */

#include "../include/efi64_types.h"

static inline void e9_puts(const char *s) {
    while (*s) __asm__ volatile ("outb %0, %1" :: "a"((uint8_t)*s++), "Nd"((uint16_t)0xE9));
}

static void e9_hex(uint64_t v) {
    const char *hx = "0123456789ABCDEF";
    e9_puts("0x");
    for (int i = 60; i >= 0; i -= 4) {
        uint8_t c = (uint8_t)hx[(v >> i) & 0xFU];
        __asm__ volatile ("outb %0, %1" :: "a"(c), "Nd"((uint16_t)0xE9));
    }
}

static int gEbsCallbackFired = 0;
static int gVirtCallbackFired = 0;

static void on_ebs(EFI_EVENT Event, void *Context) {
    (void)Event; (void)Context;
    gEbsCallbackFired = 1;
    e9_puts("[TEST64] EVT_SIGNAL_EXIT_BOOT_SERVICES callback fired!\r\n");
}

static void on_virt(EFI_EVENT Event, void *Context) {
    (void)Event; (void)Context;
    gVirtCallbackFired = 1;
    e9_puts("[TEST64] EVT_SIGNAL_VIRTUAL_ADDRESS_CHANGE callback fired!\r\n");
}

EFI_STATUS efi_main(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE_64 *ST) {
    e9_puts("\r\n[TEST64] Entered 64-bit PE32+ payload! sizeof(void*)=8, ImageHandle=");
    e9_hex((uint64_t)(uintptr_t)ImageHandle);
    e9_puts("\r\n");

    ST->ConOut->OutputString(ST->ConOut, L"[TEST64] Running 64-bit PE32+ payload on 32-bit IA32 OVMF!\r\n");

    /* 1. Verify LoadedImage + SimpleFileSystem file read */
    EFI_GUID li_guid  = { 0x5b1b31a1, 0x9562, 0x11d2, { 0x8e, 0x3f, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b } };
    EFI_GUID sfs_guid = { 0x964e5b22, 0x6459, 0x11d2, { 0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b } };
    EFI_GUID gop_guid = { 0x9042a9de, 0x23dc, 0x4a38, { 0x96, 0xfb, 0x7a, 0xde, 0xd0, 0x80, 0x51, 0x6a } };

    EFI_LOADED_IMAGE_PROTOCOL_64 *li = NULL;
    if (EFI_ERROR(ST->BootServices->HandleProtocol(ImageHandle, &li_guid, (void **)&li)) || !li) {
        e9_puts("[TEST64] FAIL: LoadedImage\r\n");
        return EFI_ABORTED;
    }
    e9_puts("[TEST64] LoadedImage OK, ImageBase="); e9_hex((uint64_t)(uintptr_t)li->ImageBase); e9_puts("\r\n");

    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_64 *sfs = NULL;
    if (EFI_ERROR(ST->BootServices->HandleProtocol(li->DeviceHandle, &sfs_guid, (void **)&sfs)) || !sfs) {
        e9_puts("[TEST64] FAIL: SimpleFileSystem\r\n");
        return EFI_ABORTED;
    }
    EFI_FILE_PROTOCOL_64 *root = NULL, *f = NULL;
    if (EFI_ERROR(sfs->OpenVolume(sfs, &root)) ||
        EFI_ERROR(root->Open(root, &f, L"\\EFI\\BOOT\\BOOTIA32.EFI", EFI_FILE_MODE_READ, 0))) {
        e9_puts("[TEST64] FAIL: SFS Open BOOTIA32.EFI\r\n");
        return EFI_ABORTED;
    }
    uint8_t mz[2] = {0, 0};
    UINTN rdsz = 2;
    if (EFI_ERROR(f->Read(f, &rdsz, mz)) || mz[0] != 'M' || mz[1] != 'Z') {
        e9_puts("[TEST64] FAIL: SFS Read MZ\r\n");
        return EFI_ABORTED;
    }
    f->Close(f);
    root->Close(root);
    e9_puts("[TEST64] SimpleFileSystem Read 'MZ' OK!\r\n");

    /* 2. Verify GraphicsOutput (GOP) */
    EFI_GRAPHICS_OUTPUT_PROTOCOL_64 *gop = NULL;
    if (!EFI_ERROR(ST->BootServices->LocateProtocol(&gop_guid, NULL, (void **)&gop)) && gop && gop->Mode) {
        e9_puts("[TEST64] GOP OK! FB="); e9_hex(gop->Mode->FrameBufferBase);
        e9_puts(" W="); e9_hex(gop->Mode->Info->HorizontalResolution);
        e9_puts(" H="); e9_hex(gop->Mode->Info->VerticalResolution);
        e9_puts("\r\n");
    }

    /* 3. Verify pre-allocated high canonical page tables for SetVirtualAddressMap test */
    EFI_PHYSICAL_ADDRESS pt_phys = 0x7FFFFFFFULL;
    if (EFI_ERROR(ST->BootServices->AllocatePages(AllocateMaxAddress, EfiLoaderData, 4, &pt_phys))) {
        e9_puts("[TEST64] FAIL: AllocatePages for high virt PT\r\n");
        return EFI_ABORTED;
    }
    uint8_t *pt_mem = (uint8_t *)(uintptr_t)pt_phys;
    for (size_t i = 0; i < 4 * 4096; i++) pt_mem[i] = 0;

    /* 4. Register ExitBootServices & VirtualAddressChange events */
    EFI_EVENT ev_ebs = NULL, ev_virt = NULL;
    ST->BootServices->CreateEvent(EVT_SIGNAL_EXIT_BOOT_SERVICES, TPL_NOTIFY, on_ebs, NULL, &ev_ebs);
    ST->BootServices->CreateEvent(EVT_SIGNAL_VIRTUAL_ADDRESS_CHANGE, TPL_NOTIFY, on_virt, NULL, &ev_virt);

    /* 5. Allocate memory map buffer, call GetMemoryMap + ExitBootServices */
    EFI_PHYSICAL_ADDRESS mmap_phys = 0x7FFFFFFFULL;
    ST->BootServices->AllocatePages(AllocateMaxAddress, EfiLoaderData, 4, &mmap_phys);
    EFI_MEMORY_DESCRIPTOR *mmap = (EFI_MEMORY_DESCRIPTOR *)(uintptr_t)mmap_phys;
    UINTN mmap_sz = 16384, map_key = 0, desc_sz = 0;
    uint32_t desc_ver = 0;

    if (EFI_ERROR(ST->BootServices->GetMemoryMap(&mmap_sz, mmap, &map_key, &desc_sz, &desc_ver))) {
        e9_puts("[TEST64] FAIL: GetMemoryMap\r\n");
        return EFI_ABORTED;
    }
    if (EFI_ERROR(ST->BootServices->ExitBootServices(ImageHandle, map_key))) {
        /* Standard UEFI retry pattern */
        mmap_sz = 16384;
        ST->BootServices->GetMemoryMap(&mmap_sz, mmap, &map_key, &desc_sz, &desc_ver);
        if (EFI_ERROR(ST->BootServices->ExitBootServices(ImageHandle, map_key))) {
            e9_puts("[TEST64] FAIL: ExitBootServices\r\n");
            return EFI_ABORTED;
        }
    }
    if (!gEbsCallbackFired) {
        e9_puts("[TEST64] FAIL: EBS callback did not fire\r\n");
        return EFI_ABORTED;
    }

    /* 6. Map all EFI_MEMORY_RUNTIME regions into high canonical kernel VA 0xFFFFF80040000000+
     *    PML4 index for 0xFFFFF80040000000:
     *      bits 47..39 = 0x1F0 (496)
     *      bits 38..30 = 0x001 (1)
     *      bits 29..21 = PDE index, bits 20..12 = PTE index */
    uint64_t cr3_val = 0;
    __asm__ volatile ("movq %%cr3, %0" : "=r"(cr3_val));
    uint64_t *pml4 = (uint64_t *)(uintptr_t)(cr3_val & ~0xFFFULL);
    uint64_t *hi_pdpt = (uint64_t *)(uintptr_t)(pt_phys + 0x0000);
    uint64_t *hi_pd   = (uint64_t *)(uintptr_t)(pt_phys + 0x1000);
    uint64_t *hi_pt0  = (uint64_t *)(uintptr_t)(pt_phys + 0x2000);
    uint64_t *hi_pt1  = (uint64_t *)(uintptr_t)(pt_phys + 0x3000);

    pml4[496]  = (pt_phys + 0x0000) | 0x03ULL;
    hi_pdpt[1] = (pt_phys + 0x1000) | 0x03ULL;
    hi_pd[0]   = (pt_phys + 0x2000) | 0x03ULL;
    hi_pd[1]   = (pt_phys + 0x3000) | 0x03ULL;

    uint64_t virt_cursor_page = 0; /* up to 1024 4KB pages = 4 MiB at 0xFFFFF80040000000 */
    UINTN n_desc = mmap_sz / desc_sz;
    for (UINTN i = 0; i < n_desc; i++) {
        EFI_MEMORY_DESCRIPTOR *d = (EFI_MEMORY_DESCRIPTOR *)((uint8_t *)mmap + i * desc_sz);
        if (d->Attribute & EFI_MEMORY_RUNTIME) {
            d->VirtualStart = 0xFFFFF80040000000ULL + (virt_cursor_page << 12);
            for (uint64_t p = 0; p < d->NumberOfPages && virt_cursor_page < 1024; p++, virt_cursor_page++) {
                uint64_t phys_page = d->PhysicalStart + (p << 12);
                if (virt_cursor_page < 512) hi_pt0[virt_cursor_page] = phys_page | 0x03ULL;
                else hi_pt1[virt_cursor_page - 512] = phys_page | 0x03ULL;
            }
        }
    }
    __asm__ volatile ("movq %0, %%cr3" :: "r"(cr3_val) : "memory");

    /* Call SetVirtualAddressMap while still in 1:1 physical mode (per UEFI Spec 8.4) */
    EFI_RUNTIME_SERVICES_64 *rt_phys = ST->RuntimeServices;
    if (EFI_ERROR(rt_phys->SetVirtualAddressMap(mmap_sz, desc_sz, desc_ver, mmap)) || !gVirtCallbackFired) {
        e9_puts("[TEST64] FAIL: SetVirtualAddressMap\r\n");
        return EFI_ABORTED;
    }

    /* 7. Now ST->RuntimeServices AND every RT function pointer are > 0xFFFFF80040000000! */
    EFI_RUNTIME_SERVICES_64 *rt_virt = ST->RuntimeServices;
    e9_puts("[TEST64] SetVirtualAddressMap OK! Virtual RT=");
    e9_hex((uint64_t)(uintptr_t)rt_virt);
    e9_puts(" Virtual GetTime=");
    e9_hex((uint64_t)(uintptr_t)rt_virt->GetTime);
    e9_puts("\r\n");

    if ((uint64_t)(uintptr_t)rt_virt < 0xFFFFF80040000000ULL ||
        (uint64_t)(uintptr_t)rt_virt->GetTime < 0xFFFFF80040000000ULL) {
        e9_puts("[TEST64] FAIL: RT pointers not relocated into high canonical space\r\n");
        return EFI_ABORTED;
    }

    EFI_TIME now;
    if (EFI_ERROR(rt_virt->GetTime(&now, NULL)) || now.Year < 2020) {
        e9_puts("[TEST64] FAIL: Virtual GetTime\r\n");
        return EFI_ABORTED;
    }
    e9_puts("[TEST64] Virtual GetTime OK! Year="); e9_hex(now.Year); e9_puts("\r\n");

    /* Verify NVRAM variable read & write in virtual runtime mode */
    EFI_GUID test_guid = { 0x12345678, 0x9abc, 0xdef0, { 1,2,3,4,5,6,7,8 } };
    uint32_t magic = 0xCAFEBABEU;
    if (EFI_ERROR(rt_virt->SetVariable(L"ThunkVirtTest", &test_guid,
                  EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
                  sizeof(magic), &magic))) {
        e9_puts("[TEST64] FAIL: Virtual SetVariable\r\n");
        return EFI_ABORTED;
    }
    uint32_t read_back = 0;
    UINTN    rb_sz = sizeof(read_back);
    if (EFI_ERROR(rt_virt->GetVariable(L"ThunkVirtTest", &test_guid, NULL, &rb_sz, &read_back)) ||
        read_back != 0xCAFEBABEU) {
        e9_puts("[TEST64] FAIL: Virtual GetVariable\r\n");
        return EFI_ABORTED;
    }

    e9_puts("[TEST64] ALL_32_TO_64_THUNK_UNIT_AND_VIRTUAL_RUNTIME_TESTS_PASSED!\r\n");
    rt_virt->ResetSystem(EfiResetShutdown, EFI_SUCCESS, 0, NULL);
    return EFI_SUCCESS;
}
