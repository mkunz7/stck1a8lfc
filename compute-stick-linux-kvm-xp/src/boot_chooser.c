/*
 * boot_chooser.c
 *
 * Tiny Freestanding 64-bit UEFI Dual-Boot Selector (\EFI\BOOT\BOOTX64.EFI)
 * Allows keeping our custom bare-metal VT-x Micro-Hypervisor (\EFI\XPVTX\XpVtx.efi)
 * side-by-side on the exact same FAT32 USB SSD with our new Unified EFI-Stub
 * Micro-Linux + KVM Windows XP Appliance (\EFI\LINUX\XPLINUX.EFI).
 */

#include <stdint.h>
#include <stddef.h>

#define EFIAPI __attribute__((ms_abi))
typedef uint64_t UINTN;
typedef uint64_t EFI_STATUS;
typedef void    *EFI_HANDLE;
typedef uint16_t CHAR16;

#define EFI_ERROR(s) (((int64_t)(s)) < 0)

typedef struct { uint32_t Data1; uint16_t Data2, Data3; uint8_t Data4[8]; } EFI_GUID;
typedef struct { uint16_t ScanCode; CHAR16 UnicodeChar; } EFI_INPUT_KEY;

typedef struct _EFI_SIMPLE_TEXT_INPUT_PROTOCOL {
    EFI_STATUS (EFIAPI *Reset)(struct _EFI_SIMPLE_TEXT_INPUT_PROTOCOL *, uint8_t);
    EFI_STATUS (EFIAPI *ReadKeyStroke)(struct _EFI_SIMPLE_TEXT_INPUT_PROTOCOL *, EFI_INPUT_KEY *);
    void *WaitForKey;
} EFI_SIMPLE_TEXT_INPUT_PROTOCOL;

typedef struct _EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL {
    void *Reset;
    EFI_STATUS (EFIAPI *OutputString)(struct _EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *, const CHAR16 *);
    void *TestString;
    void *QueryMode;
    void *SetMode;
    EFI_STATUS (EFIAPI *SetAttribute)(struct _EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *, UINTN);
    EFI_STATUS (EFIAPI *ClearScreen)(struct _EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *);
    EFI_STATUS (EFIAPI *SetCursorPosition)(struct _EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *, UINTN, UINTN);
    EFI_STATUS (EFIAPI *EnableCursor)(struct _EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *, uint8_t);
    void *Mode;
} EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL;

#pragma pack(push, 1)
typedef struct {
    uint8_t Type;
    uint8_t SubType;
    uint16_t Length;
} EFI_DEVICE_PATH_PROTOCOL;
#pragma pack(pop)

typedef struct _EFI_FILE_PROTOCOL {
    uint64_t Revision;
    EFI_STATUS (EFIAPI *Open)(struct _EFI_FILE_PROTOCOL *, struct _EFI_FILE_PROTOCOL **, const CHAR16 *, uint64_t, uint64_t);
    EFI_STATUS (EFIAPI *Close)(struct _EFI_FILE_PROTOCOL *);
    void *Delete;
    EFI_STATUS (EFIAPI *Read)(struct _EFI_FILE_PROTOCOL *, UINTN *, void *);
    void *Write;
    EFI_STATUS (EFIAPI *GetPosition)(struct _EFI_FILE_PROTOCOL *, uint64_t *);
    EFI_STATUS (EFIAPI *SetPosition)(struct _EFI_FILE_PROTOCOL *, uint64_t);
    void *GetInfo; void *SetInfo; void *Flush;
} EFI_FILE;

typedef struct _EFI_SFS {
    uint64_t Revision;
    EFI_STATUS (EFIAPI *OpenVolume)(struct _EFI_SFS *, EFI_FILE **);
} EFI_SFS;

typedef struct {
    uint64_t Hdr[3];
    void *RaiseTPL; void *RestoreTPL;
    void *AllocatePages; void *FreePages; void *GetMemoryMap;
    EFI_STATUS (EFIAPI *AllocatePool)(uint32_t, UINTN, void **);
    EFI_STATUS (EFIAPI *FreePool)(void *);
    void *CreateEvent; void *SetTimer; void *WaitForEvent; void *SignalEvent; void *CloseEvent; void *CheckEvent;
    void *InstallProtocolInterface; void *ReinstallProtocolInterface; void *UninstallProtocolInterface;
    EFI_STATUS (EFIAPI *HandleProtocol)(EFI_HANDLE, const EFI_GUID *, void **);
    void *Reserved; void *RegisterProtocolNotify; void *LocateHandle; void *LocateDevicePath; void *InstallConfigurationTable;
    EFI_STATUS (EFIAPI *LoadImage)(uint8_t BootPolicy, EFI_HANDLE ParentImageHandle, EFI_DEVICE_PATH_PROTOCOL *DevicePath,
                                   void *SourceBuffer, UINTN SourceSize, EFI_HANDLE *ImageHandle);
    EFI_STATUS (EFIAPI *StartImage)(EFI_HANDLE ImageHandle, UINTN *ExitDataSize, CHAR16 **ExitData);
    void *Exit; void *UnloadImage; void *ExitBootServices;
    void *GetNextMonotonicCount;
    EFI_STATUS (EFIAPI *Stall)(UINTN Microseconds);
    EFI_STATUS (EFIAPI *SetWatchdogTimer)(UINTN Timeout, uint64_t Code, UINTN Size, CHAR16 *Data);
} EFI_BOOT_SERVICES;

typedef struct {
    uint64_t Hdr[3];
    CHAR16 *FirmwareVendor; uint32_t FirmwareRevision;
    EFI_HANDLE ConsoleInHandle; EFI_SIMPLE_TEXT_INPUT_PROTOCOL *ConIn;
    EFI_HANDLE ConsoleOutHandle; EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *ConOut;
    EFI_HANDLE StdErrHandle; EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *StdErr;
    void *RuntimeServices;
    EFI_BOOT_SERVICES *BootServices;
} EFI_SYSTEM_TABLE;

typedef struct {
    uint32_t Revision;
    EFI_HANDLE ParentHandle;
    EFI_SYSTEM_TABLE *SystemTable;
    EFI_HANDLE DeviceHandle;
    EFI_DEVICE_PATH_PROTOCOL *FilePath;
    void *Reserved;
    uint32_t LoadOptionsSize;
    void *LoadOptions;
    void *ImageBase;
    uint64_t ImageSize;
} EFI_LOADED_IMAGE_PROTOCOL;

static void b_memcpy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst; const uint8_t *s = (const uint8_t *)src;
    while (n--) *d++ = *s++;
}

void *memcpy(void *dst, const void *src, size_t n) { b_memcpy(dst, src, n); return dst; }
void *memset(void *dst, int c, size_t n) {
    uint8_t *d = (uint8_t *)dst; while (n--) *d++ = (uint8_t)c; return dst;
}

static size_t wlen(const CHAR16 *s) {
    size_t n = 0; while (s[n]) n++; return n;
}

static EFI_DEVICE_PATH_PROTOCOL *build_child_device_path(EFI_BOOT_SERVICES *bs,
                                                         EFI_DEVICE_PATH_PROTOCOL *vol_dp,
                                                         const CHAR16 *rel_path) {
    size_t vol_bytes = 0;
    if (vol_dp) {
        EFI_DEVICE_PATH_PROTOCOL *n = vol_dp;
        while (!(n->Type == 0x7FU && n->SubType == 0xFFU)) {
            uint16_t l = n->Length;
            if (l < 4) break;
            vol_bytes += l;
            n = (EFI_DEVICE_PATH_PROTOCOL *)((uint8_t *)n + l);
        }
    }
    size_t str_bytes = (wlen(rel_path) + 1U) * sizeof(CHAR16);
    uint16_t fp_len = (uint16_t)(4U + str_bytes);
    size_t total = vol_bytes + fp_len + 4U;
    uint8_t *buf = NULL;
    if (EFI_ERROR(bs->AllocatePool(2 /*EfiLoaderData*/, total, (void **)&buf)) || !buf) return NULL;
    if (vol_bytes > 0) b_memcpy(buf, vol_dp, vol_bytes);

    EFI_DEVICE_PATH_PROTOCOL *fp = (EFI_DEVICE_PATH_PROTOCOL *)(buf + vol_bytes);
    fp->Type = 0x04U;    /* MEDIA_DEVICE_PATH */
    fp->SubType = 0x04U; /* MEDIA_FILEPATH_DP */
    fp->Length = fp_len;
    b_memcpy((uint8_t *)fp + 4, rel_path, str_bytes);

    EFI_DEVICE_PATH_PROTOCOL *end = (EFI_DEVICE_PATH_PROTOCOL *)(buf + vol_bytes + fp_len);
    end->Type = 0x7FU;
    end->SubType = 0xFFU;
    end->Length = 4U;
    return (EFI_DEVICE_PATH_PROTOCOL *)buf;
}

static EFI_STATUS chainload_efi(EFI_HANDLE parent_img, EFI_SYSTEM_TABLE *st,
                                EFI_HANDLE dev_handle, const CHAR16 *efi_path) {
    EFI_BOOT_SERVICES *bs = st->BootServices;
    static const EFI_GUID guid_dp  = { 0x09576e91, 0x6d3f, 0x11d2, {0x8e,0x39,0x00,0xa0,0xc9,0x69,0x72,0x3b} };
    static const EFI_GUID guid_sfs = { 0x964e5b22, 0x6459, 0x11d2, {0x8e,0x39,0x00,0xa0,0xc9,0x69,0x72,0x3b} };

    EFI_DEVICE_PATH_PROTOCOL *vol_dp = NULL;
    (void)bs->HandleProtocol(dev_handle, &guid_dp, (void **)&vol_dp);
    EFI_DEVICE_PATH_PROTOCOL *child_dp = build_child_device_path(bs, vol_dp, efi_path);

    EFI_HANDLE child_img = NULL;
    EFI_STATUS rc = (EFI_STATUS)-1;
    if (child_dp) {
        rc = bs->LoadImage(0, parent_img, child_dp, NULL, 0, &child_img);
    }

    /* Fallback: Read .EFI image via SimpleFileSystem into buffer if firmware path load fails */
    void *file_buf = NULL;
    if (EFI_ERROR(rc)) {
        EFI_SFS *sfs = NULL; EFI_FILE *root = NULL, *f = NULL;
        if (!EFI_ERROR(bs->HandleProtocol(dev_handle, &guid_sfs, (void **)&sfs)) && sfs &&
            !EFI_ERROR(sfs->OpenVolume(sfs, &root)) && root &&
            !EFI_ERROR(root->Open(root, &f, efi_path, 1 /*READ*/, 0)) && f) {
            uint64_t fsz = 0;
            if (!EFI_ERROR(f->SetPosition(f, 0xFFFFFFFFFFFFFFFFULL)) &&
                !EFI_ERROR(f->GetPosition(f, &fsz)) && fsz > 0) {
                (void)f->SetPosition(f, 0);
                if (!EFI_ERROR(bs->AllocatePool(2, (UINTN)fsz, &file_buf)) && file_buf) {
                    UINTN got = (UINTN)fsz;
                    if (!EFI_ERROR(f->Read(f, &got, file_buf)) && got == (UINTN)fsz) {
                        rc = bs->LoadImage(0, parent_img, child_dp, file_buf, got, &child_img);
                    }
                }
            }
            f->Close(f);
        }
    }

    if (EFI_ERROR(rc) || !child_img) {
        st->ConOut->SetAttribute(st->ConOut, 0x0C);
        st->ConOut->OutputString(st->ConOut, L"\r\n[!] Failed to load EFI target: ");
        st->ConOut->OutputString(st->ConOut, efi_path);
        st->ConOut->OutputString(st->ConOut, L"\r\n");
        if (file_buf) bs->FreePool(file_buf);
        return rc;
    }

    st->ConOut->SetAttribute(st->ConOut, 0x0A);
    st->ConOut->OutputString(st->ConOut, L"\r\n[*] Launching ");
    st->ConOut->OutputString(st->ConOut, efi_path);
    st->ConOut->OutputString(st->ConOut, L" ...\r\n");
    return bs->StartImage(child_img, NULL, NULL);
}

static void draw_menu(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *out, int sel, int secs_left) {
    out->SetCursorPosition(out, 0, 0);
    out->SetAttribute(out, 0x0B); /* Light Cyan */
    out->OutputString(out, L"==========================================================================\r\n");
    out->OutputString(out, L"  Intel Compute Stick (Bay Trail Z3735F) - Windows XP SP3 Boot Selector\r\n");
    out->OutputString(out, L"==========================================================================\r\n\r\n");

    out->SetAttribute(out, (sel == 0) ? 0x70 : 0x07);
    out->OutputString(out, (sel == 0)
        ? L" > [1] Micro-Linux EFI-Stub + KVM Appliance  (RTL8723BS Wi-Fi + Audio)   \r\n"
        : L"   [1] Micro-Linux EFI-Stub + KVM Appliance  (RTL8723BS Wi-Fi + Audio)   \r\n");

    out->SetAttribute(out, (sel == 1) ? 0x70 : 0x07);
    out->OutputString(out, (sel == 1)
        ? L" > [2] XpVtx Bare-Metal UEFI VT-x Hypervisor (100% Custom C/ASM VMM)     \r\n"
        : L"   [2] XpVtx Bare-Metal UEFI VT-x Hypervisor (100% Custom C/ASM VMM)     \r\n");

    out->SetAttribute(out, 0x07);
    out->OutputString(out, L"\r\n  Shared Disk : \\winxp.img (32-bit Windows XP Professional SP3)\r\n");
    out->OutputString(out, L"  Wi-Fi Config: Edit \\wifi.txt on USB root (SSID=... / PSK=...)\r\n\r\n");

    out->SetAttribute(out, 0x0E);
    if (secs_left >= 0) {
        CHAR16 cmsg[] = L"  Auto-booting selection in X seconds... (Up/Down/1/2 + Enter)   \r\n";
        for (int i = 0; cmsg[i]; i++) {
            if (cmsg[i] == L'X') { cmsg[i] = (CHAR16)(L'0' + (secs_left % 10)); break; }
        }
        out->OutputString(out, cmsg);
    } else {
        out->OutputString(out, L"  Timer paused. Press 1, 2, or Enter to boot selected hypervisor. \r\n");
    }
    out->SetAttribute(out, 0x07);
}

EFI_STATUS EFIAPI efi_main(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable) {
    EFI_BOOT_SERVICES *bs = SystemTable->BootServices;
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *out = SystemTable->ConOut;
    EFI_SIMPLE_TEXT_INPUT_PROTOCOL  *in  = SystemTable->ConIn;

    (void)bs->SetWatchdogTimer(0, 0, 0, NULL);
    out->ClearScreen(out);
    if (out->EnableCursor) (void)out->EnableCursor(out, 0);

    static const EFI_GUID guid_li = { 0x5b1b31a1, 0x9562, 0x11d2, {0x8e,0x3f,0x00,0xa0,0xc9,0x69,0x72,0x3b} };
    EFI_LOADED_IMAGE_PROTOCOL *li = NULL;
    (void)bs->HandleProtocol(ImageHandle, &guid_li, (void **)&li);
    EFI_HANDLE dev_handle = li ? li->DeviceHandle : NULL;

    int sel = 0;
    int ticks_left = 20; /* 2.0 seconds (100 ms ticks) */
    int paused = 0;
    if (in) (void)in->Reset(in, 0);

    draw_menu(out, sel, 2);
    while ( paused || ticks_left > 0 ) {
        EFI_INPUT_KEY key = {0, 0};
        if (in && !EFI_ERROR(in->ReadKeyStroke(in, &key))) {
            paused = 1;
            if (key.UnicodeChar == L'1') { sel = 0; break; }
            if (key.UnicodeChar == L'2') { sel = 1; break; }
            if (key.UnicodeChar == 0x0D || key.UnicodeChar == 0x0A) break;
            if (key.ScanCode == 0x01 || key.ScanCode == 0x02) { /* Up / Down */
                sel = !sel;
                draw_menu(out, sel, -1);
            }
            continue;
        }
        bs->Stall(100000);
        if (!paused) {
            ticks_left--;
            if ((ticks_left % 10) == 0) {
                draw_menu(out, sel, ticks_left / 10);
            }
        }
    }

    const CHAR16 *target = (sel == 0)
                         ? L"\\EFI\\LINUX\\XPLINUX.EFI"
                         : L"\\EFI\\XPVTX\\XpVtx.efi";
    EFI_STATUS st = chainload_efi(ImageHandle, SystemTable, dev_handle, target);
    if (EFI_ERROR(st)) {
        /* Fallback automatically to the other option if one file wasn't copied */
        const CHAR16 *alt = (sel == 0) ? L"\\EFI\\XPVTX\\XpVtx.efi" : L"\\EFI\\LINUX\\XPLINUX.EFI";
        st = chainload_efi(ImageHandle, SystemTable, dev_handle, alt);
    }
    for (;;) bs->Stall(1000000);
}
