# Intel Compute Stick (`STCK1A8LFC`) — Bare-Metal UEFI, 32-to-64 Thunks, & VT-x Hypervisor Experiments

Low-level UEFI firmware shims, 32-to-64-bit cross-architecture Windows kernel loaders, and a from-scratch bare-metal Type-1 Intel VT-x + EPT hypervisor built and hardware-verified on the 1st-Gen **Intel Compute Stick (`STCK1A8LFC`)** (`Intel Atom Z3735F` Bay Trail-T quad-core Silvermont, `1 GB` DDR3L RAM, `8 GB` eMMC).

Out of the box, the `STCK1A8LFC` firmware locks out **both** modern 64-bit Windows and legacy 32-bit operating systems:
* Its **`Windows 8.1/10 32-bit` BIOS mode** runs pure 32-bit IA32 Class-3 UEFI (`BOOTIA32.EFI`) with no CSM ([CloverBootloader #509](https://github.com/CloverHackyColor/CloverBootloader/issues/509)).
* Its **`Ubuntu 14.04 64-bit` BIOS mode** runs 64-bit X64 UEFI (`BOOTX64.EFI`) with no CSM, no legacy `INT 10h`/`INT 13h`, and Linux-only PCI/ACPI strapping that breaks 64-bit Windows ACPI, PMIC, graphics, audio, and SDIO Wi-Fi.
* Its **`8 MiB` `1.8V` onboard SPI flash is hardware write-locked** (`BCR` `BLE`/`SMM_BWP`, `FLOCKDN`, RSA-2048 capsule checks, and Intel `TXE`), requiring physical teardown and an external `1.8V` hardware SPI clip to re-flash—see **[`COREBOOT_AND_LOCKED_SPI_FLASH.md`](./COREBOOT_AND_LOCKED_SPI_FLASH.md)** for our deep dive on the SPI locks, `coreboot`'s native Bay Trail DRAM initialization breakthrough, TianoCore EDK II's `Vlv2TbltDevicePkg`, and why we chose pure software UEFI/VT-x solutions instead.

This repository contains five complete project suites solving modern 64-bit Windows, legacy 32-bit Windows XP (via a 423 KB bare-metal UEFI VT-x hypervisor, a 19 MB 2D EFI-stub Micro-Linux + KVM appliance, and a hardware-3D-accelerated `qemu-3dfx` + Mesa `crocus` KMSDRM appliance with an `8 GB` internal eMMC installer), and ultra-low-RAM 64-bit Linux + KVM hosting on the `STCK1A8LFC`:

shoutout to https://www.youtube.com/watch?v=nUm3HTjwedM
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

### 3. [`compute-stick-linux-kvm-xp/`](./compute-stick-linux-kvm-xp/README.md) — `XpLinux`: 19 MB Unified EFI-Stub Micro-Linux + KVM Windows XP Appliance (+ Dual-Boot Selector)
Turns a single **Unified EFI-Stub Linux kernel (`\EFI\LINUX\XPLINUX.EFI`)** and a `0 MB`-tmpfs loop-mounted Stage-2 SquashFS (`xplinux.sqfs`) into an invisible hardware driver translation layer for **32-bit Windows XP SP3**—coexisting side-by-side on the same FAT32 USB drive with `XpVtx.efi` behind a freestanding **6.5 KB UEFI Dual-Boot Selector (`src/boot_chooser.c`)** (see **[`WINDOWS_XP_HYPERVISORS.md`](./WINDOWS_XP_HYPERVISORS.md)** for the full side-by-side architectural comparison):
* **Modern Bay Trail Silicon -> Inbox XP Hardware:** Bridges onboard `Realtek RTL8723BS` SDIO Wi-Fi (`\wifi.txt`) to XP's inbox `RTL8139` NIC, Intel Bay Trail `snd-hdmi-lpe-audio` (`48 kHz S32_LE`, `80ms/20ms` ALSA) to XP's inbox `AC'97` sound card, and XHCI USB to a live **`Ctrl+Alt+M`-switchable** `usb-tablet` / `PS/2` mouse.
* **`768 MB` XP Guest RAM on a `1 GB` Stick:** Combines `0 MB`-copy SquashFS + `768 MB zstd zram0` (`p=100`) + async `512 MB \xpswap.bin` (`p=10`) + KSM, rendered directly onto `/dev/fb0` by a custom **66 KB static C console (`src/xp_fb_viewer.c`)** with an instant `F10` local root shell (`tty2`) and Dropbear SSH.

```bash
# Build both 2D Windows XP hypervisor projects (XpVtx + XpLinux + Dual-Boot Selector):
./build_xp_projects.sh --docker   # or --local / --remote root@<linux-ip> / --efi-only
```

---

### 4. [`compute-stick-linux-kvm-xp-3d/`](./compute-stick-linux-kvm-xp-3d/README.md) — `XpLinux-3D`: Hardware 3D-Accelerated (`qemu-3dfx` + Mesa `crocus`) Windows XP SP3 Appliance & `8 GB` eMMC Installer
Upgrades `XpLinux` with **full Intel Gen7 hardware 3D & 2D acceleration** (OpenGL 1.x–4.2, 3Dfx Glide 1/2/3, 3D DirectX 7/8/9 via LGPL `WineD3D 1.8.7`, and 256-color 2D DirectDraw via patched `cnc-ddraw v7.1.0.0+xp3d`), **prebuilt Windows XP SP3 guest drivers in [`drivers_xp/`](./compute-stick-linux-kvm-xp-3d/drivers_xp/README.md)**, a complete engineering fix log in **[`3dfixes.md`](./compute-stick-linux-kvm-xp-3d/3dfixes.md)**, and a **one-click / boot-menu installer (`install-to-emmc`)** that installs the standalone appliance + `winxp.img` onto the Compute Stick's soldered **`8 GB` internal eMMC (`/dev/mmcblk0`)**:
* **Zero-X11 / Zero-Wayland `SDL2 KMSDRM` + Mesa `crocus` Pipeline:** Patches **QEMU `9.2.2`** with [`kjliew/qemu-3dfx`](https://github.com/kjliew/qemu-3dfx) (`mesapt` + `glidept`) switched to X11-free `mglcntx_sdlgl.c` + a custom pure-SDL2 **OpenGLide (`libglide2x.so`)** bridge (`src/openglide_sdl2_qemu.cpp`) + `libxp3d_kms_fix.so` + an automatic `xp3d_unfreeze.exe` guest watchdog, rendering 2D desktop and 3D games directly onto `/dev/dri/card0` (`i915` GBM/EGL) with live `Ctrl+Alt+M` USB-Tablet/PS/2 FPS mouselook toggling and `Ctrl+Alt+F12` Wi-Fi/Display/Mouse setup.
* **Prebuilt XP Guest Driver Suite ([`drivers_xp/`](./compute-stick-linux-kvm-xp-3d/drivers_xp/README.md)) & Deterministic USB/eMMC Dual-UEFI Boot:** Ships ready-to-use `opengl32.dll`, `xp3d_unfreeze.exe`, `glide*.dll`, `fxptl.sys`, `WineD3D 1.8.7`, patched `cnc-ddraw` (*StarCraft* briefing palette fix), and `.BAT` per-game installers (`python3 scripts/pack_xp_drivers_iso.py` packs `build/xp_3dfx_drivers.iso` in `<1s`), while `install-to-emmc` creates a `256 MiB` dual-arch (`BOOTX64.EFI` + `EFI/ubuntu/shimx64.efi` + `BOOTIA32.EFI`) FAT32 ESP and `~7.0 GiB` `exFAT` data volume with strict `PARTUUID`/`UUID` boot-device isolation between USB and `/dev/mmcblk0`.

```bash
cd compute-stick-linux-kvm-xp-3d
./build_all.sh                    # Supports --qemu-vm (zero-root macOS/Linux), --docker, --local, --remote
```

---

### 5. [`custom-linux-images/`](./custom-linux-images/README.md) — Ultra-Lightweight Dual-Arch UEFI (`IA32` + `X64`) 64-Bit Linux + FLWM + QEMU/KVM Distros
Three reproducible, zero-root image builders (`macOS` & `Linux`) tailored for the `1 GB` RAM Compute Stick—booting natively in **both** `Windows 32-bit` (`BOOTIA32.EFI` via `CONFIG_EFI_MIXED=y`) and `Ubuntu 64-bit` (`BOOTX64.EFI`) BIOS modes with `RTL8723BS` SDIO Wi-Fi, Bay Trail HDMI LPE Audio, `install-to-emmc`, `transparent_hugepage=madvise` 2 MiB EPT pages, and pre-configured `QEMU 11.1 + KVM` (`start-vm`):
* **[`debian-fluxbox-stick/`](./custom-linux-images/debian-fluxbox-stick/README.md) (Recommended):** Debian 13 (`Trixie`) + `Fluxbox` + `Rofi` + `Tint2` + 3D Mesa `crocus` + Vulkan + `i386` multiarch + `MangoHud` + `Falkon` + `Bluetooth` (`Xbox`/BLE) + `HDMI Audio` (`softvol`) — **`~178 MiB` idle RAM at desktop**.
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
