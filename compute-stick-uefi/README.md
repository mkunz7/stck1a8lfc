# Booting 64-Bit Windows 10 & 11 on a 32-Bit-Locked Bay Trail Intel Compute Stick (`STCK1A8LFC`)

The 1st-Gen **Intel Compute Stick (`STCK1A8LFC`)** pairs a 64-bit quad-core `Intel Atom Z3735F` (Bay Trail-T Silvermont, `1 GB` DDR3L RAM, `8 GB` eMMC) with firmware that locks you out of 64-bit Windows in **both** of its BIOS modes ([CloverBootloader #509](https://github.com/CloverHackyColor/CloverBootloader/issues/509)):
* **`Windows 8.1 / 10 32-Bit` BIOS Mode:** Exposes Windows-compatible `HW_REDUCED_ACPI` tables, LPSS I2C/DMA/PMIC, and SCC SDIO devices—but runs **32-bit IA32-only Class-3 UEFI (`BOOTIA32.EFI`)** with no Legacy CSM, refusing to load 64-bit `bootmgfw.efi` / `winload.efi`.
* **`Ubuntu 14.04 64-Bit` BIOS Mode:** Runs **64-bit X64 UEFI (`BOOTX64.EFI`)**—but leaves Bay Trail's LPSS/SCC silicon strapped in Linux PCI mode, omits Windows `HW_REDUCED_ACPI` (`FACP`, `DSDT`, `BCFG`), and reports `PMI1` (`INT33F4` AXP288 PMIC) with 32-bit `_HRV = 0x02` instead of 64-bit `_HRV = 0x03` (breaking `ntoskrnl.exe` ACPI boot, graphics, audio, and SDIO Wi-Fi power).

This repository implements **three complete, hardware-verified custom UEFI bootloaders**—each tackling the problem at a progressively deeper architectural level—and boots 64-bit Windows 10 (`Tiny10 x64`) and 64-bit Windows 11 with **full Intel HD Graphics acceleration, HDMI Audio, Bluetooth, and onboard Realtek `RTL8723BS` SDIO Wi-Fi**.

---

## Three Custom UEFI Architectures Compared

```mermaid
flowchart TD
    subgraph Mode64["BIOS Mode A: 'Ubuntu 14.04 64-Bit' (Native X64 UEFI)"]
        SHIM["1. BayTrailWin64Shim (75 KB BOOTX64.EFI)<br/>Swaps Linux->Windows ACPI + GNVS Relocation + _HRV=0x03"]
        QUIB64["3a. Standalone Quibble X64 (1.29 MB BOOTX64.EFI)<br/>Swaps ACPI + Loads ntoskrnl.exe Directly (No bootmgfw/winload!)"]
    end

    subgraph Mode32["BIOS Mode B: 'Windows 8.1/10 32-Bit' (Native IA32 UEFI — Solves Clover #509)"]
        THUNK["2. EfiThunk32to64.efi (45 KB BOOTIA32.EFI)<br/>64<->32 Boot Services + 256-Vector IRQ Trampoline + Pure-64 Runtime Services"]
        QUIB32["3b. Thunk-Less 32->64 Quibble (1.25 MB BOOTIA32.EFI)<br/>Reads NTFS & Builds 64-Bit LOADER_PARAMETER_BLOCK in 32-Bit Mode -> Long Mode Jump!"]
    end

    MSBOOT["Unmodified 64-Bit Microsoft bootmgfw.efi -> winload.efi"]
    NTOS["64-Bit Windows 10 / 11 Kernel (ntoskrnl.exe!KiSystemStartup)<br/>Full HD Graphics + HDMI Audio + AXP288 PMIC + RTL8723BS Wi-Fi"]

    SHIM --> MSBOOT
    THUNK --> MSBOOT
    MSBOOT --> NTOS
    QUIB64 --> NTOS
    QUIB32 --> NTOS
```

| Bootloader | Size | Target BIOS Mode | Uses MS `bootmgfw`/`winload`? | Works on Other 32-Bit UEFI Tablets? |
| :--- | :---: | :--- | :---: | :--- |
| **1. [`BayTrailWin64Shim`](./src/BayTrailWin64Shim.c)** | `~75 KB` | `Ubuntu 64-Bit` | Yes | `STCK1A8LFC` (`FCBYT10H` BIOS) |
| **2. [`EfiThunk32to64.efi`](./thunk32to64/README.md)** | `~45 KB` | `Windows 32-Bit` (`IA32`) | Yes (unmodified!) | **Yes — universal Clover #509 solution!** |
| **3. [`Standalone Dual-Mode Quibble`](./quibble/README_BAYTRAIL_MODS.md)** | `~1.25 MB` | **Both `32-Bit` & `64-Bit`!** | **No (replaces both!)** | **Yes (IA32->Win64 works universally)** |

---

## 1. `BayTrailWin64Shim` (`src/BayTrailWin64Shim.c`)
A freestanding 64-bit UEFI shim for the stick's `Ubuntu 14.04 64-bit` BIOS mode:
* **Live Linux-to-Windows ACPI Transplant:** Replaces the Linux-mode `FACP` and `DSDT` in `< 4 GiB` `EfiACPIReclaimMemory` with the stick's Windows-mode `HW_REDUCED_ACPI` tables (`src/win_acpi_blobs.h`), dynamically relocating the Windows `DSDT`'s `GNVS` (`Global NVS`) `OperationRegion` address to match the live 64-bit BIOS `GNVS` allocation and appending the missing `BCFG` table to `XSDT`/`RSDT`.
* **64-Bit AXP288 PMIC `_HRV` Patch (`0x02 -> 0x03`):** Intel's 32-bit BIOS hardcodes `PMI1` (`ACPI\VEN_INT&DEV_33F4`) Hardware Revision `_HRV = 0x02`, whereas signed 64-bit WHQL `pmic.inf` matches `ACPI\VEN_INT&DEV_33F4&REV_0003`. Without the PMIC driver binding, Windows never powers the SDIO voltage rail and the `RTL8723BS` Wi-Fi chip doesn't even enumerate on the bus! Patching `_HRV` to `0x03` brings up I2C -> PMIC -> SDIO -> Wi-Fi cleanly.
* Chainloads 64-bit `\EFI\Microsoft\Boot\bootmgfw.efi` with zero persistent RAM overhead.

---

## 2. `EfiThunk32to64.efi` (`thunk32to64/`) — Universal 45 KB `IA32 -> X64` UEFI Thunk
Solves [CloverBootloader #509](https://github.com/CloverHackyColor/CloverBootloader/issues/509) generically on **any** 32-bit Class-3 IA32 UEFI tablet or Compute Stick without needing an `Ubuntu 64-bit` BIOS toggle:
1. **32-Bit Entry & Long Mode Switch (`thunk32to64/src/entry32.c`, `switch32to64.S`):** Builds `0..64 GiB` 1:1 identity page tables (`2 MiB` pages), saves the 32-bit firmware's `CR0`/`CR3`/`CR4`/`EFER`/`GDTR`/`IDTR`, stages `core64.efi` and `rt64.efi` below `2 GiB`, and enters 64-bit Long Mode.
2. **Synthesized 64-Bit UEFI 2.70 Boot Services & Protocol Wrappers (`core64.c`, `trampoline64.S`):** Wraps 32-bit UEFI `BootServices`, `LoadedImage`, `DevicePath`, `BlockIo`, `DiskIo`, `SimpleFileSystem`/`EFI_FILE`, `GraphicsOutput`, and `SimpleTextIn`/`Ex`/`Out` across `ms_abi` (64-bit) <-> `cdecl` (32-bit) with `< 2 GiB` bounce buffers (safe even after `winload.efi` switches to high `0xFFFF...` virtual stacks!).
3. **Live 256-Vector `64 -> 32` Hardware Interrupt Forwarding:** Installs a 256-entry 64-bit `IDT` with `FXSAVE64`/`FXRSTOR64` trampolines that forward hardware timer/USB interrupts (`STI` inside `bootmgfw.efi` and `winload.efi`) down into the 32-bit UEFI firmware's `IDT` via a synthesized `iretl` frame and return seamlessly to 64-bit Long Mode.
4. **100% Pure 64-Bit Post-`ExitBootServices` Runtime Services (`rt64.c`):** Snapshots all 32-bit NVRAM variables into `EfiRuntimeServicesData`, handles `winload.efi`'s `SetVirtualAddressMap()` relocation into `0xFFFFF800...` kernel space, and serves `GetTime`/`SetTime` (CMOS), `GetVariable`/`GetNextVariableName`, and `ResetSystem` (`0xCF9` + ACPI `_S5_`) natively in 64-bit Long Mode without ever dropping out of paging inside `ntoskrnl.exe`.

See [`thunk32to64/README.md`](./thunk32to64/README.md) for full internal details.

---

## 3. Standalone Dual-Mode & Thunk-Less `32 -> 64` `Quibble` (`quibble/`)
Upgrades Mark Harmstone's open-source C++20 Windows kernel loader ([Quibble](https://github.com/maharmstone/quibble)) to eliminate `bootmgfw.efi`, `winload.efi`, `BayTrailWin64Shim`, and `EfiThunk32to64` altogether:
* **In `Windows 32-Bit` IA32 BIOS Mode (`BOOTIA32.EFI` / `quibble_ia32.efi`):** Runs **100% of UEFI Boot Services, `ntfs.efi` reads, registry hive parsing, and 64-bit `PE32+` kernel/driver relocation natively in 32-bit Protected Mode** (zero Boot Services thunks!). Uses explicit 8-byte `win_ptr<T>` / `WIN_LIST_ENTRY` templates (`quibble/src/win_target.h`, `win.h`, verified by ~600 `static_assert`s) to construct bit-exact 64-bit Windows 10/11 `LOADER_PARAMETER_BLOCK`, `KPCR`, `KTSS64`, and 4-level `PML4` tables from 32-bit C++, calls 32-bit `ExitBootServices()`, flips to 64-bit Long Mode in `quibble/src/jump64.S`, and jumps straight into **64-bit `ntoskrnl.exe!KiSystemStartup`**.
* **In `Ubuntu 64-Bit` X64 BIOS Mode (`BOOTX64.EFI` / `quibble.efi`):** Performs the Bay Trail Linux-to-Windows ACPI swap + `_HRV=0x03` fix directly inside `patch_baytrail_acpi_early()` (`quibble/src/hw.cpp`) before booting `ntoskrnl.exe`.
* Includes USB 3.0 Windows-To-Go boot driver promotion (`USBXHCI`, `UCX01000`, `USBHUB3`, `USBSTOR`, `UASPSTOR`) and 1 GB RAM FreeType pool optimizations.

See [`quibble/README_BAYTRAIL_MODS.md`](./quibble/README_BAYTRAIL_MODS.md) for full details, and see **[`QUIBBLE_DIFFS.md`](./QUIBBLE_DIFFS.md)** (plus `git apply`-ready patch sets in **[`quibble/patches/`](./quibble/patches/)**) for the exact source diffs against upstream `maharmstone/quibble` (`7402412`) and `maharmstone/ntfs` (`57c61b6`) broken down across all three Quibble builds (Chainloaded X64, Standalone X64 `BOOTX64.EFI`, and Thunk-Less `IA32 -> Win64` `BOOTIA32.EFI`).

---

## Building All Binaries from Source

### Prerequisites
* **macOS (Apple Silicon or Intel):**
  ```bash
  brew install llvm mingw-w64 python3 git
  ```
* **Linux (`x86_64` or `arm64`, Debian/Ubuntu):**
  ```bash
  sudo apt install clang lld mingw-w64-common python3 git make
  ```

### One-Command Build
```bash
cd compute-stick-uefi
./build_all.sh
```
This automatically fetches pinned FreeType/HarfBuzz headers if missing (`quibble/bootstrap_deps.sh`) and builds all 6 UEFI binaries:
* `EFI/BOOT/BOOTX64.EFI` (`BayTrailWin64Shim`)
* `thunk32to64/build/EfiThunk32to64.efi` (`thunk32to64/build/BOOTIA32.EFI`)
* `quibble_standalone_installer/payload/BOOTX64.EFI` + `drivers_x64/ntfs.efi` (64-bit Standalone Quibble)
* `quibble_standalone_installer/payload/BOOTIA32.EFI` + `drivers_ia32/ntfs.efi` (32-bit IA32 -> 64-bit Win10/11 Thunk-Less Quibble)

---

## Deploying to a 64-Bit Windows 10 / 11 USB SSD & Installing Bay Trail Drivers

0. **Build a Bootable 64-Bit Windows-To-Go USB Image (`Tiny10 x64` / `Windows 11 x64`):**
   * **Automated on macOS or Linux (zero Windows PC or host root needed):**
     ```bash
     ./build_windows_to_go_img.sh --iso ~/Downloads/"tiny10 23h1 x64.iso" --bootloader dual
     sudo bash ./flash_tiny10_usb.sh /dev/diskN build/wtg/tiny10_wtg.raw
     ```
   * See **[`WINDOWS_TO_GO_GUIDE.md`](./WINDOWS_TO_GO_GUIDE.md)** for full automated (`--bootloader dual|quibble|shim`) and Windows PC (`Rufus` / `diskpart` + `dism /Compact`) walkthroughs, plus why MBR (`0x0C` + `0x07`), stale backup-GPT wiping, `BootDriverFlags = 0x1c`, and an offline-configured `pagefile.sys` are critical on the `1 GB` stick.

1. **Or Install Dual-Mode Bootloader onto an Existing Windows-To-Go / ESP Partition:**
   * From macOS (with ESP mounted at `/Volumes/EFI`):
     ```bash
     ./install_quibble_standalone_macos.sh /Volumes/EFI
     ```
   * Or from inside running Windows on the Compute Stick: run [`quibble_standalone_installer/install_quibble_standalone.cmd`](./quibble_standalone_installer/install_quibble_standalone.cmd) as Administrator.
2. **Install 64-Bit Bay Trail-T WHQL Drivers (I2C, GPIO, MBI, AXP288 PMIC, TXE, Intel HD Graphics, HDMI Audio, RTL8723BS Wi-Fi & BT):**
   * The complete, pre-staged offline WHQL driver bundle is included directly in [`drivers_x64/`](./drivers_x64/).
   * See **[`drivers_x64/SOURCING.md`](./drivers_x64/SOURCING.md)** for the full bus-dependency diagram, why Intel never shipped 64-bit `STCK1A8LFC` drivers, the `AXP288` PMIC `_HRV` (`0x02 -> 0x03`) discovery, and exact hash-pinned Microsoft Update Catalog `.cab` / Intel Download Center `.zip` URLs (re-verifiable anytime via [`drivers_x64/fetch_drivers_x64.py`](./drivers_x64/fetch_drivers_x64.py)).
   * Copy `drivers_x64/` onto the stick and run [`drivers_x64/install_drivers.cmd`](./drivers_x64/install_drivers.cmd) as Administrator.
