# Alpine-Slim 3.25 + FLWM + QEMU/KVM for Intel Compute Stick (`STCK1A8LFC`)

An **ultra-low-RAM 64-bit Alpine Linux 3.25 (`linux-lts`) + FLWM + QEMU/KVM** distribution engineered specifically for the 1st-Gen Bay Trail-T **Intel Compute Stick `STCK1A8LFC`** (`Intel Atom Z3735F`, `1 GB` DDR3L RAM, `8 GB` eMMC) — and compatible with the 2 GB `STCK1A32WFC` and other 32-bit-UEFI Bay Trail / Cherry Trail mini-PCs.

It boots a **64-bit Linux kernel + 64-bit KVM hypervisor** seamlessly from **both** the Compute Stick's **`Windows 8.1 / 10 32-bit`** UEFI BIOS mode and **`Ubuntu 14.04 LTS 64-bit`** UEFI BIOS mode, idles at **`~109–113 MiB` RAM** at a graphical X11 desktop (`14.5 MiB` total user-space `AnonPages`), lets you toggle Intel Gen7 3D Mesa OpenGL on or off on demand, and ships with **QEMU 11.1 + KVM + OVMF** ready to run hardware-accelerated virtual machines out of the box.

---

## Verified Memory & Disk Footprint (`1024 MiB` RAM Host)

| Metric | Standard Alpine + FLWM | **Alpine-Slim + FLWM + QEMU** |
| :--- | :---: | :---: |
| **`free -m` `used` at X11 Desktop** | `195–210 MiB` | **`109–113 MiB`** (`0 MiB` idle cost from QEMU) |
| **Total User-Space `AnonPages` (all processes)** | ~`98 MiB` | **`14.5 MiB` (`14,852 kB`)** |
| **Idle THP Bloat (`AnonHugePages`)** | `28–42 MiB` | **`0 kB` (`transparent_hugepage=madvise`)** |
| **`MemAvailable` (`+ zstd zram` swap)** | `684 MiB` (`+ 512 MiB`) | **`705–708 MiB` (`+ 512 MiB zstd zram`)** |
| **`initramfs-lts` Size** | `35 MiB` | **`7.0 MiB`** |
| **Installed Root Filesystem Used** | `842 MiB` | **`621 MiB`** (~`6.4 GiB` free on 8 GB eMMC for VM disks) |
| **Compressed Flashable Image (`.img.gz`)** | `492 MiB` | **`305 MiB`** |

---

## How It Works (Architecture Deep Dive)

```mermaid
flowchart LR
    BIOS32["32-bit IA32 UEFI BIOS\n(Windows 8.1/10 Mode)"] --> GRUB32["BOOTIA32.EFI\n(Standalone i386-efi GRUB2\non 200 MiB FAT32 ESP)"]
    BIOS64["64-bit X64 UEFI BIOS\n(Ubuntu 14.04 Mode)"] --> GRUB64["BOOTX64.EFI & EFI/ubuntu/shimx64.efi\n(Standalone x86_64-efi GRUB2\non 200 MiB FAT32 ESP)"]
    GRUB32 -->|"FAT32 ESP Direct Load +\nEFI Handover (CONFIG_EFI_MIXED=y)"| KERN["64-bit Linux 7.3-lts Kernel\nintel_idle.max_cstate=1\ntransparent_hugepage=madvise"]
    GRUB64 -->|"FAT32 ESP Direct RAM Preload\n(vmlinuz-legacy + initramfs-lts)"| KERN
    KERN --> HOST["Alpine-Slim User Space (14.5 MiB AnonPages)\nmdevd + libudev-zero | 2D KMS Xorg | FLWM + st"]
    KERN --> KVM["/dev/kvm (kvm_intel VT-x + 2 MiB EPT Huge Pages)\nQEMU 11.1.4 + SDL2/Curses UI + OVMF UEFI"]
```

### 1. Dual-Architecture 32-bit & 64-bit UEFI Boot (AMI Aptio Hardened)
The `STCK1A8LFC` BIOS (`FCBYT10H.86A`) contains two mutually exclusive 2015 AMI Aptio UEFI firmware modes:
- **`Windows 8.1 / 10 32-bit` mode:** Runs pure 32-bit IA32 UEFI firmware that only searches `\EFI\BOOT\BOOTIA32.EFI`.
- **`Ubuntu 14.04 LTS 64-bit` mode:** Searches `\EFI\ubuntu\shimx64.efi` / `\EFI\BOOT\BOOTX64.EFI`, where AMI Aptio's UEFI `BlockIo` + GRUB `2.16` `EFI_LOAD_FILE2_PROTOCOL` cross-partition `ext2.mod` callbacks can drop `initramfs-lts`.

During build, `provision_slim.sh` creates a **200 MiB FAT32 ESP (`ALPINE_EFI`)** so GRUB never reads `ext4` Partition 2 during firmware boot, and `flash_alpine_slim_usb.sh` automatically relocates the backup GPT header to the physical end of the USB stick after flashing:
- **64-bit UEFI (`BOOTX64.EFI` / `EFI/ubuntu/*`):** Boots `/boot/vmlinuz-legacy` (`MajorImageVersion=0` so GRUB sets `initrd_use_loadfile2=0`) + `/boot/initramfs-lts` directly from the FAT32 ESP via classic pre-`ExitBootServices` RAM preload — avoiding both AMI Aptio's broken `EFI_LOAD_FILE2_PROTOCOL` and GRUB-to-UKI `chainloader` hangs. A standalone `ukify` Unified Kernel Image (`\EFI\ALPINE\ALPINE64.EFI` with baked-in `.cmdline`) is also included as GRUB fallback entry #4 and for direct UEFI Shell boot.
- **32-bit UEFI (`BOOTIA32.EFI`):** Patches GRUB `2.16`'s `i386-efi/linux.mod` `PE32+` fallback `grub_errno` quirk and loads `/boot/vmlinuz-lts` + `/boot/initramfs-lts` directly from the FAT32 ESP via `CONFIG_EFI_MIXED=y`, transitioning the Atom `Z3735F` into 64-bit long mode cleanly.
- **Bay Trail EHCI USB & `r8723bs` Kernel Stability:** Passes `usbdelay=10` and explicit Bay Trail EHCI/xHCI/role-switch/UAS/SDHCI modules to Alpine's `nlplug-findfs` so slow USB 2.0 flash drives never time out, and binary-patches upstream staging `r8723bs.ko.gz` (`GetDeltaSwingTable_8723B`) so `RTW_CMD_THREAD` never dereferences a `NULL` `pForcedDataRate` pointer while Wi-Fi is idle.

### 2. Five Targeted RAM & Storage Optimizations
1. **Toggleable 2D / 3D Graphics (`enable-3d` / `disable-3d`):**
   - By default, `/etc/X11/xorg.conf.d/10-2d-slim.conf` disables the `glx` and `glamoregl` Xorg modules. `Xorg` still uses native Intel `i915` Kernel Mode Setting (`modesetting`) at full HDMI resolution, **without** `dlopen()`ing `libgallium` + `libLLVM` into RAM — saving **~65–80 MiB** at idle.
   - Running `doas enable-3d` removes that override (and installs `mesa-dri-gallium`, `mesa-va-gallium`, and `libva-intel-driver` if not already cached) to enable full **Intel HD Graphics Gen7 (`crocus`) OpenGL + VA-API** hardware video decoding. Running `doas disable-3d` switches right back to 2D Slim mode before launching a large VM.
2. **Zero Idle Network / IPC Daemons (`connect-wifi`):**
   - Drops `NetworkManager`, `dbus`, `polkit`, `ModemManager`, and `seatd` (`0 MiB` spent on background network/IPC daemons).
   - `/usr/local/bin/connect-wifi` drives the Compute Stick's SDIO `RTL8723BS` (`r8723bs`) on demand using `iw`, `wpa_supplicant`, and BusyBox `udhcpc` (with `--boot-enable` to auto-reconnect on boot and `--off` to tear down).
3. **`mdevd` + `libudev-zero` Instead of `eudev`:**
   - Replaces `udevd` (`eudev`) with skarnet's tiny `mdevd` (`52 KB`) paired with `libudev-zero` (`33 KB`), which satisfies `libudev.so.1` for `xorg-server` and `xf86-input-libinput` directly over kernel netlink uevents.
   - Unused `tty3`–`tty6` `getty` processes and `/tmp` `tmpfs` mounts are omitted so `Shmem` stays under `8 MiB`.
4. **Suckless `st` + `xfe` + `dillo`:**
   - Replaces `xterm` + GTK `pcmanfm` with Suckless Terminal `st` (`69 KB` binary, ~`2.5 MiB` RSS with anti-aliased `DejaVu Sans Mono`), while `xfe` (file manager) and `dillo` (FLTK web browser) sit on disk using `0 Bytes` of RAM until launched.
5. **KVM-Friendly `transparent_hugepage=madvise` + `7 MiB` Initramfs + `<100 KB` Targeted Firmware:**
   - **Why `THP=madvise` instead of `THP=never`:** Turning Transparent Huge Pages completely off (`never`) penalizes a KVM guest by **~5–15%** because the Atom `Z3735F` uses 2-dimensional EPT page tables (without 2 MiB huge pages, every EPT TLB miss walks an extra page-table level and Silvermont's small L2 DTLB covers 512x less guest memory). Setting **`transparent_hugepage=madvise`** (with `defrag=madvise`) keeps all host processes on `4 KiB` pages (**`0 kB` `AnonHugePages` at idle**, identical host RAM savings to `never`!) while **QEMU automatically calls `madvise(..., MADV_HUGEPAGE)`** on guest RAM so your VM still gets **2 MiB EPT huge pages** — and unlike static `hugetlbfs`, cold guest pages remain splittable and compressible into the `512 MiB` `zstd` `zram` swap.
   - **Targeted Firmware & Slim Initramfs:** Installing `linux-firmware-none` alongside `linux-lts` blocks Alpine's ~600 MiB firmware meta-package; Step `[3/8]` of `provision_slim.sh` extracts *only* the exact `STCK1A8LFC` blobs (`rtlwifi/rtl8723bs*`, `rtl_bt/rtl8723bs*`, and `rtl_nic/rtl8153*`, `<100 KB` total), and `/etc/mkinitfs/features.d/computestick.modules` trims `initramfs-lts` from `35 MiB` down to **`7.0 MiB`**.
   - **Bay Trail Stability:** `intel_idle.max_cstate=1` prevents Bay Trail `Z3735F` C6/C7 voltage-droop freezes; `snd_hdmi_lpe_audio` enables Bay Trail HDMI LPE audio; `axp20x_i2c` / `axp288_adc` bind the X-Powers `AXP288` PMIC.

---

## Repository Layout

```text
alpine-slim-flwm-stick/
├── build.sh                     # Reproducible host image builder (runs on macOS & Linux)
├── flash_alpine_slim_usb.sh     # Safe interactive USB flasher (runs on macOS & Linux)
├── README.md                    # Architecture & usage documentation
└── payload/                     # Scripts injected into the target Compute Stick OS
    ├── provision_slim.sh        # Runs inside isolated QEMU builder VM to assemble the disk image
    ├── start-vm                 # Smart 1 GB-aware QEMU/KVM launcher (auto RAM sizing, UEFI, IDE, VNC)
    ├── enable-3d                # Installs/toggles Intel Gen7 Mesa 3D OpenGL & 2D Slim Xorg modes
    ├── connect-wifi             # Daemon-free RTL8723BS Wi-Fi scanner & WPA2 connector
    ├── install-to-emmc          # Clones running USB OS onto internal 8 GB eMMC (/dev/mmcblk0)
    ├── expand-rootfs            # Online-expands Partition 2 (ext4) to 100% of a USB SSD/flash drive
    ├── write-grub-cfg           # Generates GRUB2 entries (THP=madvise, THP=never, Pure Console 'nox')
    ├── stick-welcome            # Live boot/RAM/THP/KVM dashboard displayed in 'st' on startup
    └── xinitrc                  # Minimal ~/.xinitrc launching 'st' + 'flwm' without dbus
```

---

## Building the Image from Source (`macOS` or `Linux`)

`build.sh` builds the entire `.img.gz` inside an isolated QEMU virtual machine — **no root privileges or loop mounts are required on your host machine**, and it runs identically on Apple Silicon Macs, Intel Macs, and x86_64 Linux (automatically using `/dev/kvm` on Linux when available).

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
cd alpine-slim-flwm-stick
./build.sh
```
`build.sh` automatically resolves the latest `alpine-virt` x86_64 ISO (verifying its upstream SHA-256) and 32-bit `grub-efi` package, runs `payload/provision_slim.sh` inside QEMU, scrubs the FAT32 volume dirty flag, and outputs `alpine-slim-flwm-computestick-x86_64.img.gz` + `.sha256`. *(Set `KEEP_WORK=1 ./build.sh` if you want to inspect the intermediate `work/` directory.)*

---

## Flashing to a USB Drive (`macOS`, `Linux`, or `Windows`)

- **macOS or Linux (Recommended — built-in external-drive safety checks):**
  ```bash
  sudo bash ./flash_alpine_slim_usb.sh
  ```
- **Windows:** Flash `alpine-slim-flwm-computestick-x86_64.img.gz` directly to a USB flash drive or USB SSD using **[BalenaEtcher](https://etcher.balena.io/)** or **[Rufus](https://rufus.ie/)** (in *DD Image* mode — both decompress `.img.gz` natively).

---

## Booting, Installing to eMMC, & Running Virtual Machines

1. Plug the USB drive into the Compute Stick, power on, press **`F10`**, and select the USB drive (works in **either** `Windows 32-bit` or `Ubuntu 64-bit` BIOS mode).
2. The system auto-logs into **`stick`** (password: `alpine`, passwordless `doas` enabled; `root` password: `alpine`) and starts **FLWM** with a live telemetry terminal (`st`). **Right-click anywhere on the empty desktop** to open the FLWM menu.

### Everyday Commands
| Task | Command (or FLWM Right-Click Menu Item) |
| :--- | :--- |
| **Scan & Connect Wi-Fi (`RTL8723BS`)** | `doas connect-wifi` *(persist across reboots: `doas connect-wifi --boot-enable`)* |
| **Enable 3D Mesa OpenGL (`crocus`)** | `doas enable-3d` *(then restart X with `pkill Xorg` or reboot)* |
| **Revert to 2D Ultra-Slim Mode** | `doas disable-3d` *(saves ~65–80 MiB RAM for VMs)* |
| **Expand USB SSD to 100% Capacity** | `doas expand-rootfs` |
| **Install OS onto Internal 8 GB eMMC** | `doas install-to-emmc` *(leaves ~6.4 GiB free on `/dev/mmcblk0`!)* |

### Launching QEMU/KVM Virtual Machines (`start-vm`)
```sh
# Check /dev/kvm VT-x status, THP EPT policy, and safe guest RAM recommendation
start-vm

# Create a 4 GiB thin-provisioned qcow2 virtual disk
start-vm --create ~/vm.qcow2 4G

# Install an OS from ISO onto ~/vm.qcow2 (opens an SDL2 window inside FLWM)
start-vm ~/vm.qcow2 --cdrom ~/installer.iso --ram 512

# Boot a legacy OS (Windows XP / Windows 7 / DOS) using IDE + Intel e1000 NIC
start-vm ~/winxp.qcow2 --ide --ram 512

# Boot a 64-bit UEFI guest using pre-installed OVMF firmware
start-vm ~/uefi-guest.iso --uefi --ram 512
```

> **Maximum Guest RAM Tip (~768 MiB on a 1 GB Compute Stick):** Reboot and select **`Alpine-Slim 3.25 (Pure Console Mode - Ideal Headless KVM Host)`** in the GRUB menu (`nox`). Without `Xorg`, the host uses only ~`45–55 MiB`, allowing you to run `start-vm ~/vm.qcow2 --ram 768 --headless` (or `--vnc :0` / `--ssh-port 2222`).
