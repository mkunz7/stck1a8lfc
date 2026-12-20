# Intel Compute Stick (`STCK1A8LFC`) — Bare-Metal UEFI, 32-to-64 Thunks, & VT-x Hypervisor Experiments

Low-level UEFI firmware shims, 32-to-64-bit cross-architecture Windows kernel loaders, and a from-scratch bare-metal Type-1 Intel VT-x + EPT hypervisor built and hardware-verified on the 1st-Gen **Intel Compute Stick (`STCK1A8LFC`)** (`Intel Atom Z3735F` Bay Trail-T quad-core Silvermont, `1 GB` DDR3L RAM, `8 GB` eMMC).

Out of the box, the `STCK1A8LFC` firmware locks out **both** modern 64-bit Windows and legacy 32-bit operating systems:
* Its **`Windows 8.1/10 32-bit` BIOS mode** runs pure 32-bit IA32 Class-3 UEFI (`BOOTIA32.EFI`) with no CSM ([CloverBootloader #509](https://github.com/CloverHackyColor/CloverBootloader/issues/509)).
* Its **`Ubuntu 14.04 64-bit` BIOS mode** runs 64-bit X64 UEFI (`BOOTX64.EFI`) with no CSM, no legacy `INT 10h`/`INT 13h`, and Linux-only PCI/ACPI strapping that breaks 64-bit Windows ACPI, PMIC, graphics, audio, and SDIO Wi-Fi.

This repository contains three complete project suites solving modern 64-bit Windows, legacy 32-bit Windows XP, and ultra-low-RAM 64-bit Linux + KVM hosting on the `STCK1A8LFC`:

---

## Projects in This Repository

### 1. [`compute-stick-uefi/`](./compute-stick-uefi/README.md) — Booting 64-Bit Windows 10 & 11 on 32-Bit-Locked UEFI
Three distinct custom UEFI bootloaders—all booting 64-bit Windows 10 (`Tiny10 x64`) and Windows 11 with **full Intel HD Graphics acceleration, HDMI Audio, Bluetooth, and onboard Realtek `RTL8723BS` SDIO Wi-Fi**:
* **`BayTrailWin64Shim` (`~75 KB` `BOOTX64.EFI`):** Live Linux-to-Windows `HW_REDUCED_ACPI` transplant + `GNVS` relocation + AXP288 PMIC `_HRV` (`0x02 -> 0x03`) patcher for `Ubuntu 64-bit` BIOS mode.
* **[`EfiThunk32to64.efi`](./compute-stick-uefi/thunk32to64/README.md) (`~49 KB` `BOOTIA32.EFI`):** Universal **32-bit IA32 UEFI -> 64-bit X64 UEFI thunk** solving Clover #509 on *any* 32-bit Class-3 UEFI tablet/stick—featuring `ms_abi` <-> `cdecl` protocol bounce wrappers, live 256-vector `64 -> 32` hardware IRQ forwarding, and pure 64-bit post-`ExitBootServices` Runtime Services.
* **[`Standalone Dual-Mode & Thunk-Less 32->64 Quibble`](./compute-stick-uefi/quibble/README_BAYTRAIL_MODS.md):** Custom cross-bitness upgrade of Mark Harmstone's open-source C++20 Windows kernel loader that eliminates `bootmgfw.efi` and `winload.efi` entirely—reading NTFS, parsing registry hives, relocating 64-bit `PE32+` kernel/drivers, and building 64-bit `LOADER_PARAMETER_BLOCK` + `PML4` tables natively from 32-bit IA32 UEFI before jumping straight into 64-bit `ntoskrnl.exe!KiSystemStartup`.

```bash
cd compute-stick-uefi
./build_all.sh
```

---

### 2. [`compute-stick-vtx-xp/`](./compute-stick-vtx-xp/README.md) — `XpVtx.efi`: A 423 KB Bare-Metal UEFI Intel VT-x + EPT Hypervisor for 32-Bit Windows XP
A **zero-dependency, freestanding bare-metal 64-bit UEFI Type-1 micro-hypervisor** written from scratch in ~5,600 lines of C and x86\_64 assembly (`no Linux`, `no QEMU`, `no KVM`) that boots unmodified **32-bit Windows XP Professional SP3** directly on 64-bit-only CSM-less UEFI hardware:
* **Hardware Virtualization:** Intel VT-x (`VMXON`/`VMLAUNCH`/`VMRESUME`) + **Unrestricted Guest** + **4-Level Dynamic EPT** + **Hardware APIC `TPR_SHADOW` & `VIRTUALIZE_APIC_ACCESSES`**.
* **Custom Virtual 1997 PC Motherboard (`pc_chipset.c`, `vga_render.c`):** Intel `i440FX`/`PIIX3`/`PIIX4` PCI bus, ATA-6 PIO + scatter-gather PRDT Bus-Master DMA (`16 MiB` UEFI LRU disk cache), dual `8259A` PIC, `24-pin IOAPIC`, `Local APIC`, `8254` PIT, `MC146818` CMOS RTC Periodic Interrupt (`IRQ 8`), `3.58 MHz` ACPI `PM_TMR`, `i8042` PS/2 keyboard & mouse (with AMI SMM `CheckEvent` drain loop + 1 kHz pure-C cursor slew pump), 4-plane IBM VGA planar latch engine + x86 MMIO instruction decoder + Bochs VBE 32-bpp linear framebuffer composited at 4:3 onto `1920×1080` UEFI GOP, and embedded `SeaBIOS` + `SeaVGABIOS`.

```bash
cd compute-stick-vtx-xp
./build_all.sh
```

---

### 3. [`custom-linux-images/`](./custom-linux-images/README.md) — Ultra-Lightweight Dual-Arch UEFI (`IA32` + `X64`) 64-Bit Linux + FLWM + QEMU/KVM Distros
Three reproducible, zero-root image builders (`macOS` & `Linux`) tailored for the `1 GB` RAM Compute Stick—booting natively in **both** `Windows 32-bit` (`BOOTIA32.EFI` via `CONFIG_EFI_MIXED=y`) and `Ubuntu 64-bit` (`BOOTX64.EFI`) BIOS modes with `RTL8723BS` SDIO Wi-Fi, Bay Trail HDMI LPE Audio, `install-to-emmc`, `transparent_hugepage=madvise` 2 MiB EPT pages, and pre-configured `QEMU 11.1 + KVM` (`start-vm`):
* **[`tinycore-flwm-stick/`](./custom-linux-images/tinycore-flwm-stick/README.md):** Tiny CorePure64 17.1 (`Xfbdev` + `FLWM`) — **`51–80 MiB` idle RAM at desktop** (`856–885 MiB` free for VMs).
* **[`alpine-slim-flwm-stick/`](./custom-linux-images/alpine-slim-flwm-stick/README.md):** Alpine 3.25 (`mdevd` + `FLWM` + on-demand `enable-3d` / `disable-3d` OpenGL toggle) — **`109–113 MiB` idle RAM at desktop**.
* **[`alpine-flwm-stick/`](./custom-linux-images/alpine-flwm-stick/README.md):** Alpine 3.25 (`Xorg` + always-on 3D Mesa `crocus` + `NetworkManager`) — **`195–210 MiB` idle RAM at desktop**.

```bash
cd custom-linux-images/alpine-slim-flwm-stick   # or tinycore-flwm-stick / alpine-flwm-stick
./build.sh
```

---

## License

GPL-3.0 (see [`LICENSE`](./LICENSE)). Quibble modifications under `compute-stick-uefi/quibble/` retain upstream [Quibble](https://github.com/maharmstone/quibble) licensing (`compute-stick-uefi/quibble/LICENCE`).
