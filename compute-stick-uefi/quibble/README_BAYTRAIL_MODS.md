# Standalone Dual-Mode Quibble (Zero `EfiThunk32to64`, Zero `BayTrailWin64Shim`, Zero `bootmgfw.efi` / `winload.efi`)

This build upgrades [Quibble](https://github.com/maharmstone/quibble) (Mark Harmstone's open-source C++20 direct Windows kernel loader) so a single dual-mode EFI System Partition boots **64-bit Windows 10/11 directly into `ntoskrnl.exe!KiSystemStartup`** in **both** BIOS modes of the 1 GB RAM Intel Compute Stick `STCK1A8LFC` — completely eliminating `BayTrailWin64Shim`, `EfiThunk32to64`, `bootmgfw.efi`, and `winload.efi`:

1. **`Ubuntu 14.04 64-bit` BIOS Mode (`\EFI\BOOT\BOOTX64.EFI` + `\EFI\BOOT\drivers_x64\ntfs.efi`):**
   - Native 64-bit `quibble.efi` (`PE32+`, `Machine=0x8664`) with the full **Linux-to-Windows Bay Trail `FCBYT10H` ACPI swap** (`patch_baytrail_acpi_early()` in `src/hw.cpp` + `src/win_acpi_blobs.h`) embedded directly before `process_memory_map()`.
   - Automatically detects `INTEL ` / `FCBYT10H` firmware lacking `HW_REDUCED_ACPI`, allocates `< 4 GiB` `EfiACPIReclaimMemory`, installs the Windows `HW_REDUCED_ACPI` `FACP`, relocates the Windows `DSDT`'s `GNVS` `OperationRegion` to the live BIOS `GNVS` address, patches `INT33F4` PMIC `_HRV` (`0x02` -> `0x03`) for 64-bit WHQL `PMIC.sys`, appends `BCFG` to `XSDT`/`RSDT`, and updates `RSDP` checksums.

2. **`Windows 8.1 / 10 32-bit` IA32 BIOS Mode (`\EFI\BOOT\BOOTIA32.EFI` + `\EFI\BOOT\drivers_ia32\ntfs.efi`):**
   - **Thunk-less cross-architecture 32-bit IA32 `quibble_ia32.efi`** (`PE32`, `Machine=0x14c`, compiled with `-target i686-w64-mingw32 -DQUIBBLE_32_TO_64`).
   - Runs 100% of UEFI Boot Services, 32-bit `ntfs.efi` decompression/reads, registry hive parsing, and 64-bit PE32+ image loading/relocation natively in 32-bit Protected Mode (zero 64->32 UEFI Boot Services thunks).
   - Uses explicit 8-byte `win_ptr<T>` and `WIN_LIST_ENTRY` (`src/win_target.h`, `src/win.h`, verified by ~600 `sizeof`/`offsetof` `static_assert`s on both x64 and i686 targets) to build bit-exact 64-bit Windows 10/11 `LOADER_PARAMETER_BLOCK`, `KPCR`/`KTSS64`/`GDT64`/`IDT64`, and 4-level `PML4` structures from 32-bit mode.
   - Stages an embedded 6 KB 64-bit UEFI Runtime Services module (`rt64`, `src/rt64_blob.h`, `src/thunkless32to64.cpp`) + NVRAM variable snapshot in `< 2 GiB` `EfiRuntimeServicesCode`/`Data`, calls 32-bit `ExitBootServices`, transitions directly from 32-bit Protected Mode to 64-bit Long Mode in `src/jump64.S` (`_quibble_enter_win64`), invokes `rt64->SetVirtualAddressMap`, and jumps straight into 64-bit `ntoskrnl.exe!KiSystemStartup`.

## Additional Alterations Made to Quibble (`quibble/src/`)

- **Architecture-Specific Driver Directories (`src/boot.cpp`):** `load_efi_drivers()` automatically loads from `drivers_x64\` (on x64) or `drivers_ia32\` (on IA32) with fallback to `drivers\`, walking multi-node `FILEPATH_DEVICE_PATH`s and skipping wrong-architecture `.efi` binaries (`EFI_UNSUPPORTED`) so both architectures coexist cleanly in `\EFI\BOOT\`.
- **Native USB / Windows-To-Go Enumeration & Boot Driver Promotion (`src/hw.cpp`, `src/boot.cpp`):** Enumerates removable-flagged USB drives, auto-discovers `SystemPath=auto\Windows`, and promotes `BootFlags` USB 3.0 storage drivers (`BootDriverFlags |= 0x14`: `USBXHCI`, `UCX01000`, `USBHUB3`, `USBSTOR`, `UASPSTOR`).
- **1 GB RAM Footprint & Tiny10 / Sysprep Fixes (`src/quibble.h`, `src/boot.cpp`, `src/misc.cpp`, `src/print.cpp`):** 4 MB FreeType pool (`FT_POOL_PAGES`), UEFI watchdog disable, optional `HardwareConfig\LastId`, stripped boot font fallbacks, freestanding 32-bit 64-bit division helpers (`__udivdi3`/`__divdi3`), and GOP physical framebuffer preservation (`block1->internal.unk5 = framebuffer`).

## Building Both Standalone Binaries on macOS

```bash
./bootstrap_deps.sh
python3 ./build_macos.py
```

Outputs:
- `quibble/build/quibble.efi` & `quibble/build/drivers/ntfs.efi` (64-bit `PE32+`)
- `quibble/build_ia32/quibble_ia32.efi` & `quibble/build_ia32/drivers/ntfs.efi` (32-bit `PE32` -> 64-bit Windows)

## Source Diffs Against Upstream Quibble Across All Three Builds

For a complete file-by-file diff breakdown and `git apply`-verified unified patches against upstream `maharmstone/quibble` (`7402412`) and `maharmstone/ntfs` (`57c61b6`) for each individual build configuration (**Chainloaded X64**, **Standalone X64 `BOOTX64.EFI`**, and **Thunk-Less `IA32 -> Win64` `BOOTIA32.EFI`**), see:
- **[`../QUIBBLE_DIFFS.md`](../QUIBBLE_DIFFS.md)** — Architectural & inline diff guide
- **[`./patches/`](./patches/)** — Incremental (`01` / `02` / `03` / `04a` / `04b`) and single-shot (`full-standalone-x64.patch`, `full-dual-mode-x64-and-ia32-to-win64.patch`) git patches
