/*
 * rt64.c
 *
 * Pure 64-bit UEFI Runtime Services module (resides in EfiRuntimeServicesCode,
 * state & variable cache reside in EfiRuntimeServicesData).
 *
 * Never drops out of 64-bit Long Mode, making post-ExitBootServices Runtime
 * calls from ntoskrnl.exe / hal.dll completely safe under virtual addressing,
 * KPTI, and PatchGuard.
 */

#include "../include/efi64_types.h"

/* Relocated to virtual address at the end of SetVirtualAddressMap() */
static RT64_SHARED_DATA *gRtData = NULL;

/* Active VirtualMap valid only during SetVirtualAddressMap() callback window */
static EFI_MEMORY_DESCRIPTOR *gActiveVirtMap = NULL;
static UINTN                  gActiveVirtMapSize = 0;
static UINTN                  gActiveDescSize = 0;

/* Low-level x86_64 port I/O */
static inline void io_outb(uint16_t port, uint8_t val) {
    __asm__ volatile ("outb %0, %1" :: "a"(val), "Nd"(port));
}
static inline uint8_t io_inb(uint16_t port) {
    uint8_t val;
    __asm__ volatile ("inb %1, %0" : "=a"(val) : "Nd"(port));
    return val;
}
static inline void io_outw(uint16_t port, uint16_t val) {
    __asm__ volatile ("outw %0, %1" :: "a"(val), "Nd"(port));
}

static void rt_memcpy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0; i < n; i++) d[i] = s[i];
}

static void rt_memset(void *dst, uint8_t v, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    for (size_t i = 0; i < n; i++) d[i] = v;
}

static int rt_guid_eq(const EFI_GUID *a, const EFI_GUID *b) {
    const uint64_t *pa = (const uint64_t *)a;
    const uint64_t *pb = (const uint64_t *)b;
    return (pa[0] == pb[0]) && (pa[1] == pb[1]);
}

static size_t rt_str16_bytes(const CHAR16 *s) {
    size_t i = 0;
    while (s[i] != 0) i++;
    return (i + 1) * sizeof(CHAR16);
}

static int rt_str16_eq(const CHAR16 *a, const CHAR16 *b) {
    size_t i = 0;
    while (a[i] != 0 && b[i] != 0) {
        if (a[i] != b[i]) return 0;
        i++;
    }
    return a[i] == b[i];
}

/* =========================================================================
 * CMOS Real-Time Clock (GetTime / SetTime / GetWakeupTime / SetWakeupTime)
 * ========================================================================= */
static uint8_t cmos_read(uint8_t reg) {
    /* Preserve NMI disable bit 7 as 0 */
    io_outb(0x70, (uint8_t)(reg & 0x7FU));
    return io_inb(0x71);
}

static void cmos_write(uint8_t reg, uint8_t val) {
    io_outb(0x70, (uint8_t)(reg & 0x7FU));
    io_outb(0x71, val);
}

static uint8_t bcd_to_bin(uint8_t v) {
    return (uint8_t)((v & 0x0FU) + ((v >> 4) * 10U));
}

static uint8_t bin_to_bcd(uint8_t v) {
    return (uint8_t)(((v / 10U) << 4) | (v % 10U));
}

static EFI_STATUS rt64_get_time(EFI_TIME *Time, EFI_TIME_CAPABILITIES *Capabilities) {
    if (!Time) return EFI_INVALID_PARAMETER;

    /* Wait briefly if RTC Update-In-Progress (UIP) bit is set */
    for (int tries = 0; tries < 10000; tries++) {
        if ((cmos_read(0x0A) & 0x80U) == 0) break;
    }

    uint8_t sec   = cmos_read(0x00);
    uint8_t min   = cmos_read(0x02);
    uint8_t hr    = cmos_read(0x04);
    uint8_t day   = cmos_read(0x07);
    uint8_t mon   = cmos_read(0x08);
    uint8_t yr    = cmos_read(0x09);
    uint8_t cent  = cmos_read(0x32);
    uint8_t regB  = cmos_read(0x0B);

    int is_pm = 0;
    if (!(regB & 0x02U) && (hr & 0x80U)) {
        is_pm = 1;
        hr &= 0x7FU;
    }
    if (!(regB & 0x04U)) {
        sec  = bcd_to_bin(sec);
        min  = bcd_to_bin(min);
        hr   = bcd_to_bin(hr);
        day  = bcd_to_bin(day);
        mon  = bcd_to_bin(mon);
        yr   = bcd_to_bin(yr);
        cent = bcd_to_bin(cent);
    }
    if (!(regB & 0x02U)) {
        if (hr == 12) hr = is_pm ? 12 : 0;
        else if (is_pm) hr = (uint8_t)(hr + 12);
    }
    if (cent < 19 || cent > 21) cent = 20;

    rt_memset(Time, 0, sizeof(*Time));
    Time->Year       = (uint16_t)(cent * 100U + yr);
    Time->Month      = (mon >= 1 && mon <= 12) ? mon : 1;
    Time->Day        = (day >= 1 && day <= 31) ? day : 1;
    Time->Hour       = (hr <= 23) ? hr : 0;
    Time->Minute     = (min <= 59) ? min : 0;
    Time->Second     = (sec <= 59) ? sec : 0;
    Time->TimeZone   = 0x07FF; /* EFI_UNSPECIFIED_TIMEZONE */

    if (Capabilities) {
        Capabilities->Resolution = 1;
        Capabilities->Accuracy   = 50000000;
        Capabilities->SetsToZero = FALSE;
    }
    return EFI_SUCCESS;
}

static EFI_STATUS rt64_set_time(EFI_TIME *Time) {
    if (!Time || Time->Year < 1998 || Time->Year > 2099 ||
        Time->Month < 1 || Time->Month > 12 || Time->Day < 1 || Time->Day > 31) {
        return EFI_INVALID_PARAMETER;
    }
    uint8_t regB = cmos_read(0x0B);
    uint8_t sec  = Time->Second;
    uint8_t min  = Time->Minute;
    uint8_t hr   = Time->Hour;
    uint8_t day  = Time->Day;
    uint8_t mon  = Time->Month;
    uint8_t yr   = (uint8_t)(Time->Year % 100U);
    uint8_t cent = (uint8_t)(Time->Year / 100U);

    if (!(regB & 0x04U)) {
        sec  = bin_to_bcd(sec);
        min  = bin_to_bcd(min);
        hr   = bin_to_bcd(hr);
        day  = bin_to_bcd(day);
        mon  = bin_to_bcd(mon);
        yr   = bin_to_bcd(yr);
        cent = bin_to_bcd(cent);
    }
    /* Freeze clock updates (SET bit 7), write, unfreeze */
    cmos_write(0x0B, (uint8_t)(regB | 0x82U));
    cmos_write(0x00, sec);
    cmos_write(0x02, min);
    cmos_write(0x04, hr);
    cmos_write(0x07, day);
    cmos_write(0x08, mon);
    cmos_write(0x09, yr);
    cmos_write(0x32, cent);
    cmos_write(0x0B, (uint8_t)((regB | 0x02U) & ~0x80U));
    return EFI_SUCCESS;
}

static EFI_STATUS rt64_get_wakeup_time(BOOLEAN *Enabled, BOOLEAN *Pending, EFI_TIME *Time) {
    if (!Enabled || !Pending || !Time) return EFI_INVALID_PARAMETER;
    *Enabled = FALSE;
    *Pending = FALSE;
    return rt64_get_time(Time, NULL);
}

static EFI_STATUS rt64_set_wakeup_time(BOOLEAN Enable, EFI_TIME *Time) {
    (void)Enable;
    (void)Time;
    return EFI_UNSUPPORTED;
}

/* =========================================================================
 * RAM-Backed NVRAM Variable Services
 * ========================================================================= */
static uint32_t align4(uint32_t x) {
    return (x + 3U) & ~3U;
}

static RT64_VAR_RECORD_HDR *find_var_record(const CHAR16 *Name, const EFI_GUID *Guid, uint32_t *OutOffset) {
    uint8_t *base = gRtData->VarStore;
    uint32_t used = gRtData->VarStoreUsed;
    uint32_t off  = 0;

    while (off + sizeof(RT64_VAR_RECORD_HDR) <= used) {
        RT64_VAR_RECORD_HDR *rec = (RT64_VAR_RECORD_HDR *)(base + off);
        uint32_t total = (uint32_t)sizeof(RT64_VAR_RECORD_HDR) + align4(rec->NameBytes + rec->DataBytes);
        if (rec->NameBytes == 0 || off + total > used) break;
        if (rec->Valid) {
            const CHAR16 *rec_name = (const CHAR16 *)(base + off + sizeof(RT64_VAR_RECORD_HDR));
            if (rt_guid_eq(&rec->VendorGuid, Guid) && rt_str16_eq(rec_name, Name)) {
                if (OutOffset) *OutOffset = off;
                return rec;
            }
        }
        off += total;
    }
    return NULL;
}

static EFI_STATUS rt64_get_variable(
    CHAR16   *VariableName,
    EFI_GUID *VendorGuid,
    uint32_t *Attributes,
    UINTN    *DataSize,
    void     *Data
) {
    if (!VariableName || !VendorGuid || !DataSize || !gRtData) return EFI_INVALID_PARAMETER;

    RT64_VAR_RECORD_HDR *rec = find_var_record(VariableName, VendorGuid, NULL);
    if (!rec) return EFI_NOT_FOUND;

    /* After ExitBootServices, hide boot-service-only variables without RUNTIME_ACCESS */
    if (gRtData->VirtualModeActive && !(rec->Attributes & EFI_VARIABLE_RUNTIME_ACCESS)) {
        return EFI_NOT_FOUND;
    }

    if (Attributes) *Attributes = rec->Attributes;
    if (*DataSize < rec->DataBytes) {
        *DataSize = rec->DataBytes;
        return EFI_BUFFER_TOO_SMALL;
    }
    if (!Data && rec->DataBytes > 0) return EFI_INVALID_PARAMETER;

    *DataSize = rec->DataBytes;
    if (rec->DataBytes > 0) {
        const uint8_t *payload = (const uint8_t *)rec + sizeof(RT64_VAR_RECORD_HDR) + rec->NameBytes;
        rt_memcpy(Data, payload, rec->DataBytes);
    }
    return EFI_SUCCESS;
}

static EFI_STATUS rt64_get_next_variable_name(
    UINTN    *VariableNameSize,
    CHAR16   *VariableName,
    EFI_GUID *VendorGuid
) {
    if (!VariableNameSize || !VariableName || !VendorGuid || !gRtData) return EFI_INVALID_PARAMETER;

    /* Verify VariableName contains a NUL terminator within *VariableNameSize */
    UINTN max_chars = *VariableNameSize / sizeof(CHAR16);
    int nul_found = 0;
    for (UINTN i = 0; i < max_chars; i++) {
        if (VariableName[i] == 0) { nul_found = 1; break; }
    }
    if (!nul_found) return EFI_INVALID_PARAMETER;

    uint8_t *base = gRtData->VarStore;
    uint32_t used = gRtData->VarStoreUsed;
    uint32_t off  = 0;

    if (VariableName[0] != 0) {
        uint32_t cur_off = 0;
        RT64_VAR_RECORD_HDR *cur = find_var_record(VariableName, VendorGuid, &cur_off);
        if (!cur) return EFI_INVALID_PARAMETER;
        off = cur_off + (uint32_t)sizeof(RT64_VAR_RECORD_HDR) + align4(cur->NameBytes + cur->DataBytes);
    }

    while (off + sizeof(RT64_VAR_RECORD_HDR) <= used) {
        RT64_VAR_RECORD_HDR *rec = (RT64_VAR_RECORD_HDR *)(base + off);
        uint32_t total = (uint32_t)sizeof(RT64_VAR_RECORD_HDR) + align4(rec->NameBytes + rec->DataBytes);
        if (rec->NameBytes == 0 || off + total > used) break;
        if (rec->Valid && (!gRtData->VirtualModeActive || (rec->Attributes & EFI_VARIABLE_RUNTIME_ACCESS))) {
            if (*VariableNameSize < rec->NameBytes) {
                *VariableNameSize = rec->NameBytes;
                return EFI_BUFFER_TOO_SMALL;
            }
            *VariableNameSize = rec->NameBytes;
            rt_memcpy(VariableName, base + off + sizeof(RT64_VAR_RECORD_HDR), rec->NameBytes);
            *VendorGuid = rec->VendorGuid;
            return EFI_SUCCESS;
        }
        off += total;
    }
    return EFI_NOT_FOUND;
}

static EFI_STATUS rt64_set_variable(
    CHAR16   *VariableName,
    EFI_GUID *VendorGuid,
    uint32_t  Attributes,
    UINTN     DataSize,
    void     *Data
) {
    if (!VariableName || VariableName[0] == 0 || !VendorGuid || !gRtData) {
        return EFI_INVALID_PARAMETER;
    }

    RT64_VAR_RECORD_HDR *old = find_var_record(VariableName, VendorGuid, NULL);

    /* Deletion request */
    if (DataSize == 0 || (Attributes & (EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS)) == 0) {
        if (!old) return EFI_NOT_FOUND;
        old->Valid = 0;
        return EFI_SUCCESS;
    }
    if (!Data) return EFI_INVALID_PARAMETER;

    /* At runtime, UEFI requires RUNTIME_ACCESS + NON_VOLATILE (or existing var rules) */
    if (gRtData->VirtualModeActive && !(Attributes & EFI_VARIABLE_RUNTIME_ACCESS)) {
        return EFI_INVALID_PARAMETER;
    }

    uint32_t name_bytes = (uint32_t)rt_str16_bytes(VariableName);
    uint32_t old_data_bytes = 0;
    const uint8_t *old_data_ptr = NULL;

    if (old && (Attributes & EFI_VARIABLE_APPEND_WRITE)) {
        old_data_bytes = old->DataBytes;
        old_data_ptr   = (const uint8_t *)old + sizeof(RT64_VAR_RECORD_HDR) + old->NameBytes;
    }

    uint64_t new_data_bytes64 = (uint64_t)old_data_bytes + (uint64_t)DataSize;
    if (new_data_bytes64 > 32768ULL) return EFI_OUT_OF_RESOURCES;
    uint32_t new_data_bytes = (uint32_t)new_data_bytes64;

    /* In-place update optimization if exact same size and not append */
    if (old && !(Attributes & EFI_VARIABLE_APPEND_WRITE) && old->DataBytes == new_data_bytes) {
        old->Attributes = Attributes & ~EFI_VARIABLE_APPEND_WRITE;
        rt_memcpy((uint8_t *)old + sizeof(RT64_VAR_RECORD_HDR) + old->NameBytes, Data, new_data_bytes);
        return EFI_SUCCESS;
    }

    uint32_t rec_total = (uint32_t)sizeof(RT64_VAR_RECORD_HDR) + align4(name_bytes + new_data_bytes);
    if (gRtData->VarStoreUsed + rec_total > gRtData->VarStoreCapacity) {
        return EFI_OUT_OF_RESOURCES;
    }

    if (old) old->Valid = 0;

    uint8_t *dst = gRtData->VarStore + gRtData->VarStoreUsed;
    rt_memset(dst, 0, rec_total);
    RT64_VAR_RECORD_HDR *nrec = (RT64_VAR_RECORD_HDR *)dst;
    nrec->Valid      = 1;
    nrec->Attributes = Attributes & ~EFI_VARIABLE_APPEND_WRITE;
    nrec->NameBytes  = name_bytes;
    nrec->DataBytes  = new_data_bytes;
    nrec->VendorGuid = *VendorGuid;

    rt_memcpy(dst + sizeof(RT64_VAR_RECORD_HDR), VariableName, name_bytes);
    if (old_data_bytes > 0 && old_data_ptr) {
        rt_memcpy(dst + sizeof(RT64_VAR_RECORD_HDR) + name_bytes, old_data_ptr, old_data_bytes);
    }
    rt_memcpy(dst + sizeof(RT64_VAR_RECORD_HDR) + name_bytes + old_data_bytes, Data, DataSize);
    gRtData->VarStoreUsed += rec_total;
    return EFI_SUCCESS;
}

static EFI_STATUS rt64_query_variable_info(
    uint32_t  Attributes,
    uint64_t *MaximumVariableStorageSize,
    uint64_t *RemainingVariableStorageSize,
    uint64_t *MaximumVariableSize
) {
    (void)Attributes;
    if (!MaximumVariableStorageSize || !RemainingVariableStorageSize || !MaximumVariableSize || !gRtData) {
        return EFI_INVALID_PARAMETER;
    }
    *MaximumVariableStorageSize   = gRtData->VarStoreCapacity;
    *RemainingVariableStorageSize = (gRtData->VarStoreCapacity > gRtData->VarStoreUsed)
                                    ? (gRtData->VarStoreCapacity - gRtData->VarStoreUsed) : 0;
    *MaximumVariableSize          = 32768ULL;
    return EFI_SUCCESS;
}

/* =========================================================================
 * Virtual Addressing (ConvertPointer & SetVirtualAddressMap)
 * ========================================================================= */
static int translate_phys_to_virt(
    uint64_t               phys,
    UINTN                  MapSize,
    UINTN                  DescSize,
    EFI_MEMORY_DESCRIPTOR *Map,
    uint64_t              *out_virt
) {
    UINTN count = MapSize / DescSize;
    uint8_t *p = (uint8_t *)Map;
    for (UINTN i = 0; i < count; i++, p += DescSize) {
        EFI_MEMORY_DESCRIPTOR *d = (EFI_MEMORY_DESCRIPTOR *)p;
        if (!(d->Attribute & EFI_MEMORY_RUNTIME)) continue;
        uint64_t start = d->PhysicalStart;
        uint64_t end   = start + (d->NumberOfPages << 12);
        if (phys >= start && phys < end) {
            *out_virt = d->VirtualStart + (phys - start);
            return 1;
        }
    }
    return 0;
}

static EFI_STATUS rt64_convert_pointer(UINTN DebugDisposition, void **Address) {
    if (!Address) return EFI_INVALID_PARAMETER;
    if (*Address == NULL) {
        return (DebugDisposition & 0x01U) ? EFI_SUCCESS : EFI_INVALID_PARAMETER;
    }
    if (!gActiveVirtMap || gActiveDescSize == 0) return EFI_NOT_FOUND;

    uint64_t virt = 0;
    if (translate_phys_to_virt((uint64_t)(uintptr_t)(*Address), gActiveVirtMapSize, gActiveDescSize, gActiveVirtMap, &virt)) {
        *Address = (void *)(uintptr_t)virt;
        return EFI_SUCCESS;
    }
    return EFI_NOT_FOUND;
}

static EFI_STATUS rt64_set_virtual_address_map(
    UINTN                  MemoryMapSize,
    UINTN                  DescriptorSize,
    uint32_t               DescriptorVersion,
    EFI_MEMORY_DESCRIPTOR *VirtualMap
) {
    (void)DescriptorVersion;
    if (!VirtualMap || DescriptorSize < sizeof(EFI_MEMORY_DESCRIPTOR) || !gRtData) {
        return EFI_INVALID_PARAMETER;
    }
    if (gRtData->VirtualModeActive) {
        return EFI_UNSUPPORTED;
    }

    gActiveVirtMap     = VirtualMap;
    gActiveVirtMapSize = MemoryMapSize;
    gActiveDescSize    = DescriptorSize;

    /* 1. Fire any registered 64-bit EVT_SIGNAL_VIRTUAL_ADDRESS_CHANGE callbacks */
    for (uint32_t i = 0; i < gRtData->VirtCbCount; i++) {
        if (gRtData->VirtCbFn[i]) {
            EFI_EVENT_NOTIFY_64 fn = (EFI_EVENT_NOTIFY_64)(uintptr_t)gRtData->VirtCbFn[i];
            fn((EFI_EVENT)(uintptr_t)gRtData->VirtCbEvent[i], (void *)(uintptr_t)gRtData->VirtCbCtx[i]);
        }
    }

    /* 2. Convert all 14 function pointers inside EFI_RUNTIME_SERVICES_64 */
    EFI_RUNTIME_SERVICES_64 *rt = (EFI_RUNTIME_SERVICES_64 *)(void *)gRtData->RuntimeServicesTable;
    void **fns = (void **)&rt->GetTime;
    for (int i = 0; i < 14; i++) {
        uint64_t v = 0;
        if (translate_phys_to_virt((uint64_t)(uintptr_t)fns[i], MemoryMapSize, DescriptorSize, VirtualMap, &v)) {
            fns[i] = (void *)(uintptr_t)v;
        }
    }
    rt->Hdr.CRC32 = 0;
    rt->Hdr.CRC32 = efi_crc32(rt, rt->Hdr.HeaderSize);

    /* 3. Convert EFI_SYSTEM_TABLE_64 runtime pointers (resides in EfiRuntimeServicesData) */
    if (gRtData->SystemTable64Addr) {
        EFI_SYSTEM_TABLE_64 *st = (EFI_SYSTEM_TABLE_64 *)(uintptr_t)gRtData->SystemTable64Addr;
        st->ConsoleInHandle   = NULL;
        st->ConIn             = NULL;
        st->ConsoleOutHandle  = NULL;
        st->ConOut            = NULL;
        st->StandardErrorHandle = NULL;
        st->StdErr            = NULL;
        st->BootServices      = NULL;

        uint64_t v = 0;
        if (st->FirmwareVendor && translate_phys_to_virt((uint64_t)(uintptr_t)st->FirmwareVendor, MemoryMapSize, DescriptorSize, VirtualMap, &v)) {
            st->FirmwareVendor = (CHAR16 *)(uintptr_t)v;
        }
        if (st->RuntimeServices && translate_phys_to_virt((uint64_t)(uintptr_t)st->RuntimeServices, MemoryMapSize, DescriptorSize, VirtualMap, &v)) {
            st->RuntimeServices = (EFI_RUNTIME_SERVICES_64 *)(uintptr_t)v;
        }
        if (st->ConfigurationTable && translate_phys_to_virt((uint64_t)(uintptr_t)st->ConfigurationTable, MemoryMapSize, DescriptorSize, VirtualMap, &v)) {
            st->ConfigurationTable = (EFI_CONFIGURATION_TABLE_64 *)(uintptr_t)v;
        }
        st->Hdr.CRC32 = 0;
        st->Hdr.CRC32 = efi_crc32(st, st->Hdr.HeaderSize);
    }

    gRtData->VirtualModeActive = 1;
    gActiveVirtMap     = NULL;
    gActiveVirtMapSize = 0;
    gActiveDescSize    = 0;

    /* 4. Relocate our own gRtData pointer last (physical mode ends on return) */
    uint64_t new_rt_data = 0;
    if (translate_phys_to_virt((uint64_t)(uintptr_t)gRtData, MemoryMapSize, DescriptorSize, VirtualMap, &new_rt_data)) {
        gRtData = (RT64_SHARED_DATA *)(uintptr_t)new_rt_data;
    }
    return EFI_SUCCESS;
}

/* =========================================================================
 * Misc Runtime Services (Monotonic Count, Capsule, ResetSystem)
 * ========================================================================= */
static EFI_STATUS rt64_get_next_high_monotonic_count(uint32_t *HighCount) {
    if (!HighCount || !gRtData) return EFI_INVALID_PARAMETER;
    gRtData->HighMonotonicCount++;
    *HighCount = gRtData->HighMonotonicCount;
    return EFI_SUCCESS;
}

static EFI_STATUS rt64_update_capsule(void **CapsuleHeaderArray, UINTN CapsuleCount, EFI_PHYSICAL_ADDRESS ScatterGatherList) {
    (void)CapsuleHeaderArray; (void)CapsuleCount; (void)ScatterGatherList;
    return EFI_UNSUPPORTED;
}

static EFI_STATUS rt64_query_capsule_capabilities(void **CapsuleHeaderArray, UINTN CapsuleCount, uint64_t *MaximumCapsuleSize, int *ResetType) {
    (void)CapsuleHeaderArray; (void)CapsuleCount;
    if (!MaximumCapsuleSize || !ResetType) return EFI_INVALID_PARAMETER;
    return EFI_UNSUPPORTED;
}

static void rt64_reset_system(int ResetType, EFI_STATUS ResetStatus, UINTN DataSize, void *ResetData) {
    (void)ResetStatus; (void)DataSize; (void)ResetData;
    __asm__ volatile ("cli");

    if (ResetType == EfiResetShutdown) {
        if (gRtData && gRtData->AcpiPm1aCntPort) {
            uint16_t val_a = (uint16_t)(((gRtData->AcpiSlpTypS5a & 0x7U) << 10) | (1U << 13));
            io_outw(gRtData->AcpiPm1aCntPort, val_a);
            if (gRtData->AcpiPm1bCntPort) {
                uint16_t val_b = (uint16_t)(((gRtData->AcpiSlpTypS5b & 0x7U) << 10) | (1U << 13));
                io_outw(gRtData->AcpiPm1bCntPort, val_b);
            }
        }
        /* QEMU / PIIX4 / Q35 fallback shutdown ports */
        io_outw(0x604, 0x2000);
        io_outw(0xB004, 0x2000);
    }

    if (ResetType == EfiResetWarm) {
        io_outb(0xCF9, 0x02);
        io_outb(0xCF9, 0x06);
    } else {
        io_outb(0xCF9, 0x02);
        io_outb(0xCF9, 0x0E);
        io_outb(0xCF9, 0x06);
    }
    io_outb(0x64, 0xFE);
    for (;;) { __asm__ volatile ("hlt"); }
}

/* =========================================================================
 * Module Entry Point (called once by core64 before booting payload)
 * ========================================================================= */
EFI_STATUS rt64_entry(RT64_SHARED_DATA *data) {
    if (!data) return EFI_INVALID_PARAMETER;
    gRtData = data;

    EFI_RUNTIME_SERVICES_64 *rt = (EFI_RUNTIME_SERVICES_64 *)(void *)data->RuntimeServicesTable;
    rt_memset(rt, 0, sizeof(*rt));

    /* EFI_RUNTIME_SERVICES_SIGNATURE = 0x56524553544e5552 ('RUNTSERV') */
    rt->Hdr.Signature  = 0x56524553544e5552ULL;
    rt->Hdr.Revision   = 0x00020046U; /* UEFI 2.70 */
    rt->Hdr.HeaderSize = (uint32_t)sizeof(EFI_RUNTIME_SERVICES_64);
    rt->Hdr.CRC32      = 0;
    rt->Hdr.Reserved   = 0;

    rt->GetTime                   = rt64_get_time;
    rt->SetTime                   = rt64_set_time;
    rt->GetWakeupTime             = rt64_get_wakeup_time;
    rt->SetWakeupTime             = rt64_set_wakeup_time;
    rt->SetVirtualAddressMap      = rt64_set_virtual_address_map;
    rt->ConvertPointer            = rt64_convert_pointer;
    rt->GetVariable               = rt64_get_variable;
    rt->GetNextVariableName       = rt64_get_next_variable_name;
    rt->SetVariable               = rt64_set_variable;
    rt->GetNextHighMonotonicCount = rt64_get_next_high_monotonic_count;
    rt->ResetSystem               = rt64_reset_system;
    rt->UpdateCapsule             = rt64_update_capsule;
    rt->QueryCapsuleCapabilities  = rt64_query_capsule_capabilities;
    rt->QueryVariableInfo         = rt64_query_variable_info;

    rt->Hdr.CRC32 = efi_crc32(rt, rt->Hdr.HeaderSize);
    data->RuntimeServices64Addr = (uint64_t)(uintptr_t)rt;
    return EFI_SUCCESS;
}
