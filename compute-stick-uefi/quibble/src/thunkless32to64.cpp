#ifdef QUIBBLE_32_TO_64

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "quibble.h"
#include "misc.h"
#include "print.h"
#include "thunkless32to64.h"
#include "rt64_blob.h"

#define RT64_VAR_STORE_MAX_BYTES (128U * 1024U)
#define RT64_MAX_VIRT_CALLBACKS  8

typedef struct {
    uint8_t  Valid;
    uint8_t  Pad[3];
    uint32_t Attributes;
    uint32_t NameBytes;
    uint32_t DataBytes;
    EFI_GUID VendorGuid;
} RT64_VAR_RECORD_HDR;

typedef struct {
    uint64_t Signature;           /* 'RT64DATA' */
    uint64_t SelfPhysAddr;
    uint64_t RtCodePhysBase;
    uint64_t RtCodeSize;
    uint64_t SystemTable64Addr;
    uint64_t RuntimeServices64Addr;
    uint32_t VirtualModeActive;
    uint32_t HighMonotonicCount;
    uint16_t AcpiPm1aCntPort;
    uint16_t AcpiPm1bCntPort;
    uint16_t AcpiSlpTypS5a;
    uint16_t AcpiSlpTypS5b;
    uint32_t VarStoreUsed;
    uint32_t VarStoreCapacity;
    uint32_t VirtCbCount;
    uint32_t Reserved0;
    uint64_t VirtCbFn[RT64_MAX_VIRT_CALLBACKS];
    uint64_t VirtCbCtx[RT64_MAX_VIRT_CALLBACKS];
    uint64_t VirtCbEvent[RT64_MAX_VIRT_CALLBACKS];
    uint8_t  RuntimeServicesTable[144];
    uint8_t  VarStore[RT64_VAR_STORE_MAX_BYTES];
} RT64_SHARED_DATA;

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
    uint16_t Magic;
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

extern EFI_SYSTEM_TABLE* systable;

static RT64_SHARED_DATA* g_rt64_data = nullptr;
static uint64_t g_rt64_entry_pa = 0;
static uint32_t g_nx_supported = 0;
static uintptr_t g_own_img_base = 0;
static unsigned int g_own_img_pages = 0;
alignas(64) static quib_32to64_handoff g_handoff;

static bool check_cpu_long_mode(uint32_t* out_nx) {
    uint32_t eax = 0, ebx = 0, ecx = 0, edx = 0;
    __asm__ __volatile__("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(0x80000000U));
    if (eax < 0x80000001U)
        return false;
    __asm__ __volatile__("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(0x80000001U));
    if (!(edx & (1U << 29)))
        return false;
    *out_nx = (edx & (1U << 20)) ? 1U : 0U;
    return true;
}

static uint32_t align4_u32(uint32_t x) {
    return (x + 3U) & ~3U;
}

static size_t char16_bytes(const CHAR16* s) {
    size_t i = 0;
    while (s[i] != 0)
        i++;
    return (i + 1) * sizeof(CHAR16);
}

static void snapshot_nvram_variables(EFI_BOOT_SERVICES* bs, RT64_SHARED_DATA* rt_data) {
    if (!systable || !systable->RuntimeServices ||
        !systable->RuntimeServices->GetNextVariableName ||
        !systable->RuntimeServices->GetVariable)
        return;

    UINTN name_cap = 1024;
    CHAR16* var_name = nullptr;
    uint8_t* val_buf = nullptr;
    UINTN val_cap = 32768;

    if (EFI_ERROR(bs->AllocatePool(EfiLoaderData, name_cap, (void**)&var_name)))
        return;
    if (EFI_ERROR(bs->AllocatePool(EfiLoaderData, val_cap, (void**)&val_buf))) {
        bs->FreePool(var_name);
        return;
    }

    memset(var_name, 0, name_cap);
    EFI_GUID guid;
    memset(&guid, 0, sizeof(guid));

    for (unsigned int iter = 0; iter < 512; iter++) {
        UINTN cur_name_sz = name_cap;
        EFI_STATUS st = systable->RuntimeServices->GetNextVariableName(&cur_name_sz, var_name, &guid);
        if (st == EFI_BUFFER_TOO_SMALL) {
            CHAR16* bigger = nullptr;
            if (EFI_ERROR(bs->AllocatePool(EfiLoaderData, cur_name_sz + 64, (void**)&bigger)))
                break;
            memset(bigger, 0, cur_name_sz + 64);
            memcpy(bigger, var_name, name_cap);
            bs->FreePool(var_name);
            var_name = bigger;
            name_cap = cur_name_sz + 64;
            cur_name_sz = name_cap;
            st = systable->RuntimeServices->GetNextVariableName(&cur_name_sz, var_name, &guid);
        }
        if (EFI_ERROR(st))
            break;

        UINT32 attrs = 0;
        UINTN data_sz = val_cap;
        EFI_STATUS gst = systable->RuntimeServices->GetVariable(var_name, &guid, &attrs, &data_sz, val_buf);
        if (EFI_ERROR(gst) || data_sz > 32768)
            continue;

        uint32_t nb = (uint32_t)char16_bytes(var_name);
        uint32_t db = (uint32_t)data_sz;
        uint32_t rec_total = (uint32_t)sizeof(RT64_VAR_RECORD_HDR) + align4_u32(nb + db);
        if (rt_data->VarStoreUsed + rec_total > rt_data->VarStoreCapacity)
            break;

        uint8_t* dst = rt_data->VarStore + rt_data->VarStoreUsed;
        memset(dst, 0, rec_total);
        RT64_VAR_RECORD_HDR* hdr = (RT64_VAR_RECORD_HDR*)dst;
        hdr->Valid = 1;
        hdr->Attributes = attrs;
        hdr->NameBytes = nb;
        hdr->DataBytes = db;
        hdr->VendorGuid = guid;
        memcpy(dst + sizeof(RT64_VAR_RECORD_HDR), var_name, nb);
        if (db > 0)
            memcpy(dst + sizeof(RT64_VAR_RECORD_HDR) + nb, val_buf, db);
        rt_data->VarStoreUsed += rec_total;
    }

    bs->FreePool(val_buf);
    bs->FreePool(var_name);
}

static EFI_STATUS load_rt64_pe_blob(EFI_BOOT_SERVICES* bs, uint64_t* out_base, uint64_t* out_size, uint64_t* out_entry) {
    const uint8_t* blob = gRt64PeBlob;
    uint32_t blob_size = gRt64PeBlob_size;

    if (blob_size < 0x100 || blob[0] != 'M' || blob[1] != 'Z')
        return EFI_LOAD_ERROR;

    uint32_t pe_off = *(const uint32_t*)(blob + 0x3C);
    if (pe_off + 4 + sizeof(PE_COFF_HDR) + sizeof(PE_OPT_HDR64) > blob_size)
        return EFI_LOAD_ERROR;

    const PE_COFF_HDR* coff = (const PE_COFF_HDR*)(blob + pe_off + 4);
    const PE_OPT_HDR64* opt = (const PE_OPT_HDR64*)(blob + pe_off + 4 + sizeof(PE_COFF_HDR));
    if (coff->Machine != 0x8664 || opt->Magic != 0x020B)
        return EFI_UNSUPPORTED;

    uint32_t img_size = opt->SizeOfImage;
    UINTN pages = (img_size + EFI_PAGE_SIZE - 1) / EFI_PAGE_SIZE;
    EFI_PHYSICAL_ADDRESS addr = 0x7FFFFFFFULL;
    EFI_STATUS st = bs->AllocatePages(AllocateMaxAddress, EfiRuntimeServicesCode, pages, &addr);
    if (EFI_ERROR(st))
        return st;

    uint8_t* img = (uint8_t*)(uintptr_t)addr;
    memset(img, 0, pages * EFI_PAGE_SIZE);

    uint32_t hdr_copy = (opt->SizeOfHeaders <= blob_size) ? opt->SizeOfHeaders : blob_size;
    memcpy(img, blob, hdr_copy);

    const PE_SECTION_HDR* secs = (const PE_SECTION_HDR*)((const uint8_t*)opt + coff->SizeOfOptionalHeader);
    for (uint16_t i = 0; i < coff->NumberOfSections; i++) {
        uint32_t raw_sz = secs[i].SizeOfRawData;
        uint32_t raw_off = secs[i].PointerToRawData;
        uint32_t va = secs[i].VirtualAddress;
        if (raw_sz == 0)
            continue;
        if (raw_off + raw_sz > blob_size)
            raw_sz = (raw_off < blob_size) ? (blob_size - raw_off) : 0;
        if (va + raw_sz <= img_size && raw_sz > 0)
            memcpy(img + va, blob + raw_off, raw_sz);
    }

    int64_t delta = (int64_t)(uint64_t)(uintptr_t)img - (int64_t)opt->ImageBase;
    if (delta != 0 && opt->NumberOfRvaAndSizes > 5 && opt->DataDirectory[5].Size > 0) {
        uint32_t rel_rva = opt->DataDirectory[5].VirtualAddress;
        uint32_t rel_size = opt->DataDirectory[5].Size;
        uint32_t pos = 0;
        while (pos + 8 <= rel_size && rel_rva + pos + 8 <= img_size) {
            uint32_t page_rva = *(uint32_t*)(img + rel_rva + pos);
            uint32_t block_sz = *(uint32_t*)(img + rel_rva + pos + 4);
            if (block_sz < 8 || pos + block_sz > rel_size)
                break;
            uint32_t count = (block_sz - 8) / 2;
            const uint16_t* entries = (const uint16_t*)(img + rel_rva + pos + 8);
            for (uint32_t j = 0; j < count; j++) {
                uint16_t type = entries[j] >> 12;
                uint16_t off = entries[j] & 0x0FFFU;
                uint32_t target = page_rva + off;
                if (type == 10 && target + 8 <= img_size) {
                    uint64_t* slot = (uint64_t*)(img + target);
                    *slot = (uint64_t)((int64_t)(*slot) + delta);
                } else if (type == 3 && target + 4 <= img_size) {
                    uint32_t* slot32 = (uint32_t*)(img + target);
                    *slot32 = (uint32_t)((int32_t)(*slot32) + (int32_t)delta);
                }
            }
            pos += block_sz;
        }
    }

    *out_base = (uint64_t)(uintptr_t)img;
    *out_size = (uint64_t)(pages * EFI_PAGE_SIZE);
    *out_entry = (uint64_t)(uintptr_t)img + (uint64_t)opt->AddressOfEntryPoint;
    return EFI_SUCCESS;
}

EFI_STATUS quib32_init_rt64(EFI_BOOT_SERVICES* bs, EFI_HANDLE image_handle) {
    if (g_rt64_data)
        return EFI_SUCCESS;

    if (!check_cpu_long_mode(&g_nx_supported)) {
        print_string("FATAL: CPU does not support 64-bit Long Mode (x86_64)!\n");
        return EFI_UNSUPPORTED;
    }

    // Record our own 32-bit loaded image span so enable_paging() guarantees 1:1 identity mapping
    EFI_GUID li_guid = EFI_LOADED_IMAGE_PROTOCOL_GUID;
    EFI_LOADED_IMAGE_PROTOCOL* li = nullptr;
    if (!EFI_ERROR(bs->HandleProtocol(image_handle, &li_guid, (void**)&li)) && li && li->ImageBase) {
        uintptr_t start = (uintptr_t)li->ImageBase & ~(uintptr_t)(EFI_PAGE_SIZE - 1);
        uintptr_t end = ((uintptr_t)li->ImageBase + (uintptr_t)li->ImageSize + EFI_PAGE_SIZE - 1) & ~(uintptr_t)(EFI_PAGE_SIZE - 1);
        g_own_img_base = start;
        g_own_img_pages = (unsigned int)((end - start) / EFI_PAGE_SIZE);
    }

    UINTN data_pages = (sizeof(RT64_SHARED_DATA) + EFI_PAGE_SIZE - 1) / EFI_PAGE_SIZE;
    EFI_PHYSICAL_ADDRESS data_addr = 0x7FFFFFFFULL;
    EFI_STATUS st = bs->AllocatePages(AllocateMaxAddress, EfiRuntimeServicesData, data_pages, &data_addr);
    if (EFI_ERROR(st))
        return st;

    g_rt64_data = (RT64_SHARED_DATA*)(uintptr_t)data_addr;
    memset(g_rt64_data, 0, data_pages * EFI_PAGE_SIZE);
    g_rt64_data->Signature = 0x4154414434365452ULL; /* 'RT64DATA' */
    g_rt64_data->SelfPhysAddr = (uint64_t)data_addr;
    g_rt64_data->VarStoreCapacity = RT64_VAR_STORE_MAX_BYTES;

    snapshot_nvram_variables(bs, g_rt64_data);

    uint64_t code_base = 0, code_size = 0;
    st = load_rt64_pe_blob(bs, &code_base, &code_size, &g_rt64_entry_pa);
    if (EFI_ERROR(st))
        return st;

    g_rt64_data->RtCodePhysBase = code_base;
    g_rt64_data->RtCodeSize = code_size;

    print_string("Quibble 32->64: staged 64-bit EFI Runtime Services (rt64) + NVRAM snapshot.\n");
    return EFI_SUCCESS;
}

void* quib32_get_rt64_gettime_pa() {
    // EFI_RUNTIME_SERVICES_64 starts with 24-byte EFI_TABLE_HEADER, followed by GetTime at +24
    return (void*)(g_rt64_data->RuntimeServicesTable + 24);
}

void quib32_get_own_image_range(uintptr_t* out_base, unsigned int* out_pages) {
    *out_base = g_own_img_base;
    *out_pages = g_own_img_pages;
}

quib_32to64_handoff* quib32_get_handoff_struct() {
    return &g_handoff;
}

[[noreturn]] void quib32_jump_to_win64(
    uint32_t pml4_pa,
    uint64_t win_gdt_va,
    uint16_t win_gdt_limit,
    uint64_t win_idt_va,
    uint16_t win_idt_limit,
    EFI_MEMORY_DESCRIPTOR* efi_rt_map_pa,
    uint64_t efi_rt_map_size,
    uint64_t efi_rt_desc_size,
    uint64_t kernel_rsp0,
    uint64_t loader_block_va,
    uint64_t ki_system_startup_va
) {
    memset(&g_handoff, 0, sizeof(g_handoff));
    g_handoff.pml4_pa          = pml4_pa;
    g_handoff.efer_or_mask     = g_nx_supported ? 0x00000901U : 0x00000101U; /* SCE | LME | [NXE] */
    g_handoff.temp_gdt[0]      = 0x0000000000000000ULL; /* 0x00: NULL */
    g_handoff.temp_gdt[1]      = 0x00CF9A000000FFFFULL; /* 0x08: 32-bit flat RX */
    g_handoff.temp_gdt[2]      = 0x00AF9A000000FFFFULL; /* 0x10: 64-bit Long Mode RX (matches KGDT_R0_CODE) */
    g_handoff.temp_gdt[3]      = 0x00CF92000000FFFFULL; /* 0x18: flat RW data (matches KGDT_R0_DATA) */
    g_handoff.temp_gdtr_limit  = sizeof(g_handoff.temp_gdt) - 1;
    g_handoff.temp_gdtr_base   = (uint32_t)(uintptr_t)&g_handoff.temp_gdt[0];
    g_handoff.win_gdtr_limit   = win_gdt_limit;
    g_handoff.win_gdtr_base    = win_gdt_va;
    g_handoff.win_idtr_limit   = win_idt_limit;
    g_handoff.win_idtr_base    = win_idt_va;
    g_handoff.rt64_entry_pa    = g_rt64_entry_pa;
    g_handoff.rt64_data_pa     = (uint64_t)(uintptr_t)g_rt64_data;
    g_handoff.rt64_table_pa    = (uint64_t)(uintptr_t)&g_rt64_data->RuntimeServicesTable[0];
    g_handoff.efi_rt_map_pa    = (uint64_t)(uintptr_t)efi_rt_map_pa;
    g_handoff.efi_rt_map_size  = efi_rt_map_size;
    g_handoff.efi_rt_desc_size = efi_rt_desc_size;
    g_handoff.kernel_rsp0      = kernel_rsp0;
    g_handoff.loader_block_va  = loader_block_va;
    g_handoff.ki_system_startup = ki_system_startup_va;

    quibble_enter_win64(&g_handoff);
}

#endif
