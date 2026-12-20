# Ultra-Lightweight 64-bit Linux + FLWM + QEMU/KVM Builds for the 1 GB Intel Compute Stick (`STCK1A8LFC`)

Three reproducible, flash-and-boot **64-bit Linux + FLWM + QEMU/KVM** distributions engineered for the 1st-Gen Bay Trail-T **Intel Compute Stick `STCK1A8LFC`** (`Intel Atom Z3735F` 4-core Silvermont w/ VT-x + EPT, `1 GB` DDR3L RAM, `8 GB` eMMC) — also compatible with the 2 GB `STCK1A32WFC` and other 32-bit-UEFI Bay Trail / Cherry Trail systems.

Every build boots natively in **both** the Compute Stick's **`Windows 8.1 / 10 32-bit` (IA32 UEFI)** and **`Ubuntu 14.04 LTS 64-bit` (X64 UEFI)** BIOS modes, supports running off a USB drive/SSD or installing directly onto the internal 8 GB eMMC (`/dev/mmcblk0`), includes full `RTL8723BS` SDIO Wi-Fi + HDMI LPE Audio + Bay Trail C-state hang protection, and comes pre-loaded with **QEMU 11.1 + KVM (`start-vm`)** to host hardware-accelerated virtual machines.

---

## Side-by-Side Comparison (`1024 MiB` RAM Benchmark)

| Feature / Metric | [`tinycore-flwm-stick`](./tinycore-flwm-stick/README.md) | [`alpine-slim-flwm-stick`](./alpine-slim-flwm-stick/README.md) | [`alpine-flwm-stick`](./alpine-flwm-stick/README.md) |
| :--- | :---: | :---: | :---: |
| **Base OS & Kernel** | Tiny CorePure64 17.1 (`6.18.35`) | Alpine 3.25 (`7.3-lts` musl) | Alpine 3.25 (`7.3-lts` musl) |
| **Display Server & WM** | `Xfbdev` (`TinyX`) + `FLWM` | 2D KMS `Xorg` + `FLWM` + `st` | 3D KMS `Xorg` + `FLWM` + `xterm` |
| **3D OpenGL (`Mesa crocus`)** | Software framebuffer | **On-demand toggle** (`enable-3d` / `disable-3d`) | Always enabled (+ VA-API) |
| **Device / Network Stack** | BusyBox + OnDemand `wifi.sh` | `mdevd` + `libudev-zero` + `connect-wifi` (0 daemons) | `eudev` + `dbus` + `NetworkManager` (`nmtui`) |
| **Idle `free -m` `used` at Desktop** | **`51–80 MiB`** | **`109–113 MiB`** | `195–210 MiB` |
| **User-Space `AnonPages` at Desktop** | **`11.1 MiB`** | **`14.5 MiB`** | ~`98 MiB` |
| **`MemAvailable` at Desktop** | **`856–885 MiB`** (+ `zram`) | **`705–708 MiB`** (+ `512 MiB zram`) | `684 MiB` (+ `512 MiB zram`) |
| **QEMU / KVM Packaging** | Consolidated single-mount OnDemand `computestick-qemu-11.1.2.tcz` (`0 B` boot RAM) | Pre-installed `qemu-system-x86_64` `11.1.4` + SDL2/Curses + `ovmf` (`0 B` boot RAM) | Pre-installed `qemu-system-x86_64` `11.1.4` + SDL2/Curses + `ovmf` (`0 B` boot RAM) |
| **2 MiB EPT Huge Pages (`THP`)** | Boot `never` -> flips to `madvise` on VM start | `transparent_hugepage=madvise` (`0 kB` host bloat) | `transparent_hugepage=madvise` |
| **Installed Disk Used / `.img.gz`** | **`188 MiB`** / **`190 MiB`** | **`621 MiB`** / **`305 MiB`** | `842 MiB` / `492 MiB` |
| **Best For** | Maximum free RAM (~`640–800 MiB`) for a single VM | Best balance: full `apk` distro, toggleable 3D, tiny idle RAM, native KVM host | Everyday lightweight desktop with always-on 3D OpenGL & `NetworkManager` |

---

## Shared Engineering Highlights

### 1. Dual-Arch UEFI (`32-bit IA32` + `64-bit X64`) Without Touching BIOS Settings
Intel's `STCK1A8LFC` BIOS switches between a pure 32-bit IA32 UEFI (`\EFI\BOOT\BOOTIA32.EFI`) in Windows mode and a 64-bit X64 UEFI (`\EFI\ubuntu\shimx64.efi` / `\EFI\BOOT\BOOTX64.EFI`) in Ubuntu mode. All three builds populate standalone GRUB2 EFI loaders at **all three paths** and rely on Linux's **Mixed-Mode EFI Handover Protocol (`CONFIG_EFI_MIXED=y`)** so 32-bit UEFI firmware boots the 64-bit Linux kernel + 64-bit `/dev/kvm` hypervisor directly.

### 2. Why `transparent_hugepage=madvise` Matters for QEMU/KVM on 1 GB RAM
- **`THP=always`** wastes `35–45 MiB` of host RAM rounding small user-space/tmpfs allocations into 2 MiB pages.
- **`THP=never`** saves that host RAM, *but* forces KVM guest memory onto `4 KiB` 2D EPT page tables — adding an extra page-walk level on EPT TLB misses and shrinking Silvermont's L2 DTLB coverage, costing **~5–15%** VM memory performance.
- **`THP=madvise`** (`defrag=madvise`) keeps every host process on `4 KiB` pages (**`0 kB` idle `AnonHugePages`**) while QEMU automatically calls `madvise(..., MADV_HUGEPAGE)` on guest RAM so your VM gets **2 MiB EPT huge pages** — and unlike static `hugetlbfs`, cold guest pages can still split and compress into `zram` swap under pressure.

### 3. Reproducible Zero-Root Host Builders (`macOS` & `Linux`)
Every directory contains a self-contained `./build.sh` that runs on **macOS (Apple Silicon or Intel)** and **Linux (x86_64)** with **zero root privileges required on the build host**:
- Downloads and checksum-verifies upstream Alpine / Tiny Core / Linux kernel / firmware sources.
- Spins up an isolated QEMU builder VM to partition, format, compile kernel modules (`r8723bs.ko.gz` on Tiny Core), install dual-arch UEFI GRUB, zero free blocks, and scrub the FAT32 dirty flag.
- Outputs a ready-to-flash `.img.gz` + `.sha256` alongside a cross-platform `flash_*_usb.sh` script (and works directly with BalenaEtcher / Rufus on Windows).

---

## Quick Build & Flash Commands

```bash
# Pick any of the three distributions:
#   1) cd alpine-slim-flwm-stick
#   2) cd tinycore-flwm-stick
#   3) cd alpine-flwm-stick

./build.sh                       # Rebuilds the .img.gz reproducibly from upstream sources
sudo bash ./flash_*_usb.sh       # Safely flashes the .img.gz to an external USB stick or USB SSD
```

Once booted on the Compute Stick:
- **Install onto internal 8 GB eMMC (`/dev/mmcblk0`):** `doas install-to-emmc` *(Alpine)* or `sudo install-to-emmc` *(Tiny Core)*
- **Expand USB SSD partition to 100%:** `doas expand-rootfs` *(Alpine)* or `sudo expand-rootfs` *(Tiny Core)*
- **Create & boot a hardware-accelerated KVM VM:**
  ```sh
  start-vm --create ~/vm.qcow2 4G
  start-vm ~/vm.qcow2 --cdrom ~/guest.iso --ram 512
  ```
