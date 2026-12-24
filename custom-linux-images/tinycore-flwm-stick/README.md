# Tiny CorePure64 17.1 + FLWM + On-Demand QEMU/KVM for Intel Compute Stick (`STCK1A8LFC`)

Warning: Tiny Core is not for the weak, you may want to consider the debian build. I haven't tested much. 

An **ultra-minimal 64-bit Tiny Core Linux 17.1 (`Linux 6.18.35-tinycore64`) + `Xfbdev` + `FLWM` + On-Demand QEMU 11.1.2 / KVM** distribution custom-built for the 1st-Gen Bay Trail-T **Intel Compute Stick `STCK1A8LFC`** (`Intel Atom Z3735F`, `1 GB` DDR3L RAM, `8 GB` eMMC).

By rendering directly onto the UEFI GOP / Intel `i915` KMS framebuffer with **`Xfbdev` (`TinyX` / `KDrive`, ~`3.5 MiB` RSS)** and keeping heavy suites (**QEMU 11.1.2 + KVM**, **Dillo**, **Fluff**, **Wi-Fi**, **ALSA**) as **on-demand SquashFS extensions** stored on disk (`0 Bytes` of RAM used at boot), this build achieves **`51–80 MiB` `free -m` `used` (`856–885 MiB` `MemAvailable` out of `979 MiB`)** at a full graphical desktop while consuming only **`188 MiB`** of total disk space!

---

## Verified Memory & Disk Footprint (`1024 MiB` RAM Host)

| Metric | Value |
| :--- | :--- |
| **`free -m` `used` at Graphical FLWM Desktop** | **`51–80 MiB`** (`11.1 MiB` total user-space `AnonPages`) |
| **`MemAvailable` at Desktop (`+ zram` swap)** | **`856–885 MiB` available** (`+ ~222 MiB zram` compressed swap) |
| **Pure CLI Text Mode GRUB Entry (`text`)** | **~`35 MiB` used** (>900 MiB free for a single KVM guest) |
| **Total Disk Used (OS + Wi-Fi + Apps + Full QEMU 11.1.2)** | **`188 MiB`** (~`6.8 GiB` free when installed to the 8 GB eMMC!) |
| **Compressed Flashable Image (`.img.gz`)** | **`190 MiB`** |

---

## How It Works (Architecture Deep Dive)

```mermaid
flowchart LR
    BIOS32["32-bit IA32 UEFI BIOS\n(Windows Mode)"] --> GRUB32["BOOTIA32.EFI\n(i386-efi GRUB2)"]
    BIOS64["64-bit X64 UEFI BIOS\n(Ubuntu Mode)"] --> GRUB64["BOOTX64.EFI &\nEFI/ubuntu/shimx64.efi"]
    GRUB32 -->|"EFI Handover\n(CONFIG_EFI_MIXED=y)"| KERN["Linux 6.18.35-tinycore64\nintel_idle.max_cstate=1\ntransparent_hugepage=never (at boot)"]
    GRUB64 --> KERN
    KERN --> INITRD["Slimmed corepure64.gz\n+ Persistent ext4 /tce, /opt, /home"]
    INITRD --> DESK["OnBoot (51-80 MiB RAM)\nXfbdev + FLWM + aterm + wbar\n+ Custom r8723bs.ko.gz + i915 KMS"]
    INITRD -.->|"Lazy Loop-Mount on First Call\n+ Dynamic THP -> madvise"| QEMU["OnDemand (0 B Idle RAM)\nkvm-6.18.35 + computestick-qemu-11.1.2.tcz\n(Single SquashFS Mount, 99 Runtime Libs)"]
```

### 1. Out-of-Tree `RTL8723BS` Kernel Module Compilation (`r8723bs.ko.gz`)
Upstream Tiny CorePure64 17.1 (`6.18.35-tinycore64`) compiles its kernel with `# CONFIG_STAGING is not set`, which omits the Compute Stick's SDIO Wi-Fi driver (`drivers/staging/rtl8723bs`). During `./build.sh`:
1. The isolated builder VM unpacks `linux-6.18.35.tar.xz` alongside Tiny Core's exact `config-6.18.35-tinycore64`.
2. Enables `CONFIG_STAGING=y` and `CONFIG_RTL8723BS=m`, runs `make modules_prepare`, and compiles `r8723bs.ko.gz` with matching `vermagic`.
3. Bundles `r8723bs.ko.gz` + `rtlwifi/rtl8723bs_nic.bin` & `rtl8723bs_wowlan.bin` into a native Tiny Core SquashFS extension (`computestick-wifi-6.18.35-tinycore64.tcz`) that auto-probes when the SDIO card is present.

### 2. Slimmed `corepure64.gz` + Dynamic `THP` Switching (`never` at Boot -> `madvise` on VM Start)
- **Concatenated Initramfs Slimming:** Tiny Core's `corepure64.gz` consists of two back-to-back `newc` cpio archives (`rootfs64.gz` + `modules64.gz`). Step `[2/6]` of `build_tinycore_image.sh` unpacks both, strips enterprise/server drivers impossible on a Compute Stick (`infiniband`, `thunderbolt`, `hyperv`, `xen`, Fibre Channel `qla2xxx`/`lpfc`, `megaraid`, PCIe `drivers/net/ethernet` while keeping USB Ethernet), re-runs `depmod`, and repacks `corepure64.gz`.
- **Solving Tiny Core's In-RAM Rootfs THP Quirk:** Because Tiny Core's root filesystem (`/`) lives directly inside `initramfs` (`rootfs`/`Shmem`) and `6.18.35-tinycore64` defaults `shmem` THP allocations on when THP is enabled at boot, booting with `THP=always` or `THP=madvise` rounds small `initramfs` files into 2 MiB chunks (+35–45 MiB RAM). Instead, we boot with **`transparent_hugepage=never`** (keeping idle RAM down at **`51–80 MiB`**!), and `start-vm` / `qemu-lazy-wrap` dynamically flips `/sys/kernel/mm/transparent_hugepage/enabled` and `defrag` to **`madvise`** right before `qemu-system-x86_64` allocates guest memory — giving you **both** minimal host RAM *and* **2 MiB EPT huge pages** for your KVM guest!

### 3. Single-Mount Consolidated `computestick-qemu-11.1.2.tcz` + Lazy CLI Wrappers
- Upstream Tiny Core's `qemu.tcz` declares **134 transitive `.tcz` dependencies** (`159 MiB`), including 35 non-library bloat packages (`adwaita-icon-theme`, `shared-mime-info`'s slow `update-mime-database`, `icu74`, `librsvg`, `pulseaudio` daemon, `bluez` daemon) and 134 separate `/dev/loopN` mounts.
- During `./build.sh`, a Python ELF `DT_NEEDED` analyzer inspects `qemu-system-x86_64`, `qemu-img`, and `libEGL`/`libgallium`, selects the **exact 99 runtime shared-library `.tcz` packages**, strips heavy icon/MIME/daemon post-install triggers, and packs them into **one single SquashFS extension (`computestick-qemu-11.1.2.tcz`, `121 MiB`)** paired with `kvm-6.18.35-tinycore64.tcz`.
- At boot, `/opt/bootsync.sh` places lightweight lazy symlinks (`/usr/local/bin/qemu-system-x86_64`, `qemu-system-i386`, `qemu-img` -> `/opt/stick-bin/qemu-lazy-wrap`). QEMU uses **`0 Bytes` of RAM at boot**, and the first time you run `start-vm` or `qemu-system-x86_64` (even completely offline!), `qemu-lazy-wrap` mounts `kvm-6.18.35-tinycore64.tcz` + `computestick-qemu-11.1.2.tcz` in one shot, loads `kvm-intel` (`/dev/kvm`), flips `THP` to `madvise`, and launches your VM.

---

## Repository Layout

```text
tinycore-flwm-stick/
├── build.sh                     # Reproducible host image builder (macOS & Linux)
├── flash_tinycore_usb.sh        # Safe interactive USB flasher (macOS & Linux)
├── README.md                    # Architecture & usage documentation
└── payload/
    ├── build_tinycore_image.sh  # Runs inside QEMU builder VM (compiles r8723bs.ko, slims initrd, builds image)
    ├── start-vm                 # Smart 1 GB-aware QEMU/KVM VM launcher
    ├── qemu-lazy-wrap           # Transparent on-demand loader for qemu-system-x86_64 & qemu-img
    ├── install-to-emmc          # Clones running USB OS onto internal 8 GB eMMC (/dev/mmcblk0)
    ├── expand-rootfs            # Online-expands Partition 2 (ext4) to 100% of a USB SSD/flash drive
    ├── write-tc-grub-cfg        # Generates Dual-Arch GRUB2 config (Persistent, RAM-Only Cloud, Pure CLI)
    └── tc-welcome               # Live boot/RAM/storage dashboard shown in 'aterm' on startup
```

---

## Building the Image from Source (`macOS` or `Linux`)

### 1. Install Host Prerequisites
- **macOS (Homebrew):**
  ```bash
  brew install qemu cdrtools sevenzip python3
  ```
- **Ubuntu / Debian:**
  ```bash
  sudo apt update && sudo apt install -y qemu-system-x86 qemu-utils genisoimage p7zip-full python3 curl gzip
  ```

### 2. Run the Builder
```bash
cd tinycore-flwm-stick
./build.sh
```
`build.sh` downloads and checksum-verifies Tiny Core 17.x, `linux-6.18.35.tar.xz`, `rtl8723bs` firmware, and all `.tcz` packages against upstream `md5.db.gz`, compiles `r8723bs.ko.gz` and packs `computestick-qemu-11.1.2.tcz` inside an isolated QEMU VM, and outputs `tinycore-flwm-computestick-x86_64.img.gz` + `.sha256`.

---

## Flashing to a USB Drive (`macOS`, `Linux`, or `Windows`)

- **macOS or Linux:**
  ```bash
  sudo bash ./flash_tinycore_usb.sh
  ```
- **Windows:** Flash `tinycore-flwm-computestick-x86_64.img.gz` directly using **[BalenaEtcher](https://etcher.balena.io/)** or **[Rufus](https://rufus.ie/)**.

---

## Booting, Installing to eMMC, & Running Virtual Machines

1. Plug the USB drive into the Compute Stick, press **`F10`**, and select the USB drive (works in **both** `Windows 32-bit` and `Ubuntu 64-bit` BIOS modes).
2. Auto-logs in as **`tc`** (passwordless `sudo` enabled) into **`Xfbdev` + `FLWM`** with `wbar` at the bottom and `aterm` open. Right-click anywhere on the desktop for the `Applications` / `OnDemand` menu.

### Everyday Commands & Launching VMs
```sh
# Connect to Wi-Fi (loads wifi.tcz on demand & scans RTL8723BS)
connect-wifi

# Expand USB SSD partition to 100% online
sudo expand-rootfs

# Install Tiny Core + FLWM + QEMU onto internal 8 GB eMMC (~6.8 GiB remains free!)
sudo install-to-emmc

# Create a 4 GiB virtual disk & start a QEMU/KVM VM (auto-mounts QEMU on first use!)
start-vm --create ~/vm.qcow2 4G
start-vm ~/vm.qcow2 --cdrom ~/installer.iso --ram 640

# Or invoke qemu-system-x86_64 directly:
qemu-system-x86_64 -enable-kvm -cpu host -smp 2 -m 640M -display sdl -cdrom ~/guest.iso
```
