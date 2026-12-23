/*
 * boot_chooser.c
 *
 * Freestanding 64-bit UEFI Boot Selector (\EFI\BOOT\BOOTX64.EFI & \EFI\ubuntu\shimx64.efi)
 * for compute-stick-linux-kvm-xp-3d (XpLinux-3D):
 *
 *   [1] XpLinux-3D  : KVM + Mesa Crocus + qemu-3dfx Hardware 3D (OpenGL / Glide / Direct3D)
 *   [2] eMMC Setup  : Install XpLinux-3D + Windows XP onto Internal 8 GB eMMC (/dev/mmcblk0)
 *   [3] XpVtx VMM   : Bare-Metal UEFI VT-x Hypervisor (\EFI\XPVTX\XpVtx.efi, if present)
 */

#include <stdint.h>
#include <stddef.h>

#define EFIAPI __attribute__((ms_abi))
typedef uint64_t UINTN;
typedef uint64_t EFI_STATUS;
typedef void    *EFI_HANDLE;
typedef uint16_t CHAR16;

#define EFI_ERROR(s) (((int64_t)(s)) < 0)
#define EFI_VARIABLE_BOOTSERVICE_ACCESS 0x00000002U
#define EFI_VARIABLE_RUNTIME_ACCESS     0x00000004U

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

typedef struct {
    EFI_DEVICE_PATH_PROTOCOL Header;
    uint32_t PartitionNumber;
    uint64_t PartitionStart;
    uint64_t PartitionSize;
    uint8_t  Signature[16];
    uint8_t  MBRType;
    uint8_t  SignatureType;
} EFI_HARDDRIVE_DEVICE_PATH;
#pragma pack(pop)

typedef struct {
    uint32_t MediaId;
    uint8_t  RemovableMedia;
    uint8_t  MediaPresent;
    uint8_t  LogicalPartition;
    uint8_t  ReadOnly;
    uint8_t  WriteCaching;
    uint32_t BlockSize;
    uint32_t IoAlign;
    uint64_t LastBlock;
} EFI_BLOCK_IO_MEDIA;

typedef struct _EFI_BLOCK_IO_PROTOCOL {
    uint64_t Revision;
    EFI_BLOCK_IO_MEDIA *Media;
    EFI_STATUS (EFIAPI *Reset)(struct _EFI_BLOCK_IO_PROTOCOL *, uint8_t);
    EFI_STATUS (EFIAPI *ReadBlocks)(struct _EFI_BLOCK_IO_PROTOCOL *, uint32_t MediaId,
                                    uint64_t LBA, UINTN BufferSize, void *Buffer);
    void *WriteBlocks;
    void *FlushBlocks;
} EFI_BLOCK_IO_PROTOCOL;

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
    void *GetTime; void *SetTime; void *GetWakeupTime; void *SetWakeupTime;
    void *SetVirtualAddressMap; void *ConvertPointer;
    void *GetVariable; void *GetNextVariableName;
    EFI_STATUS (EFIAPI *SetVariable)(const CHAR16 *VariableName, const EFI_GUID *VendorGuid,
                                     uint32_t Attributes, UINTN DataSize, const void *Data);
} EFI_RUNTIME_SERVICES;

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
    EFI_RUNTIME_SERVICES *RuntimeServices;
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

static const EFI_GUID guid_dp    = { 0x09576e91, 0x6d3f, 0x11d2, {0x8e,0x39,0x00,0xa0,0xc9,0x69,0x72,0x3b} };
static const EFI_GUID guid_bio   = { 0x964e5b21, 0x6459, 0x11d2, {0x8e,0x39,0x00,0xa0,0xc9,0x69,0x72,0x3b} };
static const EFI_GUID guid_sfs   = { 0x964e5b22, 0x6459, 0x11d2, {0x8e,0x39,0x00,0xa0,0xc9,0x69,0x72,0x3b} };
static const EFI_GUID guid_li    = { 0x5b1b31a1, 0x9562, 0x11d2, {0x8e,0x3f,0x00,0xa0,0xc9,0x69,0x72,0x3b} };
/* Custom volatile runtime GUID used to pass eMMC installer mode & boot ESP identity without disk writes */
static const EFI_GUID guid_xp3d  = { 0x9a4e3d10, 0x7b2c, 0x4f8e, {0xa1,0xc5,0x80,0x86,0x0f,0x31,0x3d,0xf0} };

typedef struct {
    char partuuid[40];
    char fs_uuid[16];
    char lba_range[48];
    char bus[8];
} BOOT_ESP_IDENTITY;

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

static char *append_hex_byte(char *dst, uint8_t v) {
    static const char hex[] = "0123456789abcdef";
    *dst++ = hex[(v >> 4) & 0x0FU];
    *dst++ = hex[v & 0x0FU];
    return dst;
}

static char *append_u64_dec(char *dst, uint64_t v) {
    char tmp[24];
    int i = 0;
    if (v == 0) {
        *dst++ = '0';
        return dst;
    }
    while (v > 0) {
        tmp[i++] = (char)('0' + (v % 10U));
        v /= 10U;
    }
    while (i > 0) {
        *dst++ = tmp[--i];
    }
    return dst;
}

static void format_gpt_guid(char *dst, const uint8_t sig[16]) {
    static const int order[16] = {3,2,1,0, 5,4, 7,6, 8,9, 10,11,12,13,14,15};
    char *p = dst;
    for (int i = 0; i < 16; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10) *p++ = '-';
        p = append_hex_byte(p, sig[order[i]]);
    }
    *p = '\0';
}

static char *append_ascii(char *dst, const char *src) {
    while (*src) *dst++ = *src++;
    *dst = '\0';
    return dst;
}

static CHAR16 *wappend_wstr(CHAR16 *dst, const CHAR16 *src) {
    while (*src) *dst++ = *src++;
    *dst = 0;
    return dst;
}

static CHAR16 *wappend_ascii(CHAR16 *dst, const char *src) {
    while (*src) *dst++ = (CHAR16)(uint8_t)(*src++);
    *dst = 0;
    return dst;
}

static void probe_boot_esp_identity(EFI_BOOT_SERVICES *bs, EFI_HANDLE dev_handle, BOOT_ESP_IDENTITY *id) {
    memset(id, 0, sizeof(*id));
    if (!bs || !dev_handle) return;

    EFI_DEVICE_PATH_PROTOCOL *dp = NULL;
    if (!EFI_ERROR(bs->HandleProtocol(dev_handle, &guid_dp, (void **)&dp)) && dp) {
        EFI_DEVICE_PATH_PROTOCOL *n = dp;
        while (!(n->Type == 0x7FU && n->SubType == 0xFFU)) {
            uint16_t l = n->Length;
            if (l < 4U) break;
            if (n->Type == 0x03U) { /* MESSAGING_DEVICE_PATH */
                if (n->SubType == 0x05U || n->SubType == 0x0FU || n->SubType == 0x10U) {
                    append_ascii(id->bus, "usb");
                } else if (n->SubType == 0x1AU || n->SubType == 0x1DU) {
                    append_ascii(id->bus, "mmc");
                }
            } else if (n->Type == 0x04U && n->SubType == 0x01U && l >= sizeof(EFI_HARDDRIVE_DEVICE_PATH)) {
                const EFI_HARDDRIVE_DEVICE_PATH *hd = (const EFI_HARDDRIVE_DEVICE_PATH *)n;
                if (hd->PartitionSize > 0) {
                    char *p = append_u64_dec(id->lba_range, hd->PartitionStart);
                    *p++ = ':';
                    p = append_u64_dec(p, hd->PartitionSize);
                    *p = '\0';
                }
                if (hd->SignatureType == 0x02U) {
                    format_gpt_guid(id->partuuid, hd->Signature);
                } else if (hd->SignatureType == 0x01U && hd->PartitionNumber > 0 && hd->PartitionNumber <= 0xFFU) {
                    if ((hd->Signature[0] | hd->Signature[1] | hd->Signature[2] | hd->Signature[3]) != 0) {
                        char *p = id->partuuid;
                        p = append_hex_byte(p, hd->Signature[3]);
                        p = append_hex_byte(p, hd->Signature[2]);
                        p = append_hex_byte(p, hd->Signature[1]);
                        p = append_hex_byte(p, hd->Signature[0]);
                        *p++ = '-';
                        p = append_hex_byte(p, (uint8_t)hd->PartitionNumber);
                        *p = '\0';
                    }
                }
            }
            n = (EFI_DEVICE_PATH_PROTOCOL *)((uint8_t *)n + l);
        }
    }

    EFI_BLOCK_IO_PROTOCOL *bio = NULL;
    if (!EFI_ERROR(bs->HandleProtocol(dev_handle, &guid_bio, (void **)&bio)) && bio && bio->Media) {
        uint32_t bsz = bio->Media->BlockSize;
        if (bsz >= 512U && bsz <= 65536U) {
            void *raw = NULL;
            if (!EFI_ERROR(bs->AllocatePool(2 /*EfiLoaderData*/, (UINTN)bsz + 4096U, &raw)) && raw) {
                uint8_t *sec = (uint8_t *)(((uintptr_t)raw + 4095U) & ~(uintptr_t)4095U);
                if (!EFI_ERROR(bio->ReadBlocks(bio, bio->Media->MediaId, 0, bsz, sec)) &&
                    sec[510] == 0x55U && sec[511] == 0xAAU) {
                    const uint8_t *vid = NULL;
                    if (sec[3] == 'E' && sec[4] == 'X' && sec[5] == 'F' && sec[6] == 'A' && sec[7] == 'T') {
                        vid = &sec[100];
                    } else if ((sec[0x52] == 'F' && sec[0x53] == 'A' && sec[0x54] == 'T' &&
                                sec[0x55] == '3' && sec[0x56] == '2') ||
                               (sec[0x16] == 0 && sec[0x17] == 0 && sec[0x42] == 0x29U)) {
                        vid = &sec[0x43];
                    } else if ((sec[0x36] == 'F' && sec[0x37] == 'A' && sec[0x38] == 'T') || sec[0x26] == 0x29U) {
                        vid = &sec[0x27];
                    }
                    if (vid && (vid[0] | vid[1] | vid[2] | vid[3]) != 0) {
                        char *p = id->fs_uuid;
                        p = append_hex_byte(p, vid[3]);
                        p = append_hex_byte(p, vid[2]);
                        *p++ = '-';
                        p = append_hex_byte(p, vid[1]);
                        p = append_hex_byte(p, vid[0]);
                        *p = '\0';
                    }
                }
                bs->FreePool(raw);
            }
        }
    }
}

static int file_exists_on_vol(EFI_BOOT_SERVICES *bs, EFI_HANDLE dev_handle, const CHAR16 *path) {
    EFI_SFS *sfs = NULL; EFI_FILE *root = NULL, *f = NULL;
    if ( !dev_handle ) return 0;
    if ( EFI_ERROR(bs->HandleProtocol(dev_handle, &guid_sfs, (void **)&sfs)) || !sfs ) return 0;
    if ( EFI_ERROR(sfs->OpenVolume(sfs, &root)) || !root ) return 0;
    if ( EFI_ERROR(root->Open(root, &f, path, 1 /*READ*/, 0)) || !f ) {
        root->Close(root);
        return 0;
    }
    f->Close(f);
    root->Close(root);
    return 1;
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
                                EFI_HANDLE dev_handle, const CHAR16 *efi_path,
                                const CHAR16 *load_opts) {
    EFI_BOOT_SERVICES *bs = st->BootServices;

    EFI_DEVICE_PATH_PROTOCOL *vol_dp = NULL;
    (void)bs->HandleProtocol(dev_handle, &guid_dp, (void **)&vol_dp);
    EFI_DEVICE_PATH_PROTOCOL *child_dp = build_child_device_path(bs, vol_dp, efi_path);

    EFI_HANDLE child_img = NULL;
    EFI_STATUS rc = (EFI_STATUS)-1;
    if (child_dp) {
        rc = bs->LoadImage(0, parent_img, child_dp, NULL, 0, &child_img);
    }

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
            root->Close(root);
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

    if (load_opts) {
        EFI_LOADED_IMAGE_PROTOCOL *cli = NULL;
        if (!EFI_ERROR(bs->HandleProtocol(child_img, &guid_li, (void **)&cli)) && cli) {
            cli->LoadOptions = (void *)load_opts;
            cli->LoadOptionsSize = (uint32_t)((wlen(load_opts) + 1U) * sizeof(CHAR16));
        }
    }

    st->ConOut->SetAttribute(st->ConOut, 0x0A);
    st->ConOut->OutputString(st->ConOut, L"\r\n[*] Launching ");
    st->ConOut->OutputString(st->ConOut, efi_path);
    st->ConOut->OutputString(st->ConOut, L" ...\r\n");
    return bs->StartImage(child_img, NULL, NULL);
}

typedef struct {
    const CHAR16 *label_sel;
    const CHAR16 *label_unsel;
    int action; /* 0 = XpLinux-3D, 1 = eMMC Install, 2 = XpVtx, 3 = XpLinux-2D */
} MENU_ENTRY;

static void draw_menu(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *out, const MENU_ENTRY *entries,
                      int num_entries, int sel, int secs_left) {
    out->SetCursorPosition(out, 0, 0);
    out->SetAttribute(out, 0x0B); /* Light Cyan */
    out->OutputString(out, L"============================================================================\r\n");
    out->OutputString(out, L"  Intel Compute Stick (Bay Trail Z3735F) - XpLinux-3D (qemu-3dfx) Selector  \r\n");
    out->OutputString(out, L"============================================================================\r\n\r\n");

    for (int i = 0; i < num_entries; i++) {
        out->SetAttribute(out, (sel == i) ? 0x70 : 0x07);
        out->OutputString(out, (sel == i) ? entries[i].label_sel : entries[i].label_unsel);
    }

    out->SetAttribute(out, 0x07);
    out->OutputString(out, L"\r\n  3D Acceleration : OpenGL 3.3 + 3Dfx Glide + WineD3D DX8/9 (SDL2 KMSDRM)\r\n");
    out->OutputString(out, L"  Hotkeys in XP   : Ctrl+Alt+F10 Shell | Ctrl+Alt+M Mouse | Ctrl+Alt+F11 Off\r\n");
    out->OutputString(out, L"  Wi-Fi & RAM     : Edit \\wifi.txt (SSID=... / PSK=... / RAM_MB=512)\r\n\r\n");

    out->SetAttribute(out, 0x0E);
    if (secs_left >= 0) {
        CHAR16 cmsg[] = L"  Auto-booting selection in X seconds... (Up/Down/1-4 + Enter)     \r\n";
        for (int i = 0; cmsg[i]; i++) {
            if (cmsg[i] == L'X') { cmsg[i] = (CHAR16)(L'0' + (secs_left % 10)); break; }
        }
        out->OutputString(out, cmsg);
    } else {
        out->OutputString(out, L"  Timer paused. Use Up/Down or number key + Enter to boot.         \r\n");
    }
    out->SetAttribute(out, 0x07);
}

EFI_STATUS EFIAPI efi_main(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable) {
    EFI_BOOT_SERVICES *bs = SystemTable->BootServices;
    EFI_RUNTIME_SERVICES *rt = SystemTable->RuntimeServices;
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *out = SystemTable->ConOut;
    EFI_SIMPLE_TEXT_INPUT_PROTOCOL  *in  = SystemTable->ConIn;

    (void)bs->SetWatchdogTimer(0, 0, 0, NULL);
    out->ClearScreen(out);
    if (out->EnableCursor) (void)out->EnableCursor(out, 0);

    EFI_LOADED_IMAGE_PROTOCOL *li = NULL;
    (void)bs->HandleProtocol(ImageHandle, &guid_li, (void **)&li);
    EFI_HANDLE dev_handle = li ? li->DeviceHandle : NULL;

    int has_xpvtx  = file_exists_on_vol(bs, dev_handle, L"\\EFI\\XPVTX\\XpVtx.efi");
    int has_xp2d   = file_exists_on_vol(bs, dev_handle, L"\\EFI\\LINUX\\XPLINUX.EFI");

    MENU_ENTRY entries[4];
    int n = 0;
    entries[n++] = (MENU_ENTRY){
        L" > [1] XpLinux-3D Appliance (KVM + Mesa Crocus + qemu-3dfx 3D + Wi-Fi/Audio)\r\n",
        L"   [1] XpLinux-3D Appliance (KVM + Mesa Crocus + qemu-3dfx 3D + Wi-Fi/Audio)\r\n",
        0
    };
    entries[n++] = (MENU_ENTRY){
        L" > [2] Install XpLinux-3D + Windows XP onto Internal 8 GB eMMC (/dev/mmcblk0)\r\n",
        L"   [2] Install XpLinux-3D + Windows XP onto Internal 8 GB eMMC (/dev/mmcblk0)\r\n",
        1
    };
    if (has_xpvtx) {
        entries[n++] = (MENU_ENTRY){
            L" > [3] XpVtx Bare-Metal UEFI VT-x Hypervisor (100% Custom C/ASM 2D VMM)     \r\n",
            L"   [3] XpVtx Bare-Metal UEFI VT-x Hypervisor (100% Custom C/ASM 2D VMM)     \r\n",
            2
        };
    }
    if (has_xp2d) {
        entries[n++] = (MENU_ENTRY){
            has_xpvtx
                ? L" > [4] XpLinux 2D Legacy Appliance (Direct /dev/fb0 Framebuffer Mode)       \r\n"
                : L" > [3] XpLinux 2D Legacy Appliance (Direct /dev/fb0 Framebuffer Mode)       \r\n",
            has_xpvtx
                ? L"   [4] XpLinux 2D Legacy Appliance (Direct /dev/fb0 Framebuffer Mode)       \r\n"
                : L"   [3] XpLinux 2D Legacy Appliance (Direct /dev/fb0 Framebuffer Mode)       \r\n",
            3
        };
    }

    /* Clear any stale volatile install / boot-ESP variables */
    if (rt && rt->SetVariable) {
        (void)rt->SetVariable(L"XpLinux3dInstall", &guid_xp3d,
                              EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
                              0, NULL);
        (void)rt->SetVariable(L"XpLinux3dBootEsp", &guid_xp3d,
                              EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
                              0, NULL);
    }

    int sel = 0;
    int ticks_left = 20; /* 2.0 seconds (100 ms ticks) */
    int paused = 0;
    if (in) (void)in->Reset(in, 0);

    draw_menu(out, entries, n, sel, 2);
    while (paused || ticks_left > 0) {
        EFI_INPUT_KEY key = {0, 0};
        if (in && !EFI_ERROR(in->ReadKeyStroke(in, &key))) {
            paused = 1;
            if (key.UnicodeChar >= L'1' && key.UnicodeChar < (CHAR16)(L'1' + n)) {
                sel = (int)(key.UnicodeChar - L'1');
                break;
            }
            if (key.UnicodeChar == 0x0D || key.UnicodeChar == 0x0A) break;
            if (key.ScanCode == 0x01) { /* Up */
                sel = (sel + n - 1) % n;
                draw_menu(out, entries, n, sel, -1);
            } else if (key.ScanCode == 0x02) { /* Down */
                sel = (sel + 1) % n;
                draw_menu(out, entries, n, sel, -1);
            }
            continue;
        }
        bs->Stall(100000);
        if (!paused) {
            ticks_left--;
            if ((ticks_left % 10) == 0) {
                draw_menu(out, entries, n, sel, ticks_left / 10);
            }
        }
    }

    int chosen_action = entries[sel].action;
    if (chosen_action == 2) {
        (void)chainload_efi(ImageHandle, SystemTable, dev_handle, L"\\EFI\\XPVTX\\XpVtx.efi", NULL);
    } else if (chosen_action == 3) {
        (void)chainload_efi(ImageHandle, SystemTable, dev_handle, L"\\EFI\\LINUX\\XPLINUX.EFI", NULL);
    }

    BOOT_ESP_IDENTITY esp_id;
    probe_boot_esp_identity(bs, dev_handle, &esp_id);

    if (rt && rt->SetVariable) {
        char esp_var[256];
        char *vp = esp_var;
        *vp = '\0';
        if (esp_id.partuuid[0]) { vp = append_ascii(vp, "PARTUUID="); vp = append_ascii(vp, esp_id.partuuid); vp = append_ascii(vp, "\n"); }
        if (esp_id.fs_uuid[0])  { vp = append_ascii(vp, "UUID=");     vp = append_ascii(vp, esp_id.fs_uuid);  vp = append_ascii(vp, "\n"); }
        if (esp_id.lba_range[0]){ vp = append_ascii(vp, "LBA=");      vp = append_ascii(vp, esp_id.lba_range);vp = append_ascii(vp, "\n"); }
        if (esp_id.bus[0])      { vp = append_ascii(vp, "BUS=");      vp = append_ascii(vp, esp_id.bus);      vp = append_ascii(vp, "\n"); }
        if (vp > esp_var) {
            (void)rt->SetVariable(L"XpLinux3dBootEsp", &guid_xp3d,
                                  EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
                                  (UINTN)(vp - esp_var), esp_var);
        }
    }

    static CHAR16 kernel_cmdline[512];
    CHAR16 *cp = kernel_cmdline;
    if (chosen_action == 1) {
        uint8_t flag = 1;
        if (rt && rt->SetVariable) {
            (void)rt->SetVariable(L"XpLinux3dInstall", &guid_xp3d,
                                  EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
                                  sizeof(flag), &flag);
        }
        cp = wappend_wstr(cp, L"console=tty0 loglevel=3 intel_idle.max_cstate=1 transparent_hugepage=madvise i915.fastboot=1 xplinux_install_emmc=1");
    } else {
        cp = wappend_wstr(cp, L"console=tty0 quiet loglevel=3 vt.global_cursor_default=0 intel_idle.max_cstate=1 transparent_hugepage=madvise i915.fastboot=1");
    }
    if (esp_id.partuuid[0]) { cp = wappend_wstr(cp, L" xplinux_esp_partuuid="); cp = wappend_ascii(cp, esp_id.partuuid); }
    if (esp_id.fs_uuid[0])  { cp = wappend_wstr(cp, L" xplinux_esp_uuid=");     cp = wappend_ascii(cp, esp_id.fs_uuid); }
    if (esp_id.lba_range[0]){ cp = wappend_wstr(cp, L" xplinux_esp_lba=");      cp = wappend_ascii(cp, esp_id.lba_range); }
    if (esp_id.bus[0])      { cp = wappend_wstr(cp, L" xplinux_boot_bus=");     cp = wappend_ascii(cp, esp_id.bus); }

    const CHAR16 *uki_primary = L"\\EFI\\LINUX3D\\XPLINUX3D.EFI";
    const CHAR16 *uki_alt     = L"\\EFI\\LINUX\\XPLINUX3D.EFI";
    EFI_STATUS st = chainload_efi(ImageHandle, SystemTable, dev_handle, uki_primary, kernel_cmdline);
    if (EFI_ERROR(st)) {
        st = chainload_efi(ImageHandle, SystemTable, dev_handle, uki_alt, kernel_cmdline);
    }
    if (EFI_ERROR(st) && has_xpvtx) {
        (void)chainload_efi(ImageHandle, SystemTable, dev_handle, L"\\EFI\\XPVTX\\XpVtx.efi", NULL);
    }
    for (;;) bs->Stall(1000000);
}
