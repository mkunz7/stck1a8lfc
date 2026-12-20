/*
 * test_payload_x64.c
 * Independent child EFI payload to verify BayTrailWin64Shim's ACPI patching
 * and chainloading inside QEMU + OVMF x86_64.
 */
#include <stdint.h>
#include <stddef.h>

typedef uint64_t EFI_STATUS;
typedef uint64_t UINTN;
typedef uint16_t CHAR16;
typedef void    *EFI_HANDLE;

typedef struct { uint32_t Data1; uint16_t Data2, Data3; uint8_t Data4[8]; } EFI_GUID;
typedef struct { uint64_t Signature; uint32_t Revision, HeaderSize, CRC32, Reserved; } EFI_TABLE_HEADER;
typedef struct _CON_OUT {
    void *Reset;
    EFI_STATUS (*OutputString)(struct _CON_OUT *This, const CHAR16 *String);
} EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL;

typedef struct {
    EFI_TABLE_HEADER Hdr;
    void *GetTime, *SetTime, *GetWakeupTime, *SetWakeupTime;
    void *SetVirtualAddressMap, *ConvertPointer;
    void *GetVariable, *GetNextVariableName, *SetVariable;
    void *GetNextHighMonotonicCount;
    void (*ResetSystem)(int ResetType, EFI_STATUS ResetStatus, UINTN DataSize, void *ResetData);
} EFI_RUNTIME_SERVICES;

typedef struct { EFI_GUID VendorGuid; void *VendorTable; } EFI_CONFIGURATION_TABLE;

typedef struct {
    EFI_TABLE_HEADER Hdr;
    CHAR16 *FirmwareVendor;
    uint32_t FirmwareRevision, _Pad0;
    EFI_HANDLE ConsoleInHandle; void *ConIn;
    EFI_HANDLE ConsoleOutHandle; EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *ConOut;
    EFI_HANDLE StandardErrorHandle; void *StdErr;
    EFI_RUNTIME_SERVICES *RuntimeServices;
    void *BootServices;
    UINTN NumberOfTableEntries;
    EFI_CONFIGURATION_TABLE *ConfigurationTable;
} EFI_SYSTEM_TABLE;

#pragma pack(push, 1)
typedef struct {
    char Signature[8]; uint8_t Checksum; char OemId[6]; uint8_t Revision;
    uint32_t RsdtAddress; uint32_t Length; uint64_t XsdtAddress;
    uint8_t ExtendedChecksum; uint8_t Reserved[3];
} ACPI_RSDP;
typedef struct {
    char Signature[4]; uint32_t Length; uint8_t Revision, Checksum;
    char OemId[6]; char OemTableId[8]; uint32_t OemRevision, CreatorId, CreatorRevision;
} ACPI_SDT_HEADER;
#pragma pack(pop)

static const EFI_GUID gAcpi20Guid = { 0x8868e871, 0xe4f1, 0x11d3, { 0xbc, 0x22, 0x00, 0x80, 0xc7, 0x3c, 0x88, 0x81 } };

static int mem_eq(const void *a, const void *b, size_t n) {
    const uint8_t *p = (const uint8_t *)a, *q = (const uint8_t *)b;
    while (n--) if (*p++ != *q++) return 0;
    return 1;
}
static uint8_t sum8(const void *b, size_t n) {
    const uint8_t *p = (const uint8_t *)b; uint8_t s = 0;
    while (n--) s = (uint8_t)(s + *p++);
    return s;
}
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1]<<8) | ((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24); }
static uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | ((uint64_t)rd32(p+4)<<32); }

EFI_STATUS efi_main(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *ST) {
    (void)ImageHandle;
    #define P(s) ST->ConOut->OutputString(ST->ConOut, s)
    P(L"\r\n[TEST] Entered child 64-bit payload! Auditing patched ACPI tables...\r\n");

    const ACPI_RSDP *rsdp = NULL;
    UINTN i;
    for (i = 0; i < ST->NumberOfTableEntries; i++) {
        if (mem_eq(&ST->ConfigurationTable[i].VendorGuid, &gAcpi20Guid, 16)) {
            rsdp = (const ACPI_RSDP *)ST->ConfigurationTable[i].VendorTable;
            break;
        }
    }
    if (!rsdp || sum8(rsdp, 20) != 0 || (rsdp->Revision >= 2 && sum8(rsdp, rsdp->Length) != 0)) {
        P(L"[TEST] FAIL: RSDP missing or bad checksum!\r\n");
        goto done;
    }

    const ACPI_SDT_HEADER *xsdt = (const ACPI_SDT_HEADER *)(uintptr_t)rsdp->XsdtAddress;
    if (!xsdt || !mem_eq(xsdt->Signature, "XSDT", 4) || sum8(xsdt, xsdt->Length) != 0) {
        P(L"[TEST] FAIL: XSDT invalid or bad checksum!\r\n");
        goto done;
    }

    const uint8_t *facp = NULL, *bcfg = NULL;
    size_t cnt = (xsdt->Length - sizeof(ACPI_SDT_HEADER)) / 8;
    const uint8_t *ents = (const uint8_t *)xsdt + sizeof(ACPI_SDT_HEADER);
    size_t k;
    for (k = 0; k < cnt; k++) {
        const ACPI_SDT_HEADER *th = (const ACPI_SDT_HEADER *)(uintptr_t)rd64(ents + k * 8);
        if (!th) continue;
        if (mem_eq(th->Signature, "FACP", 4)) facp = (const uint8_t *)th;
        if (mem_eq(th->Signature, "BCFG", 4)) bcfg = (const uint8_t *)th;
    }

    if (!facp || rd32(facp + 4) != 268 || sum8(facp, 268) != 0) {
        P(L"[TEST] FAIL: FACP len/checksum mismatch!\r\n");
        goto done;
    }
    uint32_t flags = rd32(facp + 112);
    if (!(flags & (1U << 20))) {
        P(L"[TEST] FAIL: HW_REDUCED_ACPI bit 20 is NOT set!\r\n");
        goto done;
    }

    uint64_t dsdt_addr = rd64(facp + 140);
    const uint8_t *dsdt = (const uint8_t *)(uintptr_t)dsdt_addr;
    if (!dsdt || rd32(dsdt + 4) != 64295 || sum8(dsdt, 64295) != 0) {
        P(L"[TEST] FAIL: Patched Windows DSDT len (64295) or checksum mismatch!\r\n");
        goto done;
    }

    if (!bcfg || rd32(bcfg + 4) != 189 || sum8(bcfg, 189) != 0) {
        P(L"[TEST] FAIL: BCFG len (189) or checksum mismatch!\r\n");
        goto done;
    }

    P(L"[TEST] ALL_QEMU_VERIFICATION_CHECKS_PASSED (RSDP+XSDT+FACP[HW_REDUCED=1]+DSDT[64295B]+BCFG[189B] valid!)\r\n");

done:
    ST->RuntimeServices->ResetSystem(2 /* EfiResetShutdown */, 0, 0, NULL);
    return 0;
}
