/*
 * entry32.c
 *
 * 32-bit IA32 UEFI Application entry point (\EFI\BOOT\BOOTIA32.EFI).
 * Unpacks & relocates rt64.efi (into EfiRuntimeServicesCode) and core64.efi
 * (into EfiBootServicesCode), builds 0..64 GiB 1:1 identity page tables and
 * a dual 32/64-bit GDT, captures 32-bit firmware CPU state, and switches the
 * processor into 64-bit Long Mode.
 */

#include "../include/efi_defs.h"
#include "../build/rt64_blob.h"
#include "../build/core64_blob.h"

extern void __cdecl enter_long_mode32(THUNK_CONTEXT *ctx);

/* 32-bit UEFI function pointer typedefs (__cdecl) */
typedef uint32_t (__cdecl *FN32_OUTPUT_STRING)(uint32_t This, const CHAR16 *Str);
typedef uint32_t (__cdecl *FN32_ALLOCATE_PAGES)(int Type, int MemType, uint32_t Pages, EFI_PHYSICAL_ADDRESS *Memory);
typedef uint32_t (__cdecl *FN32_SET_WATCHDOG)(uint32_t Timeout, uint64_t Code, uint32_t DataSize, const CHAR16 *Data);

static int gHasE9 = 0;

static inline void outb32(uint16_t port, uint8_t val) {
    __asm__ volatile ("outb %0, %1" :: "a"(val), "Nd"(port));
}
static inline uint8_t inb32(uint16_t port) {
    uint8_t val;
    __asm__ volatile ("inb %1, %0" : "=a"(val) : "Nd"(port));
    return val;
}

static void dbg32_puts(const char *s) {
    if (!gHasE9) return;
    while (*s) outb32(0xE9, (uint8_t)*s++);
}

static void dbg32_hex(uint32_t v) {
    if (!gHasE9) return;
    const char *hx = "0123456789ABCDEF";
    dbg32_puts("0x");
    for (int i = 28; i >= 0; i -= 4) {
        outb32(0xE9, (uint8_t)hx[(v >> i) & 0xF]);
    }
}

static void con32_print(EFI_SYSTEM_TABLE_32 *st, const CHAR16 *msg) {
    if (!st || !st->ConOut) return;
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_32 *co = (EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_32 *)(uintptr_t)st->ConOut;
    if (!co->OutputString) return;
    FN32_OUTPUT_STRING fn = (FN32_OUTPUT_STRING)(uintptr_t)co->OutputString;
    fn(st->ConOut, msg);
}

static void mem_zero32(void *p, uint32_t n) {
    uint8_t *d = (uint8_t *)p;
    for (uint32_t i = 0; i < n; i++) d[i] = 0;
}

static void mem_copy32(void *dst, const void *src, uint32_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (uint32_t i = 0; i < n; i++) d[i] = s[i];
}

static uint32_t alloc_pages_low32(EFI_BOOT_SERVICES_32 *bs, int mem_type, uint32_t pages, uint32_t *out_addr) {
    FN32_ALLOCATE_PAGES alloc_fn = (FN32_ALLOCATE_PAGES)(uintptr_t)bs->AllocatePages;
    /* Prefer < 2 GiB so zero-extension and signedness are unambiguous */
    EFI_PHYSICAL_ADDRESS phys = 0x7FFFFFFFULL;
    uint32_t st = alloc_fn(AllocateMaxAddress, mem_type, pages, &phys);
    if (st != 0) {
        phys = 0xFFFFFFFFULL;
        st = alloc_fn(AllocateMaxAddress, mem_type, pages, &phys);
    }
    if (st != 0) return st;
    *out_addr = (uint32_t)phys;
    mem_zero32((void *)(uintptr_t)(*out_addr), pages * 4096U);
    return 0;
}

/* =========================================================================
 * Minimal PE32+ (x86_64, Machine=0x8664) Loader & Relocator in 32-bit C
 * ========================================================================= */
#pragma pack(push, 1)
typedef struct {
    uint16_t Machine;
    uint16_t NumberOfSections;
    uint32_t TimeDateStamp;
    uint32_t PointerToSymbolTable;
    uint32_t NumberOfSymbols;
    uint16_t SizeOfOptionalHeader;
    uint16_t Characteristics;
} PE_COFF_HDR;

typedef struct {
    uint32_t VirtualAddress;
    uint32_t Size;
} PE_DATA_DIR;

typedef struct {
    uint16_t Magic; /* 0x20B = PE32+ */
    uint8_t  MajorLinkerVersion;
    uint8_t  MinorLinkerVersion;
    uint32_t SizeOfCode;
    uint32_t SizeOfInitializedData;
    uint32_t SizeOfUninitializedData;
    uint32_t AddressOfEntryPoint;
    uint32_t BaseOfCode;
    uint64_t ImageBase;
    uint32_t SectionAlignment;
    uint32_t FileAlignment;
    uint16_t MajorOperatingSystemVersion;
    uint16_t MinorOperatingSystemVersion;
    uint16_t MajorImageVersion;
    uint16_t MinorImageVersion;
    uint16_t MajorSubsystemVersion;
    uint16_t MinorSubsystemVersion;
    uint32_t Win32VersionValue;
    uint32_t SizeOfImage;
    uint32_t SizeOfHeaders;
    uint32_t CheckSum;
    uint16_t Subsystem;
    uint16_t DllCharacteristics;
    uint64_t SizeOfStackReserve;
    uint64_t SizeOfStackCommit;
    uint64_t SizeOfHeapReserve;
    uint64_t SizeOfHeapCommit;
    uint32_t LoaderFlags;
    uint32_t NumberOfRvaAndSizes;
    PE_DATA_DIR DataDirectory[16];
} PE_OPT_HDR64;

typedef struct {
    uint8_t  Name[8];
    uint32_t VirtualSize;
    uint32_t VirtualAddress;
    uint32_t SizeOfRawData;
    uint32_t PointerToRawData;
    uint32_t PointerToRelocations;
    uint32_t PointerToLinenumbers;
    uint16_t NumberOfRelocations;
    uint16_t NumberOfLinenumbers;
    uint32_t Characteristics;
} PE_SECTION_HDR;
#pragma pack(pop)

static uint32_t load_pe64_blob(
    EFI_BOOT_SERVICES_32 *bs,
    const uint8_t        *blob,
    uint32_t              blob_size,
    int                   mem_type,
    uint64_t             *out_base,
    uint64_t             *out_size,
    uint64_t             *out_entry
) {
    if (blob_size < 0x100 || blob[0] != 'M' || blob[1] != 'Z') {
        return EFI_ERR32(EFI_LOAD_ERROR_CODE);
    }
    uint32_t pe_off = *(const uint32_t *)(blob + 0x3C);
    if (pe_off + 4 + sizeof(PE_COFF_HDR) + sizeof(PE_OPT_HDR64) > blob_size) {
        return EFI_ERR32(EFI_LOAD_ERROR_CODE);
    }
    if (blob[pe_off] != 'P' || blob[pe_off + 1] != 'E' || blob[pe_off + 2] != 0 || blob[pe_off + 3] != 0) {
        return EFI_ERR32(EFI_LOAD_ERROR_CODE);
    }
    const PE_COFF_HDR  *coff = (const PE_COFF_HDR *)(blob + pe_off + 4);
    const PE_OPT_HDR64 *opt  = (const PE_OPT_HDR64 *)(blob + pe_off + 4 + sizeof(PE_COFF_HDR));
    if (coff->Machine != 0x8664 || opt->Magic != 0x020B) {
        return EFI_ERR32(EFI_UNSUPPORTED_CODE);
    }

    uint32_t img_size = opt->SizeOfImage;
    uint32_t pages    = (img_size + 4095U) / 4096U;
    uint32_t base32   = 0;
    uint32_t st = alloc_pages_low32(bs, mem_type, pages, &base32);
    if (st != 0) return st;

    uint8_t *img = (uint8_t *)(uintptr_t)base32;
    uint32_t hdr_copy = (opt->SizeOfHeaders <= blob_size) ? opt->SizeOfHeaders : blob_size;
    mem_copy32(img, blob, hdr_copy);

    const PE_SECTION_HDR *secs = (const PE_SECTION_HDR *)((const uint8_t *)opt + coff->SizeOfOptionalHeader);
    for (uint16_t i = 0; i < coff->NumberOfSections; i++) {
        uint32_t raw_sz = secs[i].SizeOfRawData;
        uint32_t raw_off = secs[i].PointerToRawData;
        uint32_t va = secs[i].VirtualAddress;
        if (raw_sz == 0) continue;
        if (raw_off + raw_sz > blob_size) raw_sz = (raw_off < blob_size) ? (blob_size - raw_off) : 0;
        if (va + raw_sz <= img_size && raw_sz > 0) {
            mem_copy32(img + va, blob + raw_off, raw_sz);
        }
    }

    /* Apply base relocations (DataDirectory[5]) */
    int64_t delta = (int64_t)(uint64_t)base32 - (int64_t)opt->ImageBase;
    if (delta != 0 && opt->NumberOfRvaAndSizes > 5 && opt->DataDirectory[5].Size > 0) {
        uint32_t rel_rva  = opt->DataDirectory[5].VirtualAddress;
        uint32_t rel_size = opt->DataDirectory[5].Size;
        uint32_t pos = 0;
        while (pos + 8 <= rel_size && rel_rva + pos + 8 <= img_size) {
            uint32_t page_rva  = *(uint32_t *)(img + rel_rva + pos);
            uint32_t block_sz  = *(uint32_t *)(img + rel_rva + pos + 4);
            if (block_sz < 8 || pos + block_sz > rel_size) break;
            uint32_t count = (block_sz - 8) / 2;
            const uint16_t *entries = (const uint16_t *)(img + rel_rva + pos + 8);
            for (uint32_t j = 0; j < count; j++) {
                uint16_t type = entries[j] >> 12;
                uint16_t off  = entries[j] & 0x0FFFU;
                uint32_t target = page_rva + off;
                if (type == 10 && target + 8 <= img_size) { /* IMAGE_REL_BASED_DIR64 */
                    uint64_t *slot = (uint64_t *)(img + target);
                    *slot = (uint64_t)((int64_t)(*slot) + delta);
                } else if (type == 3 && target + 4 <= img_size) { /* HIGHLOW */
                    uint32_t *slot32 = (uint32_t *)(img + target);
                    *slot32 = (uint32_t)((int32_t)(*slot32) + (int32_t)delta);
                }
            }
            pos += block_sz;
        }
    }

    *out_base  = (uint64_t)base32;
    *out_size  = (uint64_t)(pages * 4096U);
    *out_entry = (uint64_t)base32 + (uint64_t)opt->AddressOfEntryPoint;
    return 0;
}

static int check_cpu_x64_support(uint32_t *out_nx) {
    uint32_t eax = 0, ebx = 0, ecx = 0, edx = 0;
    __asm__ volatile ("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(0x80000000U));
    if (eax < 0x80000001U) return 0;
    __asm__ volatile ("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(0x80000001U));
    if (!(edx & (1U << 29))) return 0; /* LM bit 29 */
    *out_nx = (edx & (1U << 20)) ? 1U : 0U; /* NX bit 20 */
    return 1;
}

uint32_t __cdecl efi_main32(uint32_t ImageHandle, EFI_SYSTEM_TABLE_32 *SystemTable) {
    gHasE9 = (inb32(0xE9) == 0xE9) ? 1 : 0;
    dbg32_puts("\r\n[EfiThunk32to64] Entered 32-bit IA32 UEFI (BOOTIA32.EFI)\r\n");
    con32_print(SystemTable, L"\r\n=== EfiThunk32to64 v1.0 (32-Bit IA32 UEFI -> 64-Bit X64 UEFI Thunk) ===\r\n");

    uint32_t nx_supported = 0;
    if (!check_cpu_x64_support(&nx_supported)) {
        con32_print(SystemTable, L"[!] FATAL: CPU does not support 64-bit Long Mode!\r\n");
        dbg32_puts("[EfiThunk32to64] FATAL: No x86_64 Long Mode\r\n");
        return EFI_ERR32(EFI_UNSUPPORTED_CODE);
    }

    EFI_BOOT_SERVICES_32 *bs = (EFI_BOOT_SERVICES_32 *)(uintptr_t)SystemTable->BootServices;
    if (bs->SetWatchdogTimer) {
        ((FN32_SET_WATCHDOG)(uintptr_t)bs->SetWatchdogTimer)(0, 0, 0, NULL);
    }

    /* 1. Allocate THUNK_CONTEXT + Mixed GDT page */
    uint32_t ctx_page = 0;
    uint32_t st = alloc_pages_low32(bs, EfiBootServicesData, 1, &ctx_page);
    if (st != 0) return st;

    THUNK_CONTEXT *ctx = (THUNK_CONTEXT *)(uintptr_t)ctx_page;
    uint64_t *gdt = (uint64_t *)(uintptr_t)(ctx_page + 2048U);
    gdt[0] = 0x0000000000000000ULL; /* 0x00: NULL */
    gdt[1] = 0x00CF9A000000FFFFULL; /* 0x08: 32-bit flat RX code */
    gdt[2] = 0x00CF92000000FFFFULL; /* 0x10: 32-bit flat RW data */
    gdt[3] = 0x00AF9A000000FFFFULL; /* 0x18: 64-bit Long Mode RX code */
    gdt[4] = 0x00CF92000000FFFFULL; /* 0x20: 64-bit RW data */

    ctx->Signature          = 0x343632334B4E4854ULL; /* 'THNK3264' */
    ctx->ImageHandle32      = ImageHandle;
    ctx->SystemTable32      = (uint32_t)(uintptr_t)SystemTable;
    ctx->GdtPhys            = ctx_page + 2048U;
    ctx->GdtLimit           = 5U * 8U - 1U;
    ctx->Cs32Selector       = 0x08;
    ctx->Ds32Selector       = 0x10;
    ctx->Cs64Selector       = 0x18;
    ctx->Ds64Selector       = 0x20;
    ctx->ThunkGdtr32.Limit  = ctx->GdtLimit;
    ctx->ThunkGdtr32.Base   = ctx->GdtPhys;
    ctx->ThunkGdtr64.Limit  = ctx->GdtLimit;
    ctx->ThunkGdtr64.Base   = (uint64_t)ctx->GdtPhys;
    ctx->DebugPortE9Present = (uint32_t)gHasE9;
    ctx->NxSupported        = nx_supported;

    /* 2. Build 0..64 GiB 1:1 identity page tables (1 PML4 + 1 PDPT + 64 PDs = 66 pages)
     *    Allocated as EfiLoaderData so they persist across ExitBootServices transition. */
    uint32_t pt_base = 0;
    st = alloc_pages_low32(bs, EfiLoaderData, 66, &pt_base);
    if (st != 0) return st;

    uint64_t *pml4 = (uint64_t *)(uintptr_t)pt_base;
    uint64_t *pdpt = (uint64_t *)(uintptr_t)(pt_base + 4096U);
    pml4[0] = (uint64_t)(pt_base + 4096U) | 0x03ULL;
    for (uint32_t g = 0; g < 64U; g++) {
        uint32_t pd_addr = pt_base + (2U + g) * 4096U;
        pdpt[g] = (uint64_t)pd_addr | 0x03ULL;
        uint64_t *pd = (uint64_t *)(uintptr_t)pd_addr;
        for (uint32_t e = 0; e < 512U; e++) {
            uint64_t phys = ((uint64_t)g << 30) | ((uint64_t)e << 21);
            pd[e] = phys | 0x83ULL; /* Present | RW | PS(2MiB) */
        }
    }
    ctx->Pml4Phys = pt_base;

    /* 3. Allocate 128 KB 64-bit execution stack */
    uint32_t stack64_base = 0;
    st = alloc_pages_low32(bs, EfiBootServicesData, 32, &stack64_base);
    if (st != 0) return st;
    ctx->Core64StackTop = (uint64_t)stack64_base + 32ULL * 4096ULL;

    /* 4. Allocate RT64_SHARED_DATA in EfiRuntimeServicesData */
    uint32_t rt_data_pages = ((uint32_t)sizeof(RT64_SHARED_DATA) + 4095U) / 4096U;
    uint32_t rt_data_base = 0;
    st = alloc_pages_low32(bs, EfiRuntimeServicesData, rt_data_pages, &rt_data_base);
    if (st != 0) return st;
    RT64_SHARED_DATA *rt_data = (RT64_SHARED_DATA *)(uintptr_t)rt_data_base;
    rt_data->Signature        = 0x4154414434365452ULL; /* 'RT64DATA' */
    rt_data->SelfPhysAddr     = (uint64_t)rt_data_base;
    rt_data->VarStoreCapacity = RT64_VAR_STORE_MAX_BYTES;
    ctx->Rt64DataAddr         = (uint64_t)rt_data_base;

    /* 5. Load & relocate rt64.efi into EfiRuntimeServicesCode */
    st = load_pe64_blob(bs, gRt64PeBlob, gRt64PeBlob_size, EfiRuntimeServicesCode,
                        &ctx->Rt64CodeBase, &ctx->Rt64CodeSize, &ctx->Rt64EntryAddr);
    if (st != 0) {
        con32_print(SystemTable, L"[!] Failed to load rt64 Runtime module!\r\n");
        return st;
    }
    rt_data->RtCodePhysBase = ctx->Rt64CodeBase;
    rt_data->RtCodeSize     = ctx->Rt64CodeSize;

    /* 6. Load & relocate core64.efi into EfiBootServicesCode */
    st = load_pe64_blob(bs, gCore64PeBlob, gCore64PeBlob_size, EfiBootServicesCode,
                        &ctx->Core64Base, &ctx->Core64Size, &ctx->Core64Entry);
    if (st != 0) {
        con32_print(SystemTable, L"[!] Failed to load core64 Boot Services thunk!\r\n");
        return st;
    }

    dbg32_puts("[EfiThunk32to64] PML4="); dbg32_hex(ctx->Pml4Phys);
    dbg32_puts(" rt64="); dbg32_hex((uint32_t)ctx->Rt64CodeBase);
    dbg32_puts(" core64="); dbg32_hex((uint32_t)ctx->Core64Base);
    dbg32_puts(" -> Switching CPU to 64-bit Long Mode!\r\n");

    con32_print(SystemTable, L"[*] Switching CPU from 32-bit IA32 to 64-bit Long Mode...\r\n");
    enter_long_mode32(ctx);

    return EFI_ERR32(EFI_ABORTED_CODE);
}
