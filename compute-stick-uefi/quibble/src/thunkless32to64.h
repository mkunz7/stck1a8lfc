#pragma once

#include <stdint.h>
#include <stddef.h>
#include <efibind.h>
#include <efidef.h>
#include <efiapi.h>

#ifdef QUIBBLE_32_TO_64

#pragma pack(push, 1)
typedef struct {
    uint32_t pml4_pa;            // 0x00
    uint32_t efer_or_mask;       // 0x04
    uint16_t temp_gdtr_limit;    // 0x08
    uint32_t temp_gdtr_base;     // 0x0A
    uint16_t pad0;               // 0x0E
    uint64_t temp_gdt[4];        // 0x10 (0x00 null, 0x08 code32, 0x10 code64, 0x18 data64)
    uint16_t win_gdtr_limit;     // 0x30
    uint64_t win_gdtr_base;      // 0x32
    uint16_t pad1a;              // 0x3A
    uint32_t pad1b;              // 0x3C
    uint16_t win_idtr_limit;     // 0x40
    uint64_t win_idtr_base;      // 0x42
    uint16_t pad2a;              // 0x4A
    uint32_t pad2b;              // 0x4C
    uint64_t rt64_entry_pa;      // 0x50
    uint64_t rt64_data_pa;       // 0x58
    uint64_t rt64_table_pa;      // 0x60 (&rt_data->RuntimeServicesTable[0])
    uint64_t efi_rt_map_pa;      // 0x68
    uint64_t efi_rt_map_size;    // 0x70
    uint64_t efi_rt_desc_size;   // 0x78
    uint64_t kernel_rsp0;        // 0x80
    uint64_t loader_block_va;    // 0x88
    uint64_t ki_system_startup;  // 0x90
} quib_32to64_handoff;
#pragma pack(pop)

static_assert(offsetof(quib_32to64_handoff, pml4_pa) == 0x00);
static_assert(offsetof(quib_32to64_handoff, efer_or_mask) == 0x04);
static_assert(offsetof(quib_32to64_handoff, temp_gdtr_limit) == 0x08);
static_assert(offsetof(quib_32to64_handoff, temp_gdtr_base) == 0x0A);
static_assert(offsetof(quib_32to64_handoff, temp_gdt) == 0x10);
static_assert(offsetof(quib_32to64_handoff, win_gdtr_limit) == 0x30);
static_assert(offsetof(quib_32to64_handoff, win_gdtr_base) == 0x32);
static_assert(offsetof(quib_32to64_handoff, win_idtr_limit) == 0x40);
static_assert(offsetof(quib_32to64_handoff, win_idtr_base) == 0x42);
static_assert(offsetof(quib_32to64_handoff, rt64_entry_pa) == 0x50);
static_assert(offsetof(quib_32to64_handoff, rt64_data_pa) == 0x58);
static_assert(offsetof(quib_32to64_handoff, rt64_table_pa) == 0x60);
static_assert(offsetof(quib_32to64_handoff, efi_rt_map_pa) == 0x68);
static_assert(offsetof(quib_32to64_handoff, efi_rt_map_size) == 0x70);
static_assert(offsetof(quib_32to64_handoff, efi_rt_desc_size) == 0x78);
static_assert(offsetof(quib_32to64_handoff, kernel_rsp0) == 0x80);
static_assert(offsetof(quib_32to64_handoff, loader_block_va) == 0x88);
static_assert(offsetof(quib_32to64_handoff, ki_system_startup) == 0x90);

EFI_STATUS quib32_init_rt64(EFI_BOOT_SERVICES* bs, EFI_HANDLE image_handle);
void* quib32_get_rt64_gettime_pa();
void quib32_get_own_image_range(uintptr_t* out_base, unsigned int* out_pages);
quib_32to64_handoff* quib32_get_handoff_struct();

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
);

extern "C" [[noreturn]] void __cdecl quibble_enter_win64(quib_32to64_handoff* handoff);

#endif
