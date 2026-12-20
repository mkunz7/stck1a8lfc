# Quibble Source Patches by Build Variant

Unified `git diff` patches against upstream **[`maharmstone/quibble`](https://github.com/maharmstone/quibble) @ `7402412`** and **[`maharmstone/ntfs`](https://github.com/maharmstone/ntfs) @ `57c61b6`**.  
See **[`../../QUIBBLE_DIFFS.md`](../../QUIBBLE_DIFFS.md)** for the complete architectural breakdown, diffstats, and inline code walkthroughs.

## Incremental Patch Series (`01` -> `02` -> `03`)

1. **[`01-chainloaded-x64-wtg-1gb-pmic.patch`](./01-chainloaded-x64-wtg-1gb-pmic.patch)** *(Build 1: Chainloaded 64-Bit X64 Quibble behind `BayTrailWin64Shim` or `EfiThunk32to64`)*
   - USB / Windows-To-Go removable disk enumeration, `SystemPath=auto\Windows`, USB 3.0 boot driver promotion (`BootDriverFlags |= 0x14`), Bay Trail `INT33F4` AXP288 PMIC `_HRV` (`0x02 -> 0x03`) DSDT fix, 1 GB RAM 4 MB FreeType pool, physical GOP framebuffer preservation, ISO C `memcpy`/`memmove` fixes, and Clang/LLD freestanding UEFI support.
2. **[`02-standalone-x64-baytrail-acpi-swap.patch`](./02-standalone-x64-baytrail-acpi-swap.patch)** *(Build 2 incremental on top of `01`: Standalone 64-Bit `BOOTX64.EFI`, no `BayTrailWin64Shim`)*
   - Embeds `STCK1A8LFC` Windows `HW_REDUCED_ACPI` `FACP`, `BCFG`, and `DSDT` (`src/win_acpi_blobs.h`) + `patch_baytrail_acpi_early()` gated on `INTEL ` / `FCBYT10H` with live `GNVS` relocation, UEFI watchdog disable, and `drivers_x64` / `drivers_ia32` multi-node device-path driver loading.
3. **[`03-thunkless-ia32-to-win64.patch`](./03-thunkless-ia32-to-win64.patch)** *(Build 3 incremental on top of `01 + 02`: Thunk-Less `32-Bit IA32 -> 64-Bit Win64` `BOOTIA32.EFI`, no `EfiThunk32to64`)*
   - Cross-bitness 8-byte `win_ptr<T>` & 16-byte `WIN_LIST_ENTRY` (`src/win_target.h`, `src/win.h` 511 fields + ~600 `static_assert`s), embedded 6 KB 64-bit `rt64` Runtime Services + NVRAM snapshot (`src/rt64_blob.h`, `src/thunkless32to64.{h,cpp}`), direct post-`ExitBootServices` Protected Mode -> Long Mode -> `KiSystemStartup` assembly transition (`src/jump64.S`), and 32-bit freestanding `__udivdi3`/`__divdi3` helpers.

## `ntfs-efi` Submodule Patches (against `maharmstone/ntfs` @ `57c61b6`)

- **[`04a-ntfs-x64-clang-efiapi.patch`](./04a-ntfs-x64-clang-efiapi.patch)** — For 64-bit `ntfs.efi` (Build 1 & Build 2): missing `EFIAPI` (`ms_abi`) annotations on `drv_supported` and `get_driver_name` + freestanding `__libcpp_verbose_abort`.
- **[`04b-ntfs-dual-arch-x64-and-ia32.patch`](./04b-ntfs-dual-arch-x64-and-ia32.patch)** — For both 64-bit `drivers_x64/ntfs.efi` and 32-bit `drivers_ia32/ntfs.efi` (Build 3): adds `#ifdef __i386__` freestanding 64-bit division helpers (`__udivdi3`, `__umoddi3`, `__divdi3`, `__moddi3`).

## Single-Shot All-In-One Patches (against `maharmstone/quibble` @ `7402412`)

- **[`full-standalone-x64.patch`](./full-standalone-x64.patch)** — Combines `01 + 02` into one `git apply` for Standalone 64-Bit `BOOTX64.EFI`.
- **[`full-dual-mode-x64-and-ia32-to-win64.patch`](./full-dual-mode-x64-and-ia32-to-win64.patch)** — Combines `01 + 02 + 03` into one `git apply` matching [`quibble/src/`](../src/) byte-for-byte.
