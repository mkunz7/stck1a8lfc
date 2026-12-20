# Source Diffs Against Upstream Quibble Across All Three Builds

All altered Quibble builds in [`quibble/`](./quibble/) derive from exact, pinned upstream commits:
* **[`maharmstone/quibble`](https://github.com/maharmstone/quibble)** @ [`7402412`](https://github.com/maharmstone/quibble/commit/7402412) (*`enum_keys: handle CM_KEY_INDEX entries`*)
* **[`maharmstone/ntfs`](https://github.com/maharmstone/ntfs)** @ [`57c61b6`](https://github.com/maharmstone/ntfs/commit/57c61b6) (*`make_huffman_decode_table: fix for GCC 14`*)

Because we built and verified three progressively more standalone Quibble configurations for the 1st-Gen Bay Trail Intel Compute Stick (`STCK1A8LFC`), [`quibble/patches/`](./quibble/patches/) provides **both incremental per-stage patches** (`01` -> `02` -> `03`) **and single-shot cumulative patches** (`git apply`-verified against upstream `7402412` / `57c61b6`).

---

## 1. Build Matrix & Patch Files

| Build Variant | UEFI Output Binary | Target BIOS Mode & Role | Incremental Patch Series (`quibble/patches/`) | Single-Shot Patch from Upstream `7402412` | `ntfs.efi` Submodule Patch (`57c61b6`) |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **Build 1: Chainloaded X64 Quibble** | `quibble.efi` (`1.23 MB` `PE32+`) + `ntfs.efi` (`PE32+`) | Chainloaded *after* [`BayTrailWin64Shim`](./src/BayTrailWin64Shim.c) (`Ubuntu 64-Bit`) or [`EfiThunk32to64.efi`](./thunk32to64/README.md) (`Windows 32-Bit`) | [`01-chainloaded-x64-wtg-1gb-pmic.patch`](./quibble/patches/01-chainloaded-x64-wtg-1gb-pmic.patch)<br/>*(6 files, `+458 / -100`)* | [`01-chainloaded-x64-wtg-1gb-pmic.patch`](./quibble/patches/01-chainloaded-x64-wtg-1gb-pmic.patch) | [`04a-ntfs-x64-clang-efiapi.patch`](./quibble/patches/04a-ntfs-x64-clang-efiapi.patch)<br/>*(2 files, `+10 / -2`)* |
| **Build 2: Standalone X64 Quibble** *(No `BayTrailWin64Shim`)* | `BOOTX64.EFI` (`1.30 MB` `PE32+`) + `drivers_x64/ntfs.efi` (`PE32+`) | Boots **directly** from `Ubuntu 14.04 64-Bit` BIOS mode (embeds `FCBYT10H` Linux->Windows ACPI swap) | `01` + [`02-standalone-x64-baytrail-acpi-swap.patch`](./quibble/patches/02-standalone-x64-baytrail-acpi-swap.patch)<br/>*(4 files, `+4,446 / -12`)* | [`full-standalone-x64.patch`](./quibble/patches/full-standalone-x64.patch)<br/>*(7 files, `+4,904 / -112`)* | [`04a-ntfs-x64-clang-efiapi.patch`](./quibble/patches/04a-ntfs-x64-clang-efiapi.patch)<br/>*(2 files, `+10 / -2`)* |
| **Build 3: Thunk-Less `IA32 -> Win64` + Unified Dual-Mode Quibble** *(No `EfiThunk32to64`)* | `BOOTIA32.EFI` (`1.26 MB` `PE32`) + `drivers_ia32/ntfs.efi` (`PE32`) *and* `BOOTX64.EFI` (`PE32+`) | Boots **64-bit `ntoskrnl.exe` directly from 32-bit `IA32` UEFI** (`Windows 32-Bit` BIOS mode) with zero Boot Services thunks; same source tree also compiles Build 2 (`BOOTX64.EFI`) | `01` + `02` + [`03-thunkless-ia32-to-win64.patch`](./quibble/patches/03-thunkless-ia32-to-win64.patch)<br/>*(16 files, `+2,550 / -1,197`)* | [`full-dual-mode-x64-and-ia32-to-win64.patch`](./quibble/patches/full-dual-mode-x64-and-ia32-to-win64.patch)<br/>*(19 files, `+7,451 / -1,306`)* | [`04b-ntfs-dual-arch-x64-and-ia32.patch`](./quibble/patches/04b-ntfs-dual-arch-x64-and-ia32.patch)<br/>*(2 files, `+54 / -2`)* |

### Compiler Target Flags by Build

| Build | Compiler Target & Key Defines | Output PE Subsystem / Machine |
| :--- | :--- | :--- |
| **Build 1 & Build 2 (`X64`)** | `clang++ -target x86_64-w64-mingw32 -D__x86_64__ -std=c++20 -ffreestanding -fshort-wchar -mno-red-zone` | `PE32+` (`Machine = 0x8664`, `EFI_APPLICATION` `10`) |
| **Build 3 (`IA32 -> Win64`)** | `clang++ -target i686-w64-mingw32 -D_X86_ -DQUIBBLE_32_TO_64 -std=c++20 -ffreestanding -fshort-wchar` | `PE32` (`Machine = 0x014c`, `EFI_APPLICATION` `10`) -> jumps to **64-bit `AMD64` `ntoskrnl.exe`** |

---

## 2. Build 1 Diff Breakdown — Chainloaded 64-Bit X64 Quibble
**Patch:** [`quibble/patches/01-chainloaded-x64-wtg-1gb-pmic.patch`](./quibble/patches/01-chainloaded-x64-wtg-1gb-pmic.patch) (`6 files changed, 458 insertions(+), 100 deletions(-)`) + [`quibble/patches/04a-ntfs-x64-clang-efiapi.patch`](./quibble/patches/04a-ntfs-x64-clang-efiapi.patch) (`2 files changed, 10 insertions(+), 2 deletions(-)`)

```text
src/boot.cpp  | 280 +++++++++++++++++++++++++++++++++++++++++++---------------
src/hw.cpp    | 135 +++++++++++++++++++++++++++-
src/menu.cpp  |  34 +++++--
src/misc.cpp  |  44 ++++++---
src/print.cpp |  61 ++++++++++++-
src/quibble.h |   4 +-
```

### Key Code Diffs in Build 1

1. **USB / Windows-To-Go Removable Disk Enumeration (`src/hw.cpp`, `src/quibble.h`):**
   Upstream Quibble skipped every block handle with `io->Media->RemovableMedia == true`, excluding USB flash drives and removable-flagged USB SSD bridges from ARC `multi(0)disk(0)rdisk(N)` numbering. We replace that with optical-only exclusion (`MEDIA_CDROM_DP` / 2048-byte optical sectors) and detect UEFI `MSG_USB_DP` device paths:
   ```diff
   --- a/src/hw.cpp
   +++ b/src/hw.cpp
   @@ -1122,7 +1199,7 @@ EFI_STATUS look_for_block_devices(EFI_BOOT_SERVICES* bs) {
   -        if (!io->Media->RemovableMedia) {
   +        if (!is_optical_device_path(dp, io->Media->BlockSize)) {
                Status = bs->AllocatePool(EfiLoaderData, sizeof(block_device), (void**)&bd);
   ...
   +            bd->is_usb = is_usb_device_path(dp);
   +            bd->is_removable = io->Media->RemovableMedia;
   ```

2. **Automatic USB 3.0 Boot Driver Promotion (`BootDriverFlags |= 0x14`, `src/boot.cpp`):**
   Upstream Quibble only loaded `Start == SERVICE_BOOT_START (0)` drivers and ignored `Control\BootDriverFlags` + per-service `BootFlags`, causing `0x0000007B` (`INACCESSIBLE_BOOT_DEVICE`) over USB. When the boot volume is on USB, we promote `0x14` (`CM_SERVICE_USB_DISK_BOOT_LOAD | CM_SERVICE_USB3_DISK_BOOT_LOAD`), pulling `USBXHCI.SYS`, `UCX01000.SYS`, `USBHUB3.SYS`, `USBSTOR.SYS`, and `UASPSTOR.SYS` into the boot driver list:
   ```diff
   --- a/src/boot.cpp
   +++ b/src/boot.cpp
   +    uint32_t boot_driver_flags = 0;
   +    fetch_reg_dword(bs, reg, control, L"BootDriverFlags", &boot_driver_flags);
   +    if (boot_from_usb) {
   +        print_string("USB / Windows-To-Go boot volume detected: promoting USB boot drivers (BootDriverFlags |= 0x14).\n");
   +        boot_driver_flags |= 0x14;
   +    }
   ...
   +        bool usb_promoted = false;
   +        if (start != SERVICE_BOOT_START && boot_driver_flags != 0) {
   +            uint32_t svc_boot_flags = 0;
   +            if (fetch_reg_dword(bs, reg, key, L"BootFlags", &svc_boot_flags) &&
   +                (svc_boot_flags & boot_driver_flags) != 0) {
   +                usb_promoted = true;
   +            }
   +        }
   ```

3. **Dynamic `SystemPath=auto\Windows` Discovery & Zero-Config Menu (`src/boot.cpp`, `src/menu.cpp`):**
   Scans all `SimpleFileSystem` partitions (including NTFS volumes bound by `ntfs.efi`) for `\Windows\system32\ntoskrnl.exe` whenever `SystemPath=auto\Windows` is set or `freeldr.ini` is missing, and fixes an upstream truncation bug when `EFI_QUIBBLE_PROTOCOL::GetArcName` returns `EFI_UNSUPPORTED`.

4. **Bay Trail `INT33F4` (`AXP288` PMIC) `_HRV` `0x02 -> 0x03` DSDT Patch (`src/hw.cpp`):**
   Patches AML `Name (_HRV, 0x02)` (`08 5F 48 52 56 0A 02`) to `0x03` in RAM (adjusting the DSDT checksum) so 64-bit WHQL `pmic.inf` (`ACPI\VEN_INT&DEV_33F4&REV_0003`) binds and powers the `RTL8723BS` SDIO Wi-Fi rail.

5. **1 GB RAM Footprint, GOP Framebuffer Preservation & Clang/LLD Fixes (`src/quibble.h`, `src/boot.cpp`, `src/misc.cpp`, `ntfs/src/ntfs.cpp`):**
   * Reduces `FT_POOL_PAGES` from `16 MB` to `4 MB` (`src/quibble.h`).
   * Makes `HKLM\SYSTEM\HardwareConfig\LastId` optional (fixing `EFI_NOT_FOUND` on freshly deployed WIM/ESD hives) and adds Tiny10 boot font fallbacks.
   * Preserves the physical UEFI GOP framebuffer base in `BOOT_GRAPHICS_CONTEXT` (`block1->internal.unk5 = framebuffer`) so Windows 10 `BasicDisplay.sys` renders `1920x1080` boot graphics instead of a black screen:
     ```diff
     --- a/src/boot.cpp
     +++ b/src/boot.cpp
     @@ -3385,7 +3513,7 @@ static void set_graphics_context(...)
          block1->stride = gop_info.PixelsPerScanLine * bpp / 8;
          block1->internal.size = 0x28;
     -    block1->internal.unk5 = 0; // physical address of framebuffer? Gets overwritten with virtual address below
     +    block1->internal.unk5 = framebuffer;
          block1->internal.framebuffer = framebuffer_va;
     ```
   * Fixes non-standard `void memcpy(...)` / `void memmove(...)` / `void wcsncpy(...)` / `void wcsncat(...)` signatures in `src/misc.cpp` to return `dest` per ISO C (preventing Clang `-O2` return-register clobbering) and makes `memmove` overlap-safe.
   * Adds missing `EFIAPI` (`ms_abi`) calling-convention attributes on `drv_supported` and `get_driver_name` in `ntfs/src/ntfs.cpp`:
     ```diff
     --- a/src/ntfs.cpp
     +++ b/src/ntfs.cpp
     -static EFI_STATUS drv_supported(EFI_DRIVER_BINDING_PROTOCOL* This, EFI_HANDLE ControllerHandle,
     +static EFI_STATUS EFIAPI drv_supported(EFI_DRIVER_BINDING_PROTOCOL* This, EFI_HANDLE ControllerHandle,
     ...
     -static EFI_STATUS get_driver_name(EFI_QUIBBLE_PROTOCOL* This, CHAR16* DriverName, UINTN* DriverNameLen) {
     +static EFI_STATUS EFIAPI get_driver_name(EFI_QUIBBLE_PROTOCOL* This, CHAR16* DriverName, UINTN* DriverNameLen) {
     ```

---

## 3. Build 2 Diff Breakdown — Standalone 64-Bit X64 Quibble (`BOOTX64.EFI`, No `BayTrailWin64Shim`)
**Incremental Patch (on top of Build 1):** [`quibble/patches/02-standalone-x64-baytrail-acpi-swap.patch`](./quibble/patches/02-standalone-x64-baytrail-acpi-swap.patch) (`4 files changed, 4446 insertions(+), 12 deletions(-)`)  
**All-in-One Patch (from upstream `7402412`):** [`quibble/patches/full-standalone-x64.patch`](./quibble/patches/full-standalone-x64.patch) (`7 files changed, 4904 insertions(+), 112 deletions(-)`)

```text
src/boot.cpp         |   76 +-
src/hw.cpp           |  315 ++++
src/quibble.h        |    1 +
src/win_acpi_blobs.h | 4066 ++++++++++++++++++++++++++++++++++++++++++++++++++
```

### Key Code Diffs in Build 2

1. **Pre-Memory-Map Bay Trail `FCBYT10H` Linux->Windows ACPI Table Swap (`src/hw.cpp`, `src/win_acpi_blobs.h`, `src/boot.cpp`):**
   Folds `BayTrailWin64Shim` directly into `efi_main()` *before* `process_memory_map()` runs, so newly allocated `< 4 GiB` `EfiACPIReclaimMemory` pages for Windows `FACP` (`HW_REDUCED_ACPI = 1`), `BCFG`, relocated `DSDT` (patched to the live 64-bit BIOS `GNVS` address + `INT33F4` `_HRV = 0x03`), `XSDT`, and `RSDT` are automatically captured in Windows' `LoaderSpecialMemory` descriptor list. Strictly gated on `FACP` OEM ID `"INTEL "` + OEM Table ID `"FCBYT10H"` so generic PCs and VMs are never altered:
   ```diff
   --- a/src/hw.cpp
   +++ b/src/hw.cpp
   +    bool is_fcbyt10h = (live_facp_len >= 36 &&
   +                        !memcmp(live_facp + 10, "INTEL ", 6) &&
   +                        !memcmp(live_facp + 16, "FCBYT10H", 8));
   +
   +    if (!is_fcbyt10h || ((live_flags & (1U << 20)) && has_bcfg_already)) {
   +        // Either non-FCBYT10H hardware or already in Windows ACPI mode; run idempotent PMIC _HRV fix only.
   +        patch_baytrail_acpi_tables(primary);
   +        return;
   +    }
   ```
   ```diff
   --- a/src/boot.cpp
   +++ b/src/boot.cpp
   @@ -5590,6 +5592,9 @@ EFI_STATUS EFIAPI efi_main(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE* SystemTable
        systable = SystemTable;
        image_handle = ImageHandle;
   +    if (SystemTable->BootServices && SystemTable->BootServices->SetWatchdogTimer)
   +        SystemTable->BootServices->SetWatchdogTimer(0, 0, 0, NULL);
   ...
   +    patch_baytrail_acpi_early(systable->BootServices);
   ```

2. **Dual-Architecture `drivers_x64\` / `drivers_ia32\` Directory Lookup & Multi-Node `FILEPATH_DEVICE_PATH` Resolution (`src/boot.cpp`):**
   Upgrades `load_efi_drivers()` to check `drivers_x64` (on X64) or `drivers_ia32` (on IA32) before falling back to `drivers`, walks multi-node UEFI `FILEPATH_DEVICE_PATH` chains (matching `open_parent_dir`), fixes an upstream `wcsncat` length-argument bug, and skips wrong-architecture `.efi` drivers (`EFI_UNSUPPORTED`) so `BOOTX64.EFI` and `BOOTIA32.EFI` coexist in `\EFI\BOOT\`.

---

## 4. Build 3 Diff Breakdown — Thunk-Less `32-Bit IA32 -> 64-Bit Win64` Quibble (`BOOTIA32.EFI`, No `EfiThunk32to64`)
**Incremental Patch (on top of Build 1 + 2):** [`quibble/patches/03-thunkless-ia32-to-win64.patch`](./quibble/patches/03-thunkless-ia32-to-win64.patch) (`16 files changed, 2550 insertions(+), 1197 deletions(-)`)  
**All-in-One Patch (from upstream `7402412`):** [`quibble/patches/full-dual-mode-x64-and-ia32-to-win64.patch`](./quibble/patches/full-dual-mode-x64-and-ia32-to-win64.patch) (`19 files changed, 7451 insertions(+), 1306 deletions(-)`) + [`quibble/patches/04b-ntfs-dual-arch-x64-and-ia32.patch`](./quibble/patches/04b-ntfs-dual-arch-x64-and-ia32.patch)

```text
src/apiset.cpp          |    8 +-
src/boot.cpp            |  518 ++++++++-------
src/debug.cpp           |    8 +
src/hw.cpp              |   34 +-
src/jump64.S            |  128 ++++
src/mem.cpp             |  184 ++++--
src/peload.cpp          |   42 +-
src/peload.h            |    5 +-
src/print.cpp           |   79 ++-
src/quibble.h           |   36 +-
src/rt64_blob.h         |  390 +++++++++++
src/thunkless32to64.cpp |  387 +++++++++++
src/thunkless32to64.h   |   79 +++
src/win.h               | 1676 +++++++++++++++++++++++------------------------
src/win_target.h        |  168 +++++
src/x86.h               |    5 +-
```

### Key Code Diffs in Build 3

1. **Cross-Bitness 8-Byte `win_ptr<T>` & 16-Byte `WIN_LIST_ENTRY` Layer (`src/win_target.h`, `src/win.h`):**
   Upstream Quibble uses native `void*`, `LIST_ENTRY`, and `uintptr_t` inside Windows kernel structures (`LOADER_PARAMETER_BLOCK`, `KPCR`, `KPRCB`, `KLDR_DATA_TABLE_ENTRY`, `MEMORY_ALLOCATION_DESCRIPTOR`), which are 4 bytes wide when compiled as a 32-bit IA32 UEFI binary (`-target i686-w64-mingw32`) and would silently truncate `0xFFFFF800...` 64-bit Windows virtual addresses.  
   `src/win_target.h` separates **host UEFI bitness** (`__i386__` vs `__x86_64__`) from **target Windows kernel bitness** (`TARGET_WIN64`, enabled by `__x86_64__ || QUIBBLE_32_TO_64`) using a trivial standard-layout 8-byte `win_ptr<T>` wrapper; all **511 pointer fields** and **~600 `sizeof`/`offsetof` `static_assert`s** in `src/win.h` pass at compile time on **both** `x86_64` and `i686`:
   ```cpp
   // src/win_target.h (when compiled with -target i686-w64-mingw32 -DQUIBBLE_32_TO_64)
   template<typename T>
   struct win_ptr {
       uint64_t raw;
       constexpr win_ptr() = default;
       constexpr win_ptr(std::nullptr_t) noexcept : raw(0) {}
       template<typename U>
       win_ptr(U* p) noexcept : raw((uint64_t)(uintptr_t)p) {} // zero-extended 32-bit physical ptr
       constexpr T* host() const noexcept { return (T*)(uintptr_t)raw; }
       constexpr explicit operator uint64_t() const noexcept { return raw; }
   };
   static_assert(sizeof(win_ptr<void>) == 8);
   static_assert(sizeof(WIN_LIST_ENTRY) == 16);
   ```

2. **64-Bit `PE32+` Relocation & 4-Level `PML4` Construction from 32-Bit Protected Mode (`src/peload.cpp`, `src/mem.cpp`, `src/boot.cpp`):**
   * Upgrades `peload.cpp` (`IMAGE_REL_BASED_DIR64`, `resolve_imports2_64`, `randomize_security_cookie`, `relocate`) and `mem.cpp` (`map_memory(bs, mappings, uint64_t va, uint64_t pa, ...)`) to 64-bit `uint64_t` virtual addresses so 32-bit IA32 UEFI loads and relocates 64-bit `ntoskrnl.exe` and all 80+ `.sys` boot drivers at `0xFFFFF808...`.
   * Preserves the 32-bit UEFI `IDT` while 32-bit Boot Services timer interrupts are active, deferring 64-bit `GDT64`, `TSS64`, `IDT64`, and `CR3 = pml4` activation until after `ExitBootServices()`.
   * Identity-maps `quibble_ia32.efi`'s own loaded pages and `quibble_handoff64_t` into the 64-bit `PML4` so the post-`ExitBootServices` trampoline executes seamlessly across paging activation.

3. **Embedded 64-Bit UEFI Runtime Services (`src/thunkless32to64.h`, `src/thunkless32to64.cpp`, `src/rt64_blob.h`):**
   Before `process_memory_map()`, `quib32_init_rt64()` verifies `CPUID` Long Mode (`0x80000001`), snapshots all 32-bit UEFI NVRAM variables into `< 2 GiB` `EfiRuntimeServicesData`, relocates our 6 KB 64-bit `rt64` Runtime Services PE32+ image into `< 2 GiB` `EfiRuntimeServicesCode`, and points `LOADER_PARAMETER_BLOCK.FirmwareInformation.EfiInformation.VirtualEfiRuntimeServices` at `&rt64->GetTime` (`RuntimeServicesTable + 24`).

4. **Direct `32-Bit Protected Mode -> 64-Bit Long Mode -> KiSystemStartup` Assembly Transition (`src/jump64.S`):**
   Runs immediately after 32-bit `ExitBootServices()`:
   * Disables 32-bit paging (`CR0.PG = 0`), enables `CR4` (`PAE | PGE | OSFXSR | OSXMMEXCPT`), loads 64-bit `CR3 = pml4_pa`, sets `IA32_EFER` (`SCE | LME | [NXE]`), re-enables `CR0` (`PG | AM | WP | NE | ET | PE`), and far-returns (`lretl`) into `.code64`.
   * Loads Windows' 64-bit `GDT64`, `TR = 0x40` (`KTSS64`), and `IDT64`.
   * Calls `rt64_entry(rt64_data_pa)` and `rt64->SetVirtualAddressMap(...)` so Windows' `0xFFFFF800...` runtime mappings are live.
   * Aligns `%rsp = kernel_rsp0 - 0x20` (32-byte MS x64 shadow space), sets `%rcx = loader_block_va`, and calls 64-bit `ntoskrnl.exe!KiSystemStartup`.

5. **32-Bit Freestanding 64-Bit Division & libc++ Helpers (`src/print.cpp`, `ntfs/src/misc.cpp`):**
   Provides freestanding bitwise 64-bit `__udivdi3`, `__umoddi3`, `__divdi3`, `__moddi3`, i686 `__cdecl _setjmp` / `_setjmp3`, and `std::__1::__hash_memory` for 32-bit `quibble_ia32.efi` and 32-bit `ntfs.efi`.

---

## 5. Reproducing Any Individual Build from Upstream Git

```bash
# 1. Clone pristine upstream Quibble + ntfs submodule at the exact base commits
git clone https://github.com/maharmstone/quibble.git quibble-clean
cd quibble-clean
git checkout 7402412

git clone https://github.com/maharmstone/ntfs.git ntfs
git -C ntfs checkout 57c61b6
```

Then apply **whichever build variant** you want to inspect or compile:

* **Option A — Build 1 Only (Chainloaded 64-Bit X64 Quibble behind `BayTrailWin64Shim` / `EfiThunk32to64`):**
  ```bash
  git apply /path/to/compute-stick-uefi/quibble/patches/01-chainloaded-x64-wtg-1gb-pmic.patch
  git -C ntfs apply /path/to/compute-stick-uefi/quibble/patches/04a-ntfs-x64-clang-efiapi.patch
  ```

* **Option B — Build 2 Only (Standalone 64-Bit X64 `BOOTX64.EFI` with Bay Trail ACPI swap, no `BayTrailWin64Shim`):**
  ```bash
  git apply /path/to/compute-stick-uefi/quibble/patches/full-standalone-x64.patch
  # (equivalent to applying 01-chainloaded-x64-wtg-1gb-pmic.patch then 02-standalone-x64-baytrail-acpi-swap.patch)
  git -C ntfs apply /path/to/compute-stick-uefi/quibble/patches/04a-ntfs-x64-clang-efiapi.patch
  ```

* **Option C — Build 3 / Full Unified Tree (Standalone X64 `BOOTX64.EFI` + Thunk-Less `IA32 -> Win64` `BOOTIA32.EFI`):**
  ```bash
  git apply /path/to/compute-stick-uefi/quibble/patches/full-dual-mode-x64-and-ia32-to-win64.patch
  # (equivalent to applying 01 -> 02 -> 03 sequentially; matches compute-stick-uefi/quibble/src byte-for-byte)
  git -C ntfs apply /path/to/compute-stick-uefi/quibble/patches/04b-ntfs-dual-arch-x64-and-ia32.patch
  ```
