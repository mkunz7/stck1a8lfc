/*
 * BayTrailWin64Shim.c
 *
 * Standalone 64-bit (X64) UEFI ACPI Table Patcher & Chainloader for the
 * Intel Compute Stick STCK1A8LFC (Bay Trail-T Atom Z3735F, BIOS FCBYT10H.86A).
 *
 * In "Ubuntu 14.04 LTS 64-bit" BIOS mode, FCBYT10H.86A already initializes all
 * silicon, LPSS/SCC ACPI-mode straps, IGD OpRegion/VBT, and the 820-byte GNVS
 * memory structure identically to "Windows 8.1/10 32-bit" mode, while keeping
 * full 64-bit UEFI Boot & Runtime Services. The only blockers for 64-bit
 * Windows are three static ACPI tables (FACP lacking HW_REDUCED_ACPI, DSDT
 * carrying Ubuntu-14.04-specific workarounds, and missing BCFG).
 *
 * This shim:
 *   1. Reads the live EFI64 GNVS physical address from the active DSDT and the
 *      live FACS physical address from the active FACP.
 *   2. Allocates EfiACPIReclaimMemory (< 4 GiB) for the genuine Windows-mode
 *      DSDT (relocated to the live GNVS address), Windows-mode FACP
 *      (HW_REDUCED_ACPI = 1, pointing to the new DSDT and live FACS), and
 *      Windows-mode BCFG, recalculating all ACPI checksums.
 *   3. Installs rebuilt XSDT and RSDT tables into both ACPI 2.0 and ACPI 1.0
 *      RSDP structures.
 *   4. Chainloads 64-bit Windows (\EFI\Microsoft\Boot\bootmgfw.efi) or, for
 *      live hardware verification / dual-boot, 64-bit Linux GRUB.
 */

#include <stdint.h>
#include <stddef.h>
#include "win_acpi_blobs.h"

/* Basic UEFI x86_64 types (compiled with -target x86_64-unknown-windows => ms_abi) */
typedef uint64_t EFI_STATUS;
typedef uint64_t UINTN;
typedef uint64_t EFI_PHYSICAL_ADDRESS;
typedef uint16_t CHAR16;
typedef uint8_t  BOOLEAN;
typedef void    *EFI_HANDLE;
typedef void    *EFI_EVENT;

#define EFI_SUCCESS               0ULL
#define EFI_ERR(x)                (0x8000000000000000ULL | (uint64_t)(x))
#define EFI_NOT_FOUND             EFI_ERR(14)
#define EFI_ERROR(s)              (((int64_t)(s)) < 0)

#define AllocateMaxAddress        1
#define EfiLoaderData             2
#define EfiACPIReclaimMemory      9

#define EFI_FILE_MODE_READ        0x0000000000000001ULL

typedef struct {
    uint32_t Data1;
    uint16_t Data2;
    uint16_t Data3;
    uint8_t  Data4[8];
} EFI_GUID;

typedef struct {
    uint64_t Signature;
    uint32_t Revision;
    uint32_t HeaderSize;
    uint32_t CRC32;
    uint32_t Reserved;
} EFI_TABLE_HEADER;

typedef struct {
    uint16_t ScanCode;
    CHAR16   UnicodeChar;
} EFI_INPUT_KEY;

typedef struct _EFI_SIMPLE_TEXT_INPUT_PROTOCOL {
    EFI_STATUS (*Reset)(struct _EFI_SIMPLE_TEXT_INPUT_PROTOCOL *This, BOOLEAN ExtendedVerification);
    EFI_STATUS (*ReadKeyStroke)(struct _EFI_SIMPLE_TEXT_INPUT_PROTOCOL *This, EFI_INPUT_KEY *Key);
    EFI_EVENT  WaitForKey;
} EFI_SIMPLE_TEXT_INPUT_PROTOCOL;

typedef struct _EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL {
    void       *Reset;
    EFI_STATUS (*OutputString)(struct _EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This, const CHAR16 *String);
    void       *TestString;
    void       *QueryMode;
    void       *SetMode;
    EFI_STATUS (*SetAttribute)(struct _EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This, UINTN Attribute);
    EFI_STATUS (*ClearScreen)(struct _EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This);
    void       *SetCursorPosition;
    void       *EnableCursor;
    void       *Mode;
} EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL;

typedef struct {
    uint8_t Type;
    uint8_t SubType;
    uint8_t Length[2];
} EFI_DEVICE_PATH_PROTOCOL;

typedef struct {
    EFI_GUID VendorGuid;
    void    *VendorTable;
} EFI_CONFIGURATION_TABLE;

typedef enum {
    AllHandles = 0,
    ByRegisterNotify = 1,
    ByProtocol = 2
} EFI_LOCATE_SEARCH_TYPE;

typedef struct {
    EFI_TABLE_HEADER Hdr;

    /* Task Priority Services */
    void *RaiseTPL;
    void *RestoreTPL;

    /* Memory Services */
    EFI_STATUS (*AllocatePages)(int Type, int MemoryType, UINTN Pages, EFI_PHYSICAL_ADDRESS *Memory);
    EFI_STATUS (*FreePages)(EFI_PHYSICAL_ADDRESS Memory, UINTN Pages);
    void *GetMemoryMap;
    EFI_STATUS (*AllocatePool)(int PoolType, UINTN Size, void **Buffer);
    EFI_STATUS (*FreePool)(void *Buffer);

    /* Event & Timer Services */
    void *CreateEvent;
    void *SetTimer;
    void *WaitForEvent;
    void *SignalEvent;
    void *CloseEvent;
    void *CheckEvent;

    /* Protocol Handler Services */
    void *InstallProtocolInterface;
    void *ReinstallProtocolInterface;
    void *UninstallProtocolInterface;
    EFI_STATUS (*HandleProtocol)(EFI_HANDLE Handle, const EFI_GUID *Protocol, void **Interface);
    void *Reserved;
    void *RegisterProtocolNotify;
    void *LocateHandle;
    void *LocateDevicePath;
    EFI_STATUS (*InstallConfigurationTable)(const EFI_GUID *Guid, void *Table);

    /* Image Services */
    EFI_STATUS (*LoadImage)(BOOLEAN BootPolicy, EFI_HANDLE ParentImageHandle,
                            EFI_DEVICE_PATH_PROTOCOL *DevicePath, void *SourceBuffer,
                            UINTN SourceSize, EFI_HANDLE *ImageHandle);
    EFI_STATUS (*StartImage)(EFI_HANDLE ImageHandle, UINTN *ExitDataSize, CHAR16 **ExitData);
    void *Exit;
    void *UnloadImage;
    void *ExitBootServices;

    /* Miscellaneous Services */
    void *GetNextMonotonicCount;
    EFI_STATUS (*Stall)(UINTN Microseconds);
    EFI_STATUS (*SetWatchdogTimer)(UINTN Timeout, uint64_t WatchdogCode, UINTN DataSize, CHAR16 *WatchdogData);

    /* DriverSupport Services */
    void *ConnectController;
    void *DisconnectController;

    /* Open and Close Protocol Services */
    void *OpenProtocol;
    void *CloseProtocol;
    void *OpenProtocolInformation;

    /* Library Services */
    void *ProtocolsPerHandle;
    EFI_STATUS (*LocateHandleBuffer)(EFI_LOCATE_SEARCH_TYPE SearchType, const EFI_GUID *Protocol,
                                     void *SearchKey, UINTN *NoHandles, EFI_HANDLE **Buffer);
    void *LocateProtocol;
    void *InstallMultipleProtocolInterfaces;
    void *UninstallMultipleProtocolInterfaces;

    /* 32-bit CRC Services */
    void *CalculateCrc32;

    /* Miscellaneous Services (cont.) */
    void *CopyMem;
    void *SetMem;
    void *CreateEventEx;
} EFI_BOOT_SERVICES;

typedef struct {
    EFI_TABLE_HEADER                 Hdr;
    CHAR16                          *FirmwareVendor;
    uint32_t                         FirmwareRevision;
    uint32_t                         _Pad0;
    EFI_HANDLE                       ConsoleInHandle;
    EFI_SIMPLE_TEXT_INPUT_PROTOCOL  *ConIn;
    EFI_HANDLE                       ConsoleOutHandle;
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *ConOut;
    EFI_HANDLE                       StandardErrorHandle;
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *StdErr;
    void                            *RuntimeServices;
    EFI_BOOT_SERVICES               *BootServices;
    UINTN                            NumberOfTableEntries;
    EFI_CONFIGURATION_TABLE         *ConfigurationTable;
} EFI_SYSTEM_TABLE;

typedef struct {
    uint32_t                  Revision;
    uint32_t                  _Pad0;
    EFI_HANDLE                ParentHandle;
    EFI_SYSTEM_TABLE         *SystemTable;
    EFI_HANDLE                DeviceHandle;
    EFI_DEVICE_PATH_PROTOCOL *FilePath;
    void                     *Reserved;
    uint32_t                  LoadOptionsSize;
    uint32_t                  _Pad1;
    void                     *LoadOptions;
    void                     *ImageBase;
    uint64_t                  ImageSize;
    uint32_t                  ImageCodeType;
    uint32_t                  ImageDataType;
    void                     *Unload;
} EFI_LOADED_IMAGE_PROTOCOL;

typedef struct _EFI_FILE_PROTOCOL {
    uint64_t   Revision;
    EFI_STATUS (*Open)(struct _EFI_FILE_PROTOCOL *This, struct _EFI_FILE_PROTOCOL **NewHandle,
                       const CHAR16 *FileName, uint64_t OpenMode, uint64_t Attributes);
    EFI_STATUS (*Close)(struct _EFI_FILE_PROTOCOL *This);
    void      *Delete;
    EFI_STATUS (*Read)(struct _EFI_FILE_PROTOCOL *This, UINTN *BufferSize, void *Buffer);
    void      *Write;
    void      *GetPosition;
    void      *SetPosition;
    void      *GetInfo;
    void      *SetInfo;
    void      *Flush;
} EFI_FILE_PROTOCOL;

typedef struct _EFI_SIMPLE_FILE_SYSTEM_PROTOCOL {
    uint64_t   Revision;
    EFI_STATUS (*OpenVolume)(struct _EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *This, EFI_FILE_PROTOCOL **Root);
} EFI_SIMPLE_FILE_SYSTEM_PROTOCOL;

/* Packed ACPI structures */
#pragma pack(push, 1)
typedef struct {
    char     Signature[8];        /* "RSD PTR " */
    uint8_t  Checksum;            /* First 20 bytes */
    char     OemId[6];
    uint8_t  Revision;            /* 0 = ACPI 1.0, 2 = ACPI 2.0+ */
    uint32_t RsdtAddress;
    uint32_t Length;              /* 36 for ACPI 2.0+ */
    uint64_t XsdtAddress;
    uint8_t  ExtendedChecksum;    /* Entire Length bytes */
    uint8_t  Reserved[3];
} ACPI_RSDP;

typedef struct {
    char     Signature[4];
    uint32_t Length;
    uint8_t  Revision;
    uint8_t  Checksum;
    char     OemId[6];
    char     OemTableId[8];
    uint32_t OemRevision;
    uint32_t CreatorId;
    uint32_t CreatorRevision;
} ACPI_SDT_HEADER;
#pragma pack(pop)

/* Well-known UEFI GUIDs */
static const EFI_GUID gEfiAcpi20TableGuid = {
    0x8868e871, 0xe4f1, 0x11d3, { 0xbc, 0x22, 0x00, 0x80, 0xc7, 0x3c, 0x88, 0x81 }
};
static const EFI_GUID gEfiAcpi10TableGuid = {
    0xeb9d2d30, 0x2d88, 0x11d3, { 0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d }
};
static const EFI_GUID gEfiLoadedImageProtocolGuid = {
    0x5b1b31a1, 0x9562, 0x11d2, { 0x8e, 0x3f, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b }
};
static const EFI_GUID gEfiSimpleFileSystemProtocolGuid = {
    0x964e5b22, 0x6459, 0x11d2, { 0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b }
};
static const EFI_GUID gEfiDevicePathProtocolGuid = {
    0x09576e91, 0x6d3f, 0x11d2, { 0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b }
};

static EFI_SYSTEM_TABLE  *gST;
static EFI_BOOT_SERVICES *gBS;

/* Freestanding memory helpers (named with bts_ prefix; compiler intrinsic memcpy/memset also provided) */
void *memcpy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n--) *d++ = *s++;
    return dst;
}

void *memset(void *dst, int c, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    while (n--) *d++ = (uint8_t)c;
    return dst;
}

int memcmp(const void *a, const void *b, size_t n) {
    const uint8_t *p = (const uint8_t *)a;
    const uint8_t *q = (const uint8_t *)b;
    while (n--) {
        if (*p != *q) return (int)*p - (int)*q;
        p++; q++;
    }
    return 0;
}

static int guid_eq(const EFI_GUID *a, const EFI_GUID *b) {
    return memcmp(a, b, sizeof(EFI_GUID)) == 0;
}

static void con_print(const CHAR16 *s) {
    if (gST && gST->ConOut) {
        gST->ConOut->OutputString(gST->ConOut, s);
    }
}

static void con_hex(uint64_t val, int digits) {
    CHAR16 buf[20];
    int i;
    buf[0] = L'0';
    buf[1] = L'x';
    for (i = 0; i < digits; i++) {
        uint8_t nib = (uint8_t)((val >> ((digits - 1 - i) * 4)) & 0xFULL);
        buf[2 + i] = (CHAR16)(nib < 10 ? (L'0' + nib) : (L'A' + (nib - 10)));
    }
    buf[2 + digits] = 0;
    con_print(buf);
}

static uint8_t acpi_sum(const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    uint8_t s = 0;
    size_t i;
    for (i = 0; i < len; i++) s = (uint8_t)(s + p[i]);
    return s;
}

static void acpi_fix_checksum(void *table, size_t len, size_t csum_offset) {
    uint8_t *p = (uint8_t *)table;
    p[csum_offset] = 0;
    p[csum_offset] = (uint8_t)(0U - acpi_sum(p, len));
}

static void write_u32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static void write_u64_le(uint8_t *p, uint64_t v) {
    write_u32_le(p, (uint32_t)(v & 0xFFFFFFFFULL));
    write_u32_le(p + 4, (uint32_t)(v >> 32));
}

static uint32_t read_u32_le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t read_u64_le(const uint8_t *p) {
    return (uint64_t)read_u32_le(p) | ((uint64_t)read_u32_le(p + 4) << 32);
}

/* Allocate EfiACPIReclaimMemory pages strictly below 4 GiB */
static void *alloc_acpi_low(size_t byte_len) {
    EFI_PHYSICAL_ADDRESS addr = 0xFFFFFFFFULL;
    UINTN pages = (byte_len + 4095ULL) / 4096ULL;
    if (EFI_ERROR(gBS->AllocatePages(AllocateMaxAddress, EfiACPIReclaimMemory, pages, &addr))) {
        return NULL;
    }
    memset((void *)(uintptr_t)addr, 0, pages * 4096ULL);
    return (void *)(uintptr_t)addr;
}

/* Scan an AML DSDT blob for: OperationRegion (GNVS, SystemMemory, DWordConst <addr>, ...)
 * Binary encoding: 5B 80 'G' 'N' 'V' 'S' 00 0C <u32_addr>
 */
static int find_gnvs_addr_offset(const uint8_t *dsdt, size_t len, size_t *out_addr_offset) {
    static const uint8_t pat[8] = { 0x5B, 0x80, 'G', 'N', 'V', 'S', 0x00, 0x0C };
    size_t i;
    if (len < 16) return 0;
    for (i = 0; i + 12 <= len; i++) {
        if (memcmp(dsdt + i, pat, 8) == 0) {
            *out_addr_offset = i + 8;
            return 1;
        }
    }
    return 0;
}

static EFI_STATUS patch_acpi_tables_for_windows(void) {
    ACPI_RSDP *rsdp20 = NULL;
    ACPI_RSDP *rsdp10 = NULL;
    UINTN i;

    for (i = 0; i < gST->NumberOfTableEntries; i++) {
        if (guid_eq(&gST->ConfigurationTable[i].VendorGuid, &gEfiAcpi20TableGuid)) {
            rsdp20 = (ACPI_RSDP *)gST->ConfigurationTable[i].VendorTable;
        } else if (guid_eq(&gST->ConfigurationTable[i].VendorGuid, &gEfiAcpi10TableGuid)) {
            rsdp10 = (ACPI_RSDP *)gST->ConfigurationTable[i].VendorTable;
        }
    }

    ACPI_RSDP *primary = rsdp20 ? rsdp20 : rsdp10;
    if (!primary || memcmp(primary->Signature, "RSD PTR ", 8) != 0) {
        con_print(L"[!] ERROR: ACPI RSDP not found in EFI ConfigurationTable.\r\n");
        return EFI_NOT_FOUND;
    }

    ACPI_SDT_HEADER *orig_xsdt = NULL;
    ACPI_SDT_HEADER *orig_rsdt = NULL;
    if (rsdp20 && rsdp20->Revision >= 2 && rsdp20->XsdtAddress != 0) {
        orig_xsdt = (ACPI_SDT_HEADER *)(uintptr_t)rsdp20->XsdtAddress;
    }
    if (primary->RsdtAddress != 0) {
        orig_rsdt = (ACPI_SDT_HEADER *)(uintptr_t)primary->RsdtAddress;
    }
    if (!orig_xsdt && !orig_rsdt) {
        con_print(L"[!] ERROR: Neither XSDT nor RSDT present in RSDP.\r\n");
        return EFI_NOT_FOUND;
    }

    /* Locate live FACP (and check whether BCFG is already installed) */
    const uint8_t *live_facp = NULL;
    int has_bcfg_already = 0;

    if (orig_xsdt && memcmp(orig_xsdt->Signature, "XSDT", 4) == 0 && orig_xsdt->Length >= sizeof(ACPI_SDT_HEADER)) {
        size_t count = (orig_xsdt->Length - sizeof(ACPI_SDT_HEADER)) / 8;
        const uint8_t *entries = (const uint8_t *)orig_xsdt + sizeof(ACPI_SDT_HEADER);
        size_t k;
        for (k = 0; k < count; k++) {
            uint64_t taddr = read_u64_le(entries + k * 8);
            if (!taddr) continue;
            const ACPI_SDT_HEADER *th = (const ACPI_SDT_HEADER *)(uintptr_t)taddr;
            if (memcmp(th->Signature, "FACP", 4) == 0) live_facp = (const uint8_t *)th;
            if (memcmp(th->Signature, "BCFG", 4) == 0) has_bcfg_already = 1;
        }
    }
    if (!live_facp && orig_rsdt && memcmp(orig_rsdt->Signature, "RSDT", 4) == 0 && orig_rsdt->Length >= sizeof(ACPI_SDT_HEADER)) {
        size_t count = (orig_rsdt->Length - sizeof(ACPI_SDT_HEADER)) / 4;
        const uint8_t *entries = (const uint8_t *)orig_rsdt + sizeof(ACPI_SDT_HEADER);
        size_t k;
        for (k = 0; k < count; k++) {
            uint32_t taddr = read_u32_le(entries + k * 4);
            if (!taddr) continue;
            const ACPI_SDT_HEADER *th = (const ACPI_SDT_HEADER *)(uintptr_t)taddr;
            if (memcmp(th->Signature, "FACP", 4) == 0) live_facp = (const uint8_t *)th;
            if (memcmp(th->Signature, "BCFG", 4) == 0) has_bcfg_already = 1;
        }
    }

    if (!live_facp) {
        con_print(L"[!] ERROR: Live FACP (FADT) not found in XSDT/RSDT.\r\n");
        return EFI_NOT_FOUND;
    }

    uint32_t live_facp_len = read_u32_le(live_facp + 4);
    uint32_t live_flags = (live_facp_len >= 116) ? read_u32_le(live_facp + 112) : 0;
    if ((live_flags & (1U << 20)) && has_bcfg_already) {
        con_print(L"[*] ACPI tables already have HW_REDUCED_ACPI=1 & BCFG; skipping patch.\r\n");
        return EFI_SUCCESS;
    }

    /* Extract live FACS & live DSDT addresses from active FACP */
    uint32_t live_facs32 = (live_facp_len >= 40) ? read_u32_le(live_facp + 36) : 0;
    uint32_t live_dsdt32 = (live_facp_len >= 44) ? read_u32_le(live_facp + 40) : 0;
    uint64_t live_facs64 = (live_facp_len >= 140) ? read_u64_le(live_facp + 132) : (uint64_t)live_facs32;
    uint64_t live_dsdt64 = (live_facp_len >= 148) ? read_u64_le(live_facp + 140) : (uint64_t)live_dsdt32;
    if (!live_dsdt64) live_dsdt64 = (uint64_t)live_dsdt32;
    if (!live_facs64) live_facs64 = (uint64_t)live_facs32;

    if (!live_dsdt64) {
        con_print(L"[!] ERROR: Live DSDT pointer in FACP is NULL.\r\n");
        return EFI_NOT_FOUND;
    }

    const uint8_t *live_dsdt = (const uint8_t *)(uintptr_t)live_dsdt64;
    uint32_t live_dsdt_len = read_u32_le(live_dsdt + 4);

    con_print(L"[*] Live FACP="); con_hex((uint64_t)(uintptr_t)live_facp, 8);
    con_print(L" Flags="); con_hex(live_flags, 8);
    con_print(L" Live DSDT="); con_hex(live_dsdt64, 8);
    con_print(L" len="); con_hex(live_dsdt_len, 4);
    con_print(L"\r\n");

    /* Find live GNVS physical address inside active DSDT (or keep embedded default in QEMU test) */
    uint32_t live_gnvs_addr = 0;
    size_t live_gnvs_off = 0;
    if (find_gnvs_addr_offset(live_dsdt, live_dsdt_len, &live_gnvs_off)) {
        live_gnvs_addr = read_u32_le(live_dsdt + live_gnvs_off);
        con_print(L"[*] Found live Bay Trail GNVS @ ");
        con_hex(live_gnvs_addr, 8);
        con_print(L" (DSDT+"); con_hex(live_gnvs_off, 4); con_print(L")\r\n");
    } else {
        con_print(L"[!] Note: Live DSDT has no Bay Trail GNVS OpRegion (QEMU/generic firmware test).\r\n");
    }

    /* 1. Allocate and prepare patched Windows DSDT */
    uint8_t *new_dsdt = (uint8_t *)alloc_acpi_low(sizeof(gWinDsdtBlob));
    uint8_t *new_facp = (uint8_t *)alloc_acpi_low(sizeof(gWinFacpBlob));
    uint8_t *new_bcfg = (uint8_t *)alloc_acpi_low(sizeof(gWinBcfgBlob));
    if (!new_dsdt || !new_facp || !new_bcfg) {
        con_print(L"[!] ERROR: Failed to allocate low EfiACPIReclaimMemory.\r\n");
        return EFI_ERR(9);
    }

    memcpy(new_dsdt, gWinDsdtBlob, sizeof(gWinDsdtBlob));
    if (live_gnvs_addr != 0) {
        size_t win_gnvs_off = 0;
        if (!find_gnvs_addr_offset(new_dsdt, sizeof(gWinDsdtBlob), &win_gnvs_off)) {
            con_print(L"[!] ERROR: GNVS pattern missing in embedded Windows DSDT!\r\n");
            return EFI_NOT_FOUND;
        }
        write_u32_le(new_dsdt + win_gnvs_off, live_gnvs_addr);
    }
    acpi_fix_checksum(new_dsdt, sizeof(gWinDsdtBlob), 9);

    /* 2. Prepare patched Windows FACP (HW_REDUCED_ACPI = 1) */
    memcpy(new_facp, gWinFacpBlob, sizeof(gWinFacpBlob));
    uint32_t new_dsdt_addr32 = (uint32_t)(uintptr_t)new_dsdt;
    write_u32_le(new_facp + 36, live_facs32);
    write_u32_le(new_facp + 40, new_dsdt_addr32);
    write_u64_le(new_facp + 132, live_facs64);
    write_u64_le(new_facp + 140, (uint64_t)new_dsdt_addr32);
    acpi_fix_checksum(new_facp, sizeof(gWinFacpBlob), 9);

    /* 3. Prepare Windows BCFG */
    memcpy(new_bcfg, gWinBcfgBlob, sizeof(gWinBcfgBlob));
    acpi_fix_checksum(new_bcfg, sizeof(gWinBcfgBlob), 9);

    /* 4. Build updated XSDT (replacing FACP, appending BCFG) */
    ACPI_SDT_HEADER *new_xsdt = NULL;
    if (orig_xsdt && memcmp(orig_xsdt->Signature, "XSDT", 4) == 0) {
        size_t old_count = (orig_xsdt->Length - sizeof(ACPI_SDT_HEADER)) / 8;
        const uint8_t *old_entries = (const uint8_t *)orig_xsdt + sizeof(ACPI_SDT_HEADER);
        size_t max_new_len = sizeof(ACPI_SDT_HEADER) + (old_count + 2) * 8;
        new_xsdt = (ACPI_SDT_HEADER *)alloc_acpi_low(max_new_len);
        if (!new_xsdt) return EFI_ERR(9);

        memcpy(new_xsdt, orig_xsdt, sizeof(ACPI_SDT_HEADER));
        uint8_t *dst_entries = (uint8_t *)new_xsdt + sizeof(ACPI_SDT_HEADER);
        size_t out_idx = 0;
        int facp_written = 0;
        int bcfg_written = 0;
        size_t k;

        for (k = 0; k < old_count; k++) {
            uint64_t taddr = read_u64_le(old_entries + k * 8);
            if (!taddr) continue;
            const ACPI_SDT_HEADER *th = (const ACPI_SDT_HEADER *)(uintptr_t)taddr;
            if (memcmp(th->Signature, "FACP", 4) == 0) {
                if (!facp_written) {
                    write_u64_le(dst_entries + out_idx * 8, (uint64_t)(uintptr_t)new_facp);
                    out_idx++;
                    facp_written = 1;
                }
                continue;
            }
            if (memcmp(th->Signature, "BCFG", 4) == 0) {
                bcfg_written = 1;
            }
            write_u64_le(dst_entries + out_idx * 8, taddr);
            out_idx++;
        }
        if (!facp_written) {
            write_u64_le(dst_entries + out_idx * 8, (uint64_t)(uintptr_t)new_facp);
            out_idx++;
        }
        if (!bcfg_written) {
            write_u64_le(dst_entries + out_idx * 8, (uint64_t)(uintptr_t)new_bcfg);
            out_idx++;
        }
        new_xsdt->Length = (uint32_t)(sizeof(ACPI_SDT_HEADER) + out_idx * 8);
        acpi_fix_checksum(new_xsdt, new_xsdt->Length, 9);
    }

    /* 5. Build updated RSDT (replacing FACP, appending BCFG) */
    ACPI_SDT_HEADER *new_rsdt = NULL;
    if (orig_rsdt && memcmp(orig_rsdt->Signature, "RSDT", 4) == 0) {
        size_t old_count = (orig_rsdt->Length - sizeof(ACPI_SDT_HEADER)) / 4;
        const uint8_t *old_entries = (const uint8_t *)orig_rsdt + sizeof(ACPI_SDT_HEADER);
        size_t max_new_len = sizeof(ACPI_SDT_HEADER) + (old_count + 2) * 4;
        new_rsdt = (ACPI_SDT_HEADER *)alloc_acpi_low(max_new_len);
        if (!new_rsdt) return EFI_ERR(9);

        memcpy(new_rsdt, orig_rsdt, sizeof(ACPI_SDT_HEADER));
        uint8_t *dst_entries = (uint8_t *)new_rsdt + sizeof(ACPI_SDT_HEADER);
        size_t out_idx = 0;
        int facp_written = 0;
        int bcfg_written = 0;
        size_t k;

        for (k = 0; k < old_count; k++) {
            uint32_t taddr = read_u32_le(old_entries + k * 4);
            if (!taddr) continue;
            const ACPI_SDT_HEADER *th = (const ACPI_SDT_HEADER *)(uintptr_t)taddr;
            if (memcmp(th->Signature, "FACP", 4) == 0) {
                if (!facp_written) {
                    write_u32_le(dst_entries + out_idx * 4, (uint32_t)(uintptr_t)new_facp);
                    out_idx++;
                    facp_written = 1;
                }
                continue;
            }
            if (memcmp(th->Signature, "BCFG", 4) == 0) {
                bcfg_written = 1;
            }
            write_u32_le(dst_entries + out_idx * 4, taddr);
            out_idx++;
        }
        if (!facp_written) {
            write_u32_le(dst_entries + out_idx * 4, (uint32_t)(uintptr_t)new_facp);
            out_idx++;
        }
        if (!bcfg_written) {
            write_u32_le(dst_entries + out_idx * 4, (uint32_t)(uintptr_t)new_bcfg);
            out_idx++;
        }
        new_rsdt->Length = (uint32_t)(sizeof(ACPI_SDT_HEADER) + out_idx * 4);
        acpi_fix_checksum(new_rsdt, new_rsdt->Length, 9);
    }

    /* 6. Update RSDP 2.0 and RSDP 1.0 (in-place and via InstallConfigurationTable fallback) */
    if (rsdp20) {
        ACPI_RSDP *target20 = rsdp20;
        if (new_rsdt) target20->RsdtAddress = (uint32_t)(uintptr_t)new_rsdt;
        if (new_xsdt) target20->XsdtAddress = (uint64_t)(uintptr_t)new_xsdt;
        acpi_fix_checksum(target20, 20, 8);
        if (target20->Revision >= 2 && target20->Length >= 36) {
            acpi_fix_checksum(target20, target20->Length, 32);
        }
        /* Verify write took effect (in case firmware placed RSDP in ROM on some emulator) */
        if ((new_xsdt && target20->XsdtAddress != (uint64_t)(uintptr_t)new_xsdt) ||
            acpi_sum(target20, 20) != 0) {
            ACPI_RSDP *copy20 = (ACPI_RSDP *)alloc_acpi_low(sizeof(ACPI_RSDP));
            if (copy20) {
                memcpy(copy20, rsdp20, sizeof(ACPI_RSDP));
                if (new_rsdt) copy20->RsdtAddress = (uint32_t)(uintptr_t)new_rsdt;
                if (new_xsdt) copy20->XsdtAddress = (uint64_t)(uintptr_t)new_xsdt;
                acpi_fix_checksum(copy20, 20, 8);
                if (copy20->Revision >= 2 && copy20->Length >= 36) {
                    acpi_fix_checksum(copy20, copy20->Length, 32);
                }
                gBS->InstallConfigurationTable(&gEfiAcpi20TableGuid, copy20);
            }
        }
    }

    if (rsdp10 && rsdp10 != rsdp20 && new_rsdt) {
        rsdp10->RsdtAddress = (uint32_t)(uintptr_t)new_rsdt;
        acpi_fix_checksum(rsdp10, 20, 8);
        if (rsdp10->RsdtAddress != (uint32_t)(uintptr_t)new_rsdt || acpi_sum(rsdp10, 20) != 0) {
            ACPI_RSDP *copy10 = (ACPI_RSDP *)alloc_acpi_low(20);
            if (copy10) {
                memcpy(copy10, rsdp10, 20);
                copy10->RsdtAddress = (uint32_t)(uintptr_t)new_rsdt;
                acpi_fix_checksum(copy10, 20, 8);
                gBS->InstallConfigurationTable(&gEfiAcpi10TableGuid, copy10);
            }
        }
    }

    con_print(L"[+] Installed Windows ACPI tables: FACP=");
    con_hex((uint64_t)(uintptr_t)new_facp, 8);
    con_print(L" (Flags="); con_hex(read_u32_le(new_facp + 112), 8);
    con_print(L") DSDT="); con_hex((uint64_t)(uintptr_t)new_dsdt, 8);
    con_print(L" BCFG="); con_hex((uint64_t)(uintptr_t)new_bcfg, 8);
    con_print(L"\r\n");

    return EFI_SUCCESS;
}

static size_t wstrlen(const CHAR16 *s) {
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

static int file_exists_on_handle(EFI_HANDLE dev_handle, const CHAR16 *path) {
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs = NULL;
    EFI_FILE_PROTOCOL *root = NULL;
    EFI_FILE_PROTOCOL *file = NULL;
    if (EFI_ERROR(gBS->HandleProtocol(dev_handle, &gEfiSimpleFileSystemProtocolGuid, (void **)&fs)) || !fs) {
        return 0;
    }
    if (EFI_ERROR(fs->OpenVolume(fs, &root)) || !root) {
        return 0;
    }
    EFI_STATUS st = root->Open(root, &file, path, EFI_FILE_MODE_READ, 0);
    if (!EFI_ERROR(st) && file) {
        file->Close(file);
        root->Close(root);
        return 1;
    }
    root->Close(root);
    return 0;
}

/* Build full DevicePath = VolumeDevicePath + FilePathMediaDevicePath + EndDevicePath */
static EFI_DEVICE_PATH_PROTOCOL *build_file_device_path(EFI_HANDLE dev_handle, const CHAR16 *file_path) {
    EFI_DEVICE_PATH_PROTOCOL *vol_dp = NULL;
    if (EFI_ERROR(gBS->HandleProtocol(dev_handle, &gEfiDevicePathProtocolGuid, (void **)&vol_dp)) || !vol_dp) {
        return NULL;
    }

    const uint8_t *cur = (const uint8_t *)vol_dp;
    size_t prefix_len = 0;
    while (!(cur[0] == 0x7F && cur[1] == 0xFF)) {
        uint16_t node_len = (uint16_t)cur[2] | ((uint16_t)cur[3] << 8);
        if (node_len < 4) return NULL;
        prefix_len += node_len;
        cur += node_len;
    }

    size_t path_bytes = (wstrlen(file_path) + 1) * sizeof(CHAR16);
    size_t file_node_len = 4 + path_bytes;
    size_t total_len = prefix_len + file_node_len + 4;

    uint8_t *buf = NULL;
    if (EFI_ERROR(gBS->AllocatePool(EfiLoaderData, total_len, (void **)&buf)) || !buf) {
        return NULL;
    }

    memcpy(buf, vol_dp, prefix_len);
    uint8_t *fnode = buf + prefix_len;
    fnode[0] = 0x04; /* MEDIA_DEVICE_PATH */
    fnode[1] = 0x04; /* MEDIA_FILEPATH_DP */
    fnode[2] = (uint8_t)(file_node_len & 0xFFU);
    fnode[3] = (uint8_t)((file_node_len >> 8) & 0xFFU);
    memcpy(fnode + 4, file_path, path_bytes);

    uint8_t *end_node = fnode + file_node_len;
    end_node[0] = 0x7F; /* END_DEVICE_PATH_TYPE */
    end_node[1] = 0xFF; /* END_ENTIRE_DEVICE_PATH_SUBTYPE */
    end_node[2] = 4;
    end_node[3] = 0;

    return (EFI_DEVICE_PATH_PROTOCOL *)buf;
}

static EFI_STATUS try_boot_file_on_handle(EFI_HANDLE parent_img, EFI_HANDLE dev_handle, const CHAR16 *path) {
    if (!file_exists_on_handle(dev_handle, path)) {
        return EFI_NOT_FOUND;
    }

    EFI_DEVICE_PATH_PROTOCOL *dp = build_file_device_path(dev_handle, path);
    if (!dp) return EFI_NOT_FOUND;

    con_print(L"[*] Chainloading: ");
    con_print(path);
    con_print(L"\r\n");

    EFI_HANDLE child = NULL;
    EFI_STATUS st = gBS->LoadImage(0, parent_img, dp, NULL, 0, &child);
    gBS->FreePool(dp);
    if (EFI_ERROR(st) || !child) {
        con_print(L"[!] LoadImage failed: "); con_hex(st, 16); con_print(L"\r\n");
        return st;
    }

    st = gBS->StartImage(child, NULL, NULL);
    con_print(L"[!] StartImage returned: "); con_hex(st, 16); con_print(L"\r\n");
    return st;
}

static EFI_STATUS scan_and_boot(EFI_HANDLE parent_img, EFI_HANDLE own_dev,
                                const CHAR16 *path, int skip_own_dev) {
    /* Try own volume first unless told to skip it */
    if (!skip_own_dev && own_dev) {
        if (!EFI_ERROR(try_boot_file_on_handle(parent_img, own_dev, path))) {
            return EFI_SUCCESS;
        }
    }

    UINTN count = 0;
    EFI_HANDLE *handles = NULL;
    if (EFI_ERROR(gBS->LocateHandleBuffer(ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &count, &handles))) {
        return EFI_NOT_FOUND;
    }

    UINTN i;
    for (i = 0; i < count; i++) {
        if (handles[i] == own_dev) continue;
        if (!EFI_ERROR(try_boot_file_on_handle(parent_img, handles[i], path))) {
            gBS->FreePool(handles);
            return EFI_SUCCESS;
        }
    }

    gBS->FreePool(handles);
    return EFI_NOT_FOUND;
}

EFI_STATUS efi_main(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable) {
    gST = SystemTable;
    gBS = SystemTable->BootServices;

    /* Disable 5-minute UEFI watchdog timer during interactive/OS load */
    gBS->SetWatchdogTimer(0, 0, 0, NULL);

    if (gST->ConOut) {
        gST->ConOut->SetAttribute(gST->ConOut, 0x0F);
    }
    con_print(L"\r\n=== BayTrailWin64Shim v1.0 (STCK1A8LFC Native X64 Windows ACPI Loader) ===\r\n");

    EFI_STATUS st = patch_acpi_tables_for_windows();
    if (EFI_ERROR(st)) {
        con_print(L"[!] ACPI patch step failed (status="); con_hex(st, 16); con_print(L"). Pausing 5s...\r\n");
        gBS->Stall(5000000ULL);
    }

    EFI_LOADED_IMAGE_PROTOCOL *own_img = NULL;
    gBS->HandleProtocol(ImageHandle, &gEfiLoadedImageProtocolGuid, (void **)&own_img);
    EFI_HANDLE own_dev = own_img ? own_img->DeviceHandle : NULL;

    /* Brief 3-second hotkey window: [1] Quibble, [2] Microsoft BootMgr, [L] Linux GRUB, [Q] Exit to UEFI */
    int force_linux = 0;
    int prefer_ms   = 0;
    int has_quibble = (own_dev && file_exists_on_handle(own_dev, L"\\EFI\\quibble\\quibble.efi")) ? 1 : 0;
    if (gST->ConIn) {
        if (has_quibble) {
            con_print(L"[*] Press [1] Quibble (default in 3s), [2] Windows BootMgr, [L] Linux GRUB, or [Q] UEFI Shell...\r\n");
        } else {
            con_print(L"[*] Press [L] within 2s to force Linux GRUB test, [Q] to exit to UEFI, or wait for Windows x64...\r\n");
        }
        int max_ticks = has_quibble ? 30 : 20;
        int ticks;
        for (ticks = 0; ticks < max_ticks; ticks++) {
            EFI_INPUT_KEY key;
            if (!EFI_ERROR(gST->ConIn->ReadKeyStroke(gST->ConIn, &key))) {
                if (key.UnicodeChar == L'1') {
                    prefer_ms = 0;
                    break;
                }
                if (key.UnicodeChar == L'2') {
                    prefer_ms = 1;
                    break;
                }
                if (key.UnicodeChar == L'l' || key.UnicodeChar == L'L') {
                    force_linux = 1;
                    break;
                }
                if (key.UnicodeChar == L'q' || key.UnicodeChar == L'Q') {
                    con_print(L"[*] Exiting to UEFI Shell/Boot Manager with patched ACPI tables active.\r\n");
                    return EFI_SUCCESS;
                }
            }
            gBS->Stall(100000ULL); /* 100 ms */
        }
    }

    /* 1. Try 64-bit Quibble or Windows Boot Manager unless user pressed 'L' */
    if (!force_linux) {
        if (!prefer_ms && !EFI_ERROR(scan_and_boot(ImageHandle, own_dev, L"\\EFI\\quibble\\quibble.efi", 0))) {
            return EFI_SUCCESS;
        }
        if (!EFI_ERROR(scan_and_boot(ImageHandle, own_dev, L"\\EFI\\Microsoft\\Boot\\bootmgfw_x64.efi", 0))) {
            return EFI_SUCCESS;
        }
        if (!EFI_ERROR(scan_and_boot(ImageHandle, own_dev, L"\\EFI\\Microsoft\\Boot\\bootmgfw.efi", 0))) {
            return EFI_SUCCESS;
        }
        /* Optional QEMU/test payload */
        if (!EFI_ERROR(scan_and_boot(ImageHandle, own_dev, L"\\EFI\\BOOT\\test_payload_x64.efi", 0))) {
            return EFI_SUCCESS;
        }
        con_print(L"[*] \\EFI\\Microsoft\\Boot\\bootmgfw[_x64].efi not found yet; falling back to 64-bit Linux GRUB for ACPI verification...\r\n");
    }

    /* 2. Fallback / Verification mode: boot 64-bit Linux GRUB */
    if (!EFI_ERROR(scan_and_boot(ImageHandle, own_dev, L"\\EFI\\BOOT\\grubx64_real.efi", 0))) {
        return EFI_SUCCESS;
    }
    /* If this shim was installed at \EFI\ubuntu\grubx64.efi on the same volume, try \EFI\ubuntu\grubx64_orig.efi first */
    if (!EFI_ERROR(scan_and_boot(ImageHandle, own_dev, L"\\EFI\\ubuntu\\grubx64_orig.efi", 0))) {
        return EFI_SUCCESS;
    }
    /* Safe to boot \EFI\ubuntu\grubx64.efi on OTHER volumes (e.g. shim on USB -> Ubuntu on internal eMMC!) */
    if (!EFI_ERROR(scan_and_boot(ImageHandle, own_dev, L"\\EFI\\ubuntu\\grubx64.efi", 1))) {
        return EFI_SUCCESS;
    }

    con_print(L"[!] No chainload target found. Returning to UEFI firmware in 5s...\r\n");
    gBS->Stall(5000000ULL);
    return EFI_NOT_FOUND;
}
