# Alpine Linux 3.25 (Full 3D + NetworkManager) + FLWM + QEMU/KVM for Intel Compute Stick (`STCK1A8LFC`)

Warning: Not tested.

A full-featured, lightweight **64-bit Alpine Linux 3.25 (`linux-lts`) + FLWM + Mesa 3D + NetworkManager + QEMU/KVM** distribution built for the 1st-Gen Bay Trail-T **Intel Compute Stick `STCK1A8LFC`** (`Intel Atom Z3735F`, `1 GB` DDR3L RAM, `8 GB` eMMC) — and compatible with the 2 GB `STCK1A32WFC` and other 32-bit/64-bit UEFI Bay Trail & Cherry Trail mini-PCs.

Unlike the stripped `alpine-slim-flwm-stick` and `tinycore-flwm-stick` variants, this edition keeps **always-on Intel HD Graphics Gen7 3D OpenGL (`Mesa crocus`) + VA-API hardware video decoding**, **`NetworkManager` (`nmtui` curses Wi-Fi UI)**, **Bluetooth (`bluez`)**, **`eudev`**, **`PCManFM`**, and **`xterm`**, while still idling around **`~195–210 MiB` (`free -m` `used`)** and bundling **QEMU 11.1.4 + KVM + OVMF** out of the box.

---

## How It Works (Architecture Overview)

```mermaid
flowchart LR
    BIOS32["32-bit IA32 UEFI BIOS\n(Windows 8.1/10 Mode)"] --> GRUB32["BOOTIA32.EFI\n(Standalone i386-efi GRUB2)"]
    BIOS64["64-bit X64 UEFI BIOS\n(Ubuntu 14.04 Mode)"] --> GRUB64["BOOTX64.EFI &\nEFI/ubuntu/shimx64.efi"]
    GRUB32 -->|"EFI Handover Protocol\n(CONFIG_EFI_MIXED=y)"| KERN["64-bit Linux 7.3-lts\nintel_idle.max_cstate=1 | i915.fastboot=1"]
    GRUB64 --> KERN
    KERN --> DESK["Full Hardware-Accelerated Xorg + FLWM\nMesa Crocus 3D OpenGL + VA-API\nNetworkManager (RTL8723BS) + BlueZ + ALSA"]
    KERN --> KVM["/dev/kvm (kvm_intel VT-x + THP=madvise)\nQEMU 11.1.4 + SDL2/Curses UI + OVMF UEFI"]
```

1. **Dual-Architecture UEFI (`BOOTIA32.EFI` + `BOOTX64.EFI` + `EFI/ubuntu/shimx64.efi`):**
   - Boots 64-bit Linux seamlessly whether the Compute Stick BIOS OS-Selection toggle is set to **`Windows 8.1 / 10 32-bit`** (`BOOTIA32.EFI` -> `CONFIG_EFI_MIXED=y` mixed-mode EFI handover) or **`Ubuntu 14.04 LTS 64-bit`** (`BOOTX64.EFI` / `EFI/ubuntu/shimx64.efi`).
2. **Complete `STCK1A8LFC` Bay Trail-T Hardware Support:**
   - **SoC C-State Stability:** `intel_idle.max_cstate=1` prevents Bay Trail `Z3735F` C6/C7 voltage-droop freezes.
   - **GPU & Video Decode:** `i915` KMS + `mesa-dri-gallium` (`crocus`) + `libva-intel-driver` / `mesa-va-gallium`.
   - **Wi-Fi & Bluetooth:** Realtek `RTL8723BS` SDIO Wi-Fi (`r8723bs` with `wifi.powersave = 2` for snappy SDIO responsiveness) + UART Bluetooth (`hci_uart` + `bluez`), managed via `NetworkManager` (`doas nmtui`).
   - **Audio & PMIC:** Intel Bay Trail HDMI LPE Display Audio (`snd_hdmi_lpe_audio` + `alsa-utils`) and X-Powers `AXP288` PMIC (`axp20x_i2c`, `axp288_adc`).
   - **eMMC Protection:** `512 MiB` `zstd` `zram` compressed in-RAM swap prevents swap wear on the soldered 8 GB eMMC (`/dev/mmcblk0`).
3. **Built-In QEMU 11.1.4 + KVM + OVMF (`THP=madvise`):**
   - `kvm_intel` loads automatically at boot, user `stick` is pre-added to the `kvm` group (`/dev/kvm` `0660`), and `/etc/local.d/kvm-tuning.start` sets `transparent_hugepage` + `defrag` to `madvise` so host apps stay on `4 KiB` pages while QEMU VMs receive **2 MiB EPT huge pages**.

---

## Repository Layout

```text
alpine-flwm-stick/
├── build.sh                     # Reproducible host image builder (macOS & Linux)
├── flash_alpine_usb.sh          # Safe interactive USB flasher (macOS & Linux)
├── README.md                    # Architecture & usage documentation
└── payload/
    ├── provision_target.sh      # Runs inside isolated QEMU builder VM to assemble the disk image
    ├── start-vm                 # Smart 1 GB-aware QEMU/KVM launcher (auto RAM sizing, UEFI, IDE, VNC)
    ├── install-to-emmc          # Clones running USB OS onto internal 8 GB eMMC (/dev/mmcblk0)
    ├── expand-rootfs            # Online-expands Partition 2 (ext4) to 100% of a USB SSD/flash drive
    ├── write-grub-cfg           # Generates Dual-Arch GRUB2 boot entries
    ├── stick-welcome            # Live boot/RAM/disk quick-start shown in 'xterm' on startup
    ├── xinitrc                  # Starts FLWM + initial quick-start terminal
    └── Xresources               # Dark theme & anti-aliased DejaVu Sans Mono config for xterm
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
cd alpine-flwm-stick
./build.sh
```
`build.sh` downloads and SHA-256-verifies the latest `alpine-virt` x86_64 ISO + 32-bit `grub-efi` package, runs `payload/provision_target.sh` inside an isolated QEMU VM (no root needed on your host), scrubs the FAT32 dirty flag, and writes `alpine-flwm-computestick-x86_64.img.gz` + `.sha256`.

---

## Flashing to a USB Drive (`macOS`, `Linux`, or `Windows`)

- **macOS or Linux:**
  ```bash
  sudo bash ./flash_alpine_usb.sh
  ```
- **Windows:** Flash `alpine-flwm-computestick-x86_64.img.gz` directly with **[BalenaEtcher](https://etcher.balena.io/)** or **[Rufus](https://rufus.ie/)**.

---

## Booting, Installing to eMMC, & Starting VMs

- **Default Credentials:** `stick` / `alpine` *(passwordless `doas` enabled; `root` password: `alpine`)*
- **Right-click anywhere on the desktop** (or press `Alt+Esc`) to open the **FLWM** application menu.
- **Connect Wi-Fi:** `doas nmtui` -> *Activate a connection*
- **Expand USB SSD to 100%:** `doas expand-rootfs`
- **Install onto internal 8 GB eMMC (`/dev/mmcblk0`):** `doas install-to-emmc` *(uses ~`842 MiB`, leaving ~`6.1 GiB` free)*
- **Create & Launch a QEMU/KVM Virtual Machine:**
  ```sh
  start-vm --create ~/vm.qcow2 4G
  start-vm ~/vm.qcow2 --cdrom ~/installer.iso --ram 512
  ```
