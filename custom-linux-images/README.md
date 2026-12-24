# Custom 64-bit Linux Builds for the 1 GB Intel Compute Stick (`STCK1A8LFC`)

Four reproducible, flash-and-boot **64-bit Linux** distributions engineered for the 1st-Gen Bay Trail-T **Intel Compute Stick `STCK1A8LFC`** (`Intel Atom Z3735F` 4-core Silvermont, `1 GB` DDR3L RAM, `8 GB` eMMC) — also compatible with the 2 GB `STCK1A32WFC` and other 32-bit-UEFI Bay Trail / Cherry Trail systems.

> **Recommended Image:** Start with **[`debian-fluxbox-stick`](./debian-fluxbox-stick/README.md)** (`Debian 13 Trixie + Fluxbox + Rofi + Tint2`) for everyday desktop use, 3D Mesa/Vulkan, Bluetooth controllers, HDMI audio, AppImages, and 32-bit Linux games. Use `alpine-slim-flwm-stick` or `tinycore-flwm-stick` if you want an ultra-low-RAM QEMU/KVM VM host.

Every build boots natively in **both** the Compute Stick's **`Windows 8.1 / 10 32-bit` (IA32 UEFI)** and **`Ubuntu 14.04 LTS 64-bit` (X64 UEFI)** BIOS modes, supports running off a USB drive/SSD or installing directly onto the internal 8 GB eMMC (`/dev/mmcblk0`), and includes `RTL8723BS` SDIO Wi-Fi + HDMI LPE Audio + Bay Trail C-state hang protection.

---

## Side-by-Side Comparison (`1024 MiB` RAM Benchmark)

| Feature / Metric | [`debian-fluxbox-stick`](./debian-fluxbox-stick/README.md) **(Recommended)** | [`tinycore-flwm-stick`](./tinycore-flwm-stick/README.md) | [`alpine-slim-flwm-stick`](./alpine-slim-flwm-stick/README.md) | [`alpine-flwm-stick`](./alpine-flwm-stick/README.md) |
| :--- | :---: | :---: | :---: | :---: |
| **Base OS & Kernel** | Debian 13 Trixie (`6.12` glibc) | Tiny CorePure64 17.1 (`6.18.35`) | Alpine 3.25 (`7.3-lts` musl) | Alpine 3.25 (`7.3-lts` musl) |
| **Display Server & WM** | 3D KMS `Xorg` + `Fluxbox` + `Rofi` + `Tint2` | `Xfbdev` (`TinyX`) + `FLWM` | 2D KMS `Xorg` + `FLWM` + `st` | 3D KMS `Xorg` + `FLWM` + `xterm` |
| **3D OpenGL (`Mesa crocus`)** | **Always enabled** (+ Vulkan & `i965` VA-API) | Software framebuffer | **On-demand toggle** (`enable-3d` / `disable-3d`) | Always enabled (+ VA-API) |
| **32-bit `i386` / Gaming / BT** | **`i386` multiarch + `MangoHud` + `BlueZ` + `fuse3`** | — | — | — |
| **Device / Network Stack** | `systemd-networkd` (auto wired DHCP) + `connect-wifi` + `connect-bt` | BusyBox + OnDemand `wifi.sh` | `mdevd` + `wired-hotplug` + `connect-wifi` | `eudev` + `dbus` + `NetworkManager` |
| **Idle `free -m` `used` at Desktop** | `~178 MiB` | **`51–80 MiB`** | **`109–113 MiB`** | `195–210 MiB` |
| **`MemAvailable` at Desktop** | `~680 MiB` (+ `256 MiB lz4 zram`) | **`856–885 MiB`** (+ `zram`) | **`705–708 MiB`** (+ `512 MiB zram`) | `684 MiB` (+ `512 MiB zram`) |
| **QEMU / KVM Packaging** | Not included *(desktop/gaming focus)* | OnDemand `computestick-qemu-11.1.2.tcz` (`0 B` boot RAM) | `qemu-system-x86_64` `11.1.4` + `ovmf` (`0 B` boot RAM) | `qemu-system-x86_64` `11.1.4` + `ovmf` (`0 B` boot RAM) |
| **THP Policy** | `transparent_hugepage=never` | Boot `never` -> `madvise` on VM start | `transparent_hugepage=madvise` (`0 kB` host bloat) | `transparent_hugepage=madvise` |
| **Best For** | **Recommended everyday desktop, Falkon, 32-bit/OpenGL games, & Bluetooth controllers** | Maximum free RAM (~`640–800 MiB`) for a single VM | Best balance: full `apk` distro, toggleable 3D, tiny idle RAM, native KVM host | Lightweight Alpine desktop with always-on 3D & `NetworkManager` |

---

## Shared Engineering Highlights

### 1. Dual-Arch UEFI (`32-bit IA32` + `64-bit X64`) Without Touching BIOS Settings
Intel's `STCK1A8LFC` BIOS switches between a pure 32-bit IA32 UEFI (`\EFI\BOOT\BOOTIA32.EFI`) in Windows mode and a 64-bit X64 UEFI (`\EFI\ubuntu\shimx64.efi` / `\EFI\BOOT\BOOTX64.EFI`) in Ubuntu mode. All four builds populate standalone GRUB2 EFI loaders at **all three paths** and rely on Linux's **Mixed-Mode EFI Handover Protocol (`CONFIG_EFI_MIXED=y`)** so 32-bit UEFI firmware boots the 64-bit Linux kernel directly.

### 2. Why `transparent_hugepage=madvise` Matters for QEMU/KVM on 1 GB RAM
- **`THP=always`** wastes `35–45 MiB` of host RAM rounding small user-space/tmpfs allocations into 2 MiB pages.
- **`THP=never`** saves that host RAM (ideal for `debian-fluxbox-stick`), *but* forces KVM guest memory onto `4 KiB` 2D EPT page tables.
- **`THP=madvise`** (`defrag=madvise`) keeps host processes on `4 KiB` pages while QEMU calls `madvise(..., MADV_HUGEPAGE)` on guest RAM for **2 MiB EPT huge pages**.

### 3. Reproducible Zero-Root Host Builders (`macOS` & `Linux`)
Every directory contains a self-contained `./build.sh` that runs on **macOS (Apple Silicon or Intel)** and **Linux (x86_64)** with **zero root privileges required on the build host**:
- Downloads and checksum-verifies upstream Debian / Alpine / Tiny Core / Linux kernel / firmware sources.
- Spins up an isolated QEMU builder VM to partition, format, install packages & dual-arch UEFI GRUB, zero free blocks, and scrub the FAT32 dirty flag.
- Outputs a ready-to-flash `.img.gz` + `.sha256` alongside a cross-platform `flash_*_usb.sh` script (and `flash_debian_usb.sh` automatically verifies the SHA-256 readback and expands the root filesystem to 100% of your USB SSD).

---

## Quick Build & Flash Commands

```bash
# Pick any of the four distributions:
#   1) cd debian-fluxbox-stick     (Recommended)
#   2) cd alpine-slim-flwm-stick
#   3) cd tinycore-flwm-stick
#   4) cd alpine-flwm-stick

./build.sh                       # Rebuilds the .img.gz reproducibly from upstream sources
sudo bash ./flash_*_usb.sh       # Safely flashes the .img.gz to an external USB stick or USB SSD
```

Once booted on the Compute Stick:
- **Install onto internal 8 GB eMMC (`/dev/mmcblk0`):** `sudo install-to-emmc` *(Debian / Tiny Core)* or `doas install-to-emmc` *(Alpine)*
- **Expand USB SSD partition to 100%:** `sudo expand-rootfs` *(Debian / Tiny Core)* or `doas expand-rootfs` *(Alpine)*
- **Create & boot a hardware-accelerated KVM VM *(Alpine / Tiny Core)*:**
  ```sh
  start-vm --create ~/vm.qcow2 4G
  start-vm ~/vm.qcow2 --cdrom ~/guest.iso --ram 512
  ```
