# Debian 13 (Trixie) + Fluxbox + Rofi + Tint2 + 3D Mesa (Recommended Image)

![Debian Fluxbox on Intel Compute Stick STCK1A8LFC](./screenshot.jpg)

A lightweight, ready-to-use **Debian 13 (`Trixie`) 64-bit** desktop image engineered specifically for the 1st-Gen **Intel Compute Stick `STCK1A8LFC`** (`Atom Z3735F`, `1 GB` RAM, `8 GB` eMMC / USB SSD) — booting in **both** `Ubuntu 14.04 64-bit` and `Windows 32-bit` UEFI BIOS modes.

## Features
- **MX-Comfort Dark Desktop:** `Fluxbox` (top-right Minimize/Maximize/Close buttons), `Rofi` (`Super+Space` / `Alt+Space`), `Tint2` taskbar with **Start**, **Wi-Fi**, **Bluetooth**, **Sound**, **Calendar** (`gsimplecal`), and a live **CPU % | RAM % | SWP % | Avg Temp (°C)** monitor.
- **3D & Gaming Ready:** Intel Gen7 `crocus` Mesa 3D (`glx` + `glamoregl` + `i965-va-driver`), Vulkan (`mesa-vulkan-drivers` + `vulkan-tools`), **32-bit `i386` multiarch runtime** (for *Halo OpenCE*, 32-bit Linux games, etc.), **`MangoHud` (`x86_64` + `i386` + `kernel.perf_event_paranoid=0`)**, `fuse3` + `libfuse2t64` (AppImage support), and `zenity`.
- **Browser & Tools:** `Falkon`, `st` (`stterm` with `DejaVu Sans Mono` 12pt), `xfe`, `fastfetch`, `curl`, `unzip`, passwordless `sudo` (`stick` / `debian`), and `Dropbear` SSH.
- **Compute Stick Hardware:** `RTL8723BS` Wi-Fi (`sudo connect-wifi`), `RTL8723BS` Bluetooth (`sudo connect-bt`, configured for Xbox/BLE controllers), `Intel HDMI/DP LPE Audio` with ALSA `softvol` `Master` volume control, `systemd-networkd` auto wired DHCP, `systemd-timesyncd` NTP sync, `256 MiB` `lz4` `zram`, `expand-rootfs`, and `install-to-emmc`.
- **Automatic USB Flasher Expansion:** Flashing with `flash_debian_usb.sh` verifies the SHA-256 readback and automatically expands the `ext4` root partition to 100% of your USB SSD/drive.

## Build & Flash
```bash
cd custom-linux-images/debian-fluxbox-stick
./build.sh
sudo bash ./flash_debian_usb.sh
```
