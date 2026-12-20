# `XpLinux` — 15 MB Unified EFI-Stub Micro-Linux + KVM Windows XP Appliance (`1 GB` RAM Compute Stick)

This is essentially just a minimal Alpine Linux booted from an efi that boots right into Windows XP with qemu. >> Slop below

`XpLinux` (`XPLINUX.EFI` + `xplinux.sqfs`) turns a **15 MB Unified EFI-Stub Linux kernel** into an invisible, fast-booting **hardware driver translation appliance** that runs **32-bit Windows XP Professional SP3** at native Intel VT-x/KVM hardware speed—with **working onboard Bay Trail Wi-Fi, working HDMI audio, `768 MB` of guest RAM on a `1 GB` stick, USB-tablet & PS/2 mouse hot-switching, SSH, and an instant `F10` hypervisor shell**.

It also ships with a freestanding **6.5 KB UEFI Dual-Boot Selector (`BOOTX64.EFI`)** so it lives side-by-side on the exact same FAT32 USB drive as our from-scratch bare-metal UEFI hypervisor ([`../compute-stick-vtx-xp`](../compute-stick-vtx-xp/README.md)).

---

## Why Pair a 15 MB Micro-Linux EFI Stub with KVM?

Our pure bare-metal UEFI hypervisor (`XpVtx.efi`) boots Windows XP in `< 450 KB` of C/ASM with zero OS underneath—but UEFI Boot Services provide **no drivers** for the Intel Compute Stick's non-PCI hardware (its `Realtek RTL8723BS` SDIO Wi-Fi chip and Intel Bay Trail **LPE HDMI Audio** engine), and UEFI leaves you dependent on AMI Aptio's quirky SMM USB HID polling.

`XpLinux` solves all of those hardware gaps without bloating into a desktop Linux distro:
* **No GRUB, no systemd init, no X11, no Wayland, no PulseAudio/PipeWire.**
* UEFI executes `\EFI\LINUX\XPLINUX.EFI` directly.
* Linux takes ownership of the silicon via native kernel drivers (`xhci_hcd`, `r8723bs`, `axp20x-i2c`, `i915`, `snd-hdmi-lpe-audio`, `kvm-intel`) and immediately translates them into **1999-era hardware** (`RTL8139` PCI Ethernet, Intel `AC'97` PCI Audio, USB `UHCI` Tablet, `Bochs` VBE Display) that Windows XP SP3 supports out-of-the-box with zero third-party XP drivers!

---

## Architecture & Two-Stage Zero-RAM-Bloat Design

On a `1 GB` Compute Stick, Linux sees only **`903 MiB` of usable physical RAM** (the rest is carved out by Bay Trail's graphics stolen memory and UEFI runtime tables). If you pack QEMU, Wi-Fi firmware, kernel modules, and ALSA into a single `initramfs`, unpacking it into `tmpfs` eats ~`120 MiB` of unswappable RAM before Windows XP even starts.

Instead, `XpLinux` splits its runtime into two stages:

```mermaid
flowchart LR
    UEFI["64-Bit UEFI Firmware"] --> CHOOSER["\\EFI\\BOOT\\BOOTX64.EFI (6.5 KB Dual-Boot Selector)"]
    CHOOSER -->|"Option [1] (Default, 2s)"| UKI["\\EFI\\LINUX\\XPLINUX.EFI (19 MB Unified EFI-Stub Kernel + Stage-1 Initrd)"]
    CHOOSER -->|"Option [2]"| XPVTX["\\EFI\\XPVTX\\XpVtx.efi (423 KB Bare-Metal UEFI VT-x Hypervisor)"]

    subgraph LinuxHost["Stage 2 Micro-Linux Host (0 MB tmpfs Rootfs Copy!)"]
        SQFS["Loop-Mount \\EFI\\LINUX\\xplinux.sqfs (22 MB XZ+BCJ Read-Only off USB)"]
        MEM["Memory Multiplier: 768 MB zstd zram0 (p=100) + 512 MB \\xpswap.bin (p=10) + KSM"]
        WIFI["RTL8723BS SDIO Wi-Fi + wpa_supplicant + udhcpc (reads \\wifi.txt)"]
        AUD["Bay Trail i915 + snd-hdmi-lpe-audio (48 kHz S32_LE ALSA xpout)"]
        VIEW["xp_fb_viewer (66 KB Static C: /dev/fb0 Scaler + evdev + /dev/input/mice + QMP)"]
        SHELL["tty2 Root Shell (F10 / xp) + Dropbear SSH (:22)"]
    end

    subgraph Guest["QEMU/KVM Hardware-Accelerated Guest (-enable-kvm -m 768M)"]
        XP["32-Bit Windows XP SP3 (\\winxp.img)"]
        NIC["Inbox Realtek RTL8139 NIC"]
        AC97["Inbox Intel 82801AA AC'97 Audio"]
        TAB["USB Tablet / PS/2 Mouse (Live Ctrl+Alt+M Toggle)"]
    end

    UKI --> SQFS
    SQFS --> MEM
    WIFI <-->|"SLIRP NAT"| NIC
    AUD <-->|"80ms / 20ms ALSA"| AC97
    VIEW <-->|"Unix RFB + QMP Sockets"| XP
    TAB --> XP
```

### How `768 MB` of Windows XP RAM Fits Inside `903 MiB` Host RAM
1. **0 MB Rootfs Copy (`xplinux.sqfs`):** Stage 1 (`initrd_stage1.img`, ~4.3 MB `zstd -19` embedded inside `XPLINUX.EFI`) loads only USB/FAT/loop/SquashFS modules, mounts the FAT32 USB drive at `/mnt/usb`, loop-mounts `\EFI\LINUX\xplinux.sqfs` read-only at `/sqfs`, and symlinks `/usr`, `/lib/modules`, and `/lib/firmware` directly to `/sqfs`. Only demand-paged blocks stay in the kernel's reclaimable page cache.
2. **Tiered `zram` + Backing USB SSD Swap + KSM:**
   * **Tier 1 (`priority 100`):** `768 MiB` `zstd`-compressed `/dev/zram0` swap in RAM (`< 0.05s` setup; Windows XP zero/code/heap pages typically compress `3:1` to `4:1`).
   * **Tier 2 (`priority 10`):** Asynchronous `512 MiB` `\xpswap.bin` loop-swap file on the USB SSD (created automatically in the background so boot is never delayed).
   * **KSM (`Kernel Samepage Merging`):** Continuously merges identical `4 KiB` guest pages (`pages_to_scan=200`, `sleep_millisecs=50`), while QEMU runs with `oom_score_adj = -500`.

---

## Custom C Components Written for `XpLinux`

### 1. `src/xp_fb_viewer.c` (~66 KB Static `musl` Framebuffer & QMP Console)
Replaces the entire X11 / Wayland / SDL / GTK display stack (~`150+ MB` of libraries and RAM) with a single **66 KB static binary**:
* Connects to QEMU over **Unix-domain RFB (`/run/qemu_vnc.sock`)** and **QMP (`/run/qmp.sock`)** sockets.
* Renders directly into `mmap`'d `/dev/fb0` (`1920×1080` HDMI `efifb` / `i915drmfb`) with **4:3 aspect-ratio preservation** (precomputed X/Y lookup tables) and dirty-rectangle updates.
* Reads keyboard events from `/dev/input/event*` (auto-hotplugging up to 64 `evdev` devices without `EVIOCGRAB`) and pointer input from both absolute `EV_ABS` tablets and the kernel's universal `/dev/input/mice` (`ImPS/2`) multiplexer—supporting **live `Ctrl+Alt+M` hot-plug switching** between QEMU `usb-tablet` (absolute) and native `PS/2` (relative) mouse modes via QMP `device_add` / `device_del`!
* Renders a toggleable top status HUD (`F12`) displaying live KVM state, guest RAM, Wi-Fi SSID & IP address, active HDMI audio device, mouse mode, and hotkeys.

### 2. `src/boot_chooser.c` (~6.5 KB Freestanding UEFI Dual-Boot Selector)
Installed at `\EFI\BOOT\BOOTX64.EFI`. Presents a clean color UEFI boot menu with a **2-second auto-boot countdown**:
* **`[1]` Micro-Linux EFI-Stub + KVM Appliance (`\EFI\LINUX\XPLINUX.EFI`)** *(default)*
* **`[2]` `XpVtx` Bare-Metal UEFI VT-x Micro-Hypervisor (`\EFI\XPVTX\XpVtx.efi`)**

---

## Real-Hardware Engineering War Stories

### 1. Cracking Bay Trail LPE HDMI Audio (`snd-hdmi-lpe-audio` `EINVAL` & WMP Hang)
Getting Windows XP audio out of the Compute Stick's HDMI port uncovered two separate bugs:
* **Why Windows Media Player Hung:** Minimal initramfs images often omit `snd-timer.ko`. Without `/dev/snd/timer`, ALSA's default `dmix` plugin fails to open, leaving QEMU's `AC'97` DMA ring unclocked—causing Windows Media Player to freeze waiting for buffer completion interrupts! Fix: include `snd-timer`/`snd-hrtimer`, bypass `dmix` where possible, and automatically fall back to `-audiodev none,id=snd0` (virtual 48 kHz timer) if no monitor/DAC accepts PCM playback so WMP *never* stalls.
* **Why `snd-hdmi-lpe-audio` Rejected QEMU (`Failed to set buffer time to 92880: Invalid argument`):** Bay Trail does **not** use standard Intel HDA for HDMI audio; it uses the Atom **Low Power Engine (`snd-hdmi-lpe-audio.ko`)** attached to `i915`. Disassembling `had_pcm_open` revealed two strict hardware constraints:
  1. `SNDRV_PCM_HW_PARAM_PERIODS` must be an **exact integer** (`hw_constraint_integer`), and
  2. `BUFFER_BYTES` must be an exact **multiple of 64 bytes** (`hw_constraint_step`), with hardware format fixed to `S24_LE` / `S32_LE` (24-bit in 32-bit container).
  QEMU's built-in default `buffer-length` is `92,880 us` (`4,096` frames at `44.1 kHz`), which at `48 kHz` equals `4,458.24` frames (`35,665.92` bytes—neither an integer period count nor 64-byte aligned!). Pinning `/etc/asound.conf` (`xpout`) to `S32_LE @ 48000 Hz` and passing `out.buffer-length=80000,out.period-length=20000` gives **exact `4 × 960 = 3,840` frames (`30,720` bytes = `480 × 64` B)**—producing crystal-clear Windows XP startup chimes and music over HDMI!

### 2. Cutting Boot Time from ~25 Seconds to ~2 Seconds
Iterating through hundreds of `/sys/devices/.../modalias` files with individual `modprobe` spawns took ~16 seconds on the 1.33 GHz Atom CPU, and synchronous swapfile creation + Wi-Fi DHCP added another ~9 seconds. Batching coldplug into a single `find /sys/devices -name modalias -exec cat {} + | sort -u | xargs modprobe -a -q` invocation (~`0.15s`) and moving `\xpswap.bin` setup, `wpa_supplicant` + DHCP, and `dropbear` SSH into non-blocking background workers gets Linux straight into QEMU/KVM in ~2 seconds.

---

## Configuration (`\wifi.txt` on the FAT32 USB Root)

Edit `wifi.txt` at the root of the USB drive from any Mac, Windows, or Linux computer:

```ini
SSID=YourWiFiName
PSK=YourWiFiPassword
RAM_MB=768
MOUSE=tablet
SSH_PASS=xp
```

| Key | Default | Description |
| :--- | :---: | :--- |
| `SSID` | *(empty)* | 2.4 GHz Wi-Fi network name for onboard `RTL8723BS` (`wlan0`). Leave `PSK=` empty for open networks. |
| `PSK` | *(empty)* | WPA/WPA2 Wi-Fi password. (USB Ethernet dongles connect via DHCP automatically even without `SSID`). |
| `RAM_MB` | `768` | RAM allocated to Windows XP (`768` recommended on 1 GB stick with `zram` + `\xpswap.bin`; `384`–`512` for zero-swap). |
| `MOUSE` | `tablet` | `tablet` = QEMU `usb-tablet` absolute pointer (great for IP-KVMs); `ps2` = native relative PS/2 mouse. Toggle live anytime with **`Ctrl + Alt + M`**! |
| `SSH_PASS` | `xp` | Root password for Dropbear SSH (`ssh root@<stick-ip>`) and local console. |
| `SAFE_VIDEO` | `0` | Set to `1` to keep UEFI `efifb` and skip loading `i915` KMS (note: `i915` is required for HDMI LPE audio). |

### Runtime Hotkeys & Hypervisor Shell
| Hotkey / Command | Action |
| :---: | :--- |
| **`F10`** *(or `Ctrl + Alt + F2`)* | Switch instantly to the **local Linux Hypervisor Root Shell (`tty2`)**. Type **`xp`** (or press `Alt + F1`) to return to Windows XP! |
| **`Ctrl + Alt + M`** | Live-toggle mouse emulation between **`USB Tablet` (`M:Tab`)** and **`PS/2 Relative` (`M:PS2`)** via QMP hot-plug |
| **`F12`** | Show / hide the top `XpLinux` status HUD bar |
| **`F11`** | Send graceful ACPI Power Button shutdown to Windows XP, flush disk/swap, and power off |
| `ssh root@<IP>` | Remote SSH into the running hypervisor (password from `SSH_PASS=`, default `xp`; IP shown on `F12` HUD) |

---

## Repository Layout

```text
compute-stick-linux-kvm-xp/
├── Makefile                        # Portable Clang + LLD builder for 6.5 KB BOOTX64.EFI selector
├── build_all.sh                    # Multi-backend builder (--docker, --local, --remote, --efi-only)
├── copy_dualboot_to_usb.sh         # Installs XpLinux + XpVtx + BOOTX64.EFI + wifi.txt + winxp.img to USB
├── wifi.txt                        # Default USB root configuration template
├── include/
│   └── vga_font8x16.h              # 8x16 bitmap font rendered by xp_fb_viewer HUD
├── src/
│   ├── boot_chooser.c              # Freestanding 64-bit UEFI Dual-Boot Selector (\EFI\BOOT\BOOTX64.EFI)
│   └── xp_fb_viewer.c              # Static C /dev/fb0 + Unix RFB/QMP + evdev/mice console & scaler
├── scripts/
│   └── build_appliance_remote.sh   # Self-bootstrapping Alpine x86_64 builder for XPLINUX.EFI & xplinux.sqfs
└── tests/
    └── test_dualboot_ovmf_kvm.py   # End-to-end 1 GB RAM OVMF + KVM verifier (Option [1] XpLinux + Option [2] XpVtx)
```

---

## Building All Binaries from Source

`./build_all.sh` compiles **every binary** (`build/BOOTX64.EFI`, `build/xp_fb_viewer`, `build/XPLINUX.EFI`, and `build/xplinux.sqfs`) reproducibly from source + upstream Alpine `x86_64` packages—automatically bootstrapping the Alpine rootfs if needed:

### Option A: Build on macOS (Apple Silicon / Intel) or Linux via Docker / OrbStack *(Zero Root Required)*
```bash
cd compute-stick-linux-kvm-xp
./build_all.sh --docker
```

### Option B: Build Natively on an `x86_64` Linux Machine
```bash
cd compute-stick-linux-kvm-xp
sudo ./build_all.sh --local
```

### Option C: Build from macOS Using Any Remote `x86_64` Linux Box over SSH
```bash
cd compute-stick-linux-kvm-xp
./build_all.sh --remote root@<linux-ip>
```

### Option D: Rebuild Only the 6.5 KB UEFI Dual-Boot Selector (`BOOTX64.EFI`)
```bash
cd compute-stick-linux-kvm-xp
./build_all.sh --efi-only
```

### Automated End-to-End 1 GB RAM OVMF + KVM Verification (Before Flashing USB)
On any `x86_64` Linux KVM host (`sudo apt install qemu-system-x86 ovmf dosfstools mtools`), validate the entire dual-boot USB image (Option `[1]` `XpLinux` `80ms/20ms` ALSA probe + Dropbear SSH telemetry + `F11` shutdown, and Option `[2]` `XpVtx.efi` nested VT-x + XHCI HID + `\vtx_boot.log`):
```bash
python3 ./tests/test_dualboot_ovmf_kvm.py --auto-freedos
# Or with your full Windows XP SP3 image:
python3 ./tests/test_dualboot_ovmf_kvm.py --disk ../compute-stick-vtx-xp/usb_stage/winxp.img
```

---

## Flashing the Dual-Boot USB Drive

Once both [`../compute-stick-vtx-xp`](../compute-stick-vtx-xp/README.md) and `compute-stick-linux-kvm-xp` are built (or after running `../build_xp_projects.sh` from the parent folder), format a USB drive / USB SSD as **FAT32 (MBR)** named `XPVTX` and run:

```bash
./copy_dualboot_to_usb.sh /Volumes/XPVTX
```

This installs:
* `\EFI\BOOT\BOOTX64.EFI` — 6.5 KB Dual-Boot Selector (`[1]` `XpLinux`, `[2]` `XpVtx`)
* `\EFI\LINUX\XPLINUX.EFI` + `\EFI\LINUX\xplinux.sqfs` — Unified EFI-Stub Micro-Linux + KVM Appliance
* `\EFI\XPVTX\XpVtx.efi` — Pure Bare-Metal UEFI VT-x + EPT Micro-Hypervisor
* `\wifi.txt` — Plain-text Wi-Fi, RAM, Mouse, and SSH settings
* `\winxp.img` — Shared `2.5 GiB` 32-bit Windows XP SP3 disk image booted by **both** hypervisors!
