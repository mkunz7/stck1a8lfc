# Building a 64-Bit Windows 10 (`Tiny10 x64`) or Windows 11 Windows-To-Go USB Drive for the `STCK1A8LFC`

Because the 1st-Gen **Intel Compute Stick (`STCK1A8LFC`)** only has `1 GB` of RAM and `8 GB` of internal eMMC, running 64-bit Windows 10 (`Tiny10 23H1 x64` recommended) or lightweight 64-bit Windows 11 as a **Windows-To-Go** install on a fast USB 3.0 SSD (or USB flash drive) gives you plenty of disk space, a fast swap pagefile, and zero risk to the onboard eMMC.

You can build the complete dual-mode (`32-bit IA32` + `64-bit X64` UEFI) Windows-To-Go USB image either:
* **Option A (Automated on macOS or Linux — Zero Windows PC & Zero Host Root):** via [`build_windows_to_go_img.sh`](./build_windows_to_go_img.sh)
* **Option B (Directly on a Windows 10/11 PC):** via `diskpart` + `dism /Compact` + `bcdboot` (or Rufus) + our bootloader & driver bundle.

---

## Option A: Automated Zero-Root Builder (`macOS` & `Linux`)

[`build_windows_to_go_img.sh`](./build_windows_to_go_img.sh) automates the exact two-stage QEMU pipeline used to build our hardware-verified `Tiny10 x64` and `Windows 11 x64` images on Apple Silicon macOS and Linux:

```mermaid
flowchart LR
    ISO["64-Bit Windows 10 / Tiny10 / Win11 ISO"] --> S1["Stage 1: Alpine Linux VM (HVF / KVM)<br/>1. MBR Partition (260 MB 0x0C FAT32 + 0x07 NTFS)<br/>2. wimlib-imagex apply --compact=lzx<br/>3. Pre-stage C:\\drivers_x64"]
    S1 --> S2["Stage 2: Headless WinPE x86_64 + OVMF<br/>1. Microsoft bcdboot W:\\Windows /s S: /f UEFI<br/>2. Offline SYSTEM Hive: USB BootStart + 2 GB Pagefile<br/>3. Install Dual-Mode BOOTX64.EFI + BOOTIA32.EFI"]
    S2 --> RAW["Bootable 12 GiB .raw Image<br/>(Flash to any 16 GB+ USB / 240 GB SSD)"]
```

### 1. Install Host Build Tools
* **macOS (Homebrew, Apple Silicon or Intel):**
  ```bash
  brew install qemu wimlib sevenzip python3 llvm mingw-w64
  ```
* **Linux (`x86_64`, Debian/Ubuntu):**
  ```bash
  sudo apt install qemu-system-x86 ovmf wimtools p7zip-full mtools dosfstools python3 clang lld mingw-w64-common
  ```

### 2. Build the `.raw` Windows-To-Go Image
```bash
cd compute-stick-uefi

# Recommended: Tiny10 23H1 x64 ISO with Dual-Mode Bootloaders
#   - \EFI\BOOT\BOOTX64.EFI  = BayTrailWin64Shim (Ubuntu 14.04 64-bit BIOS mode)
#   - \EFI\BOOT\BOOTIA32.EFI = EfiThunk32to64.efi (Windows 8.1/10 32-bit BIOS mode)
./build_windows_to_go_img.sh \
    --iso ~/Downloads/"tiny10 23h1 x64.iso" \
    --out build/wtg/tiny10_wtg.raw \
    --size-gb 12 \
    --index 1 \
    --bootloader dual
```

Want to use **Standalone Dual-Mode `Quibble`** (zero `bootmgfw.efi` / `winload.efi`, thunk-less `32 -> 64` direct kernel boot) instead? Pass `--bootloader quibble`:
```bash
./build_windows_to_go_img.sh \
    --iso ~/Downloads/"tiny10 23h1 x64.iso" \
    --out build/wtg/tiny10_quibble_wtg.raw \
    --bootloader quibble
```

### 3. Flash Safely to a USB SSD or USB Stick
* **On macOS:**
  ```bash
  sudo bash ./flash_tiny10_usb.sh /dev/diskN build/wtg/tiny10_wtg.raw
  ```
  *(Automatically verifies `/dev/diskN` is an external USB drive, wipes any stale backup GPT headers at the end of the disk, writes at `bs=16m` via `/dev/rdiskN`, and ejects cleanly.)*
* **On Linux:**
  ```bash
  sudo wipefs -a /dev/sdX
  sudo dd if=build/wtg/tiny10_wtg.raw of=/dev/sdX bs=16M status=progress conv=fsync
  ```

---

## Option B: Building Directly on a Windows 10 / 11 PC

If you already have a Windows 10/11 PC, you don't need QEMU at all:

### Fast GUI Route (`Rufus`)
1. Open **[Rufus](https://rufus.ie/)**, select your `Tiny10 x64` (or Windows 10/11 x64) ISO, and choose **`Windows To Go`** under *Image option*.
2. **CRITICAL:** Set *Partition scheme* to **`MBR`** (or if Rufus forces GPT, use the `diskpart` + `dism` commands below so the stick uses MBR `0x0C` FAT32 + `0x07` NTFS).
3. Once Rufus finishes:
   * Copy [`drivers_x64/`](./drivers_x64/) onto the NTFS Windows partition (`W:\drivers_x64`).
   * Copy `EFI/BOOT/BOOTX64.EFI` (`BayTrailWin64Shim`) and `thunk32to64/build/BOOTIA32.EFI` (`EfiThunk32to64`) onto the `FAT32` EFI System Partition's `\EFI\BOOT\` folder (or copy [`quibble_standalone_installer/`](./quibble_standalone_installer/) and run `install_quibble_standalone.cmd`).

### Pure CLI Route (Administrator `cmd.exe` on Windows 10/11)
Mount your 64-bit Windows ISO (suppose it mounts at `D:\` with `D:\sources\install.esd` or `install.wim`), identify your USB SSD disk number (`diskpart` -> `list disk`), and run:

```bat
:: 1. Partition USB SSD (replace <DISK_NUM> with your external USB disk number!)
diskpart
  select disk <DISK_NUM>
  clean
  convert mbr
  create partition primary size=260
  format quick fs=fat32 label="TINY10EFI"
  active
  assign letter=S
  create partition primary
  format quick fs=ntfs label="WindowsWTG"
  assign letter=W
  exit

:: 2. Apply 64-bit Windows with LZX CompactOS compression
dism /Apply-Image /ImageFile:D:\sources\install.esd /Index:1 /ApplyDir:W:\ /Compact

:: 3. Generate UEFI BCD store on S:
bcdboot W:\Windows /s S: /f UEFI
bcdedit /store S:\EFI\Microsoft\Boot\BCD /set {default} bootmenupolicy Legacy

:: 4. Enable USB 3.0 BootStart, Windows-To-Go mode, and 1-2 GB pagefile for 1 GB RAM!
reg load HKLM\OFFSYS W:\Windows\System32\config\SYSTEM
reg add "HKLM\OFFSYS\ControlSet001\Control" /v BootDriverFlags /t REG_DWORD /d 0x1c /f
reg add "HKLM\OFFSYS\ControlSet001\Control" /v PortableOperatingSystem /t REG_DWORD /d 1 /f
reg add "HKLM\OFFSYS\ControlSet001\Control\Power" /v HibernateEnabled /t REG_DWORD /d 0 /f
reg add "HKLM\OFFSYS\ControlSet001\Control\Session Manager\Memory Management" /v PagingFiles /t REG_MULTI_SZ /d "c:\pagefile.sys 1024 2048" /f
for %S in (USBXHCI UCX01000 USBHUB3 usbehci usbhub USBSTOR uaspstor) do reg add "HKLM\OFFSYS\ControlSet001\Services\%S" /v Start /t REG_DWORD /d 0 /f
reg unload HKLM\OFFSYS

:: 5. Install Dual-Mode Custom UEFI Bootloaders & Offline Bay Trail x64 Drivers
copy /Y S:\EFI\Microsoft\Boot\bootmgfw.efi S:\EFI\Microsoft\Boot\bootmgfw_x64.efi
copy /Y EFI\BOOT\BOOTX64.EFI S:\EFI\BOOT\BOOTX64.EFI
copy /Y thunk32to64\build\BOOTIA32.EFI S:\EFI\BOOT\BOOTIA32.EFI
xcopy /E /I /Y drivers_x64 W:\drivers_x64
```

---

## First Boot & Post-Install Checklist on the Compute Stick

1. Plug your USB SSD into the Compute Stick (use a powered USB hub if your SSD draws `> 500 mA`), power on, press **`F10`**, and select your USB drive (works in **either** `Ubuntu 14.04 64-bit` or `Windows 8.1/10 32-bit` BIOS mode!).
2. Windows will run hardware detection (*"Getting devices ready"*), reboot once (press `F10` and pick the USB SSD again), complete OOBE keyboard/account setup, and land on the 64-bit Desktop.
3. Open `C:\drivers_x64` and double-click:
   * **[`install_drivers.cmd`](./drivers_x64/install_drivers.cmd)** — Installs all 12 WHQL-signed 64-bit Bay Trail drivers (I2C, GPIO, VirtGPIO, UART, MBI, `AXP288` PMIC, TXE, Intel HD Graphics Gen7, HDMI Display Audio, SST Audio, and Realtek `RTL8723BS` Wi-Fi + Bluetooth) and prompts for one reboot.
   * **[`expand_c_drive_to_full_ssd.cmd`](./drivers_x64/expand_c_drive_to_full_ssd.cmd)** — Expands `C:` from the initial `12 GiB` image size across 100% of your USB SSD (`200+ GB`, etc.) live via `diskpart extend`.

---

## Four Hard-Won Hardware Traps (Why Every Step Above Matters)

1. **Why MBR (`0x0C` FAT32 + `0x07` NTFS) Beats GPT on `STCK1A8LFC` (+ The Stale Backup-GPT Trap):**
   * Several Bay Trail AMI UEFI builds (and Windows removable-media checks) fail to list multi-partition GPT USB flash drives in the `F10` Boot Menu, whereas **MBR with an active `260 MiB` `0x0C` FAT32 ESP + `0x07` NTFS** is universally recognized by both 32-bit and 64-bit UEFI `SimpleFileSystem`.
   * **Trap:** If your `240 GB` USB SSD previously had a GPT partition table and you `dd` a `12 GiB` MBR `.raw` image onto `/dev/rdiskN`, `dd` overwrites LBA `0` **but leaves the old Backup GPT header sitting at the very last 33 sectors of the `240 GB` drive!** Both UEFI firmware and Windows 11 see that orphaned backup GPT, declare the partition table corrupt, and hide the drive. `flash_tiny10_usb.sh` (`diskutil eraseDisk FAT32 BLANK MBRFormat`) and `wipefs -a` clear both ends of the disk before flashing.
2. **Why `BootDriverFlags = 0x1c` + `Start = 0` Are Mandatory:**
   * By default, Windows configures USB mass-storage drivers (`USBXHCI`, `UCX01000`, `USBHUB3`, `USBSTOR`, `uaspstor`) as demand-start (`Start = 3`). Without promoting them to boot-start (`Start = 0`) and setting `BootDriverFlags = 0x1c` + `PortableOperatingSystem = 1`, `ntoskrnl.exe` drops the USB root disk mid-boot with `INACCESSIBLE_BOOT_DEVICE`.
3. **Why an Offline-Configured `1024–2048 MB` `pagefile.sys` Is Critical on `1 GB` RAM:**
   * During first-boot OOBE (*"Just a moment..."*), 64-bit Windows spawns several `.NET` / Broker / Setup processes before automatic pagefile management finishes settling. Pre-seeding `PagingFiles = "c:\pagefile.sys 1024 2048"` (and disabling `hiberfil.sys`) in the offline `SYSTEM` hive prevents out-of-memory hangs during OOBE on `1 GB` DDR3L.
4. **Why `--compact=lzx` (`CompactOS`) Makes USB Sticks Faster, Not Slower:**
   * On a Compute Stick booting over USB 2.0 (or shared USB hub bandwidth), storage read throughput—not the 4-core Atom CPU—is the bottleneck. LZX filesystem compression cuts the bytes read over USB nearly in half and fits a full 64-bit Tiny10 install into `~3.8 GiB`!
