# `compute-stick-linux-kvm-xp-3d` — `XpLinux-3D`: Hardware 3D-Accelerated (`qemu-3dfx` + Mesa `crocus`) Windows XP SP3 Appliance & Internal `8 GB` eMMC Installer

An upgraded, hardware-3D-accelerated sibling of [`compute-stick-linux-kvm-xp`](../compute-stick-linux-kvm-xp/README.md) purpose-built for the 1st-Gen **Intel Compute Stick `STCK1A8LFC`** (`Intel Atom Z3735F` Bay Trail-T quad-core Silvermont w/ VT-x + EPT, `1 GB` DDR3L RAM, `8 GB` internal eMMC `S10008`, Intel Gen7 Valleyview HD Graphics `8086:0F31`, Bay Trail HDMI LPE Audio `HAD0F28`, and onboard `Realtek RTL8723BS` SDIO Wi-Fi).

Where 2D `XpLinux` renders Windows XP via an emulated Bochs VBE framebuffer, **`XpLinux-3D`** compiles **QEMU `9.2.2` patched with [`kjliew/qemu-3dfx`](https://github.com/kjliew/qemu-3dfx)** (`mesapt` OpenGL passthrough + `glidept` 3Dfx Glide passthrough) alongside a **zero-X11 / zero-Wayland `SDL2 KMSDRM` + Mesa `crocus` OpenGL 3.3** graphics stack and a **safe one-click / boot-menu installer (`install-to-emmc`)** that installs the entire appliance + `winxp.img` directly onto the Compute Stick's soldered **`8 GB` internal eMMC (`/dev/mmcblk0`)**.

> **Quick Navigation — Following in Our Footsteps:**
> * **[`drivers_xp/README.md`](./drivers_xp/README.md)** — Ready-to-use **prebuilt Windows XP SP3 3D & 2D guest drivers** (`OPENGL`, `GLIDE`, `WINED3D_DX`, `CNC_DDRAW_2D`, `xp3d_unfreeze.exe`, `.BAT` game installers, and `DEMO` test apps), standalone source builder (`./scripts/build_drivers_xp.sh` / `./build_all.sh --drivers-only`), and `< 1s` ISO packer (`python3 scripts/pack_xp_drivers_iso.py`).
> * **[`3dfixes.md`](./3dfixes.md)** — Complete engineering postmortem & fix log covering all **12 host/guest bugs** we had to solve across KMSDRM/GBM, musl `8 MiB` thread stacks, `qemu-3dfx` `WRAPGL32`, `OpenGLide`, `WineD3D 1.8.7`, `cnc-ddraw` *StarCraft* palette hooks, abnormal-exit HDMI freezes (`xp3d_unfreeze.exe`), and XP SP3 MinGW C++ ABI traps.

---

## Key Capabilities

### 1. Full Hardware 3D Acceleration in 32-Bit Windows XP SP3 (Zero X11 / Zero Wayland!)
* **Direct Bare-Metal `SDL2 KMSDRM` + Mesa `crocus` OpenGL 3.3:**
  * Upstream `kjliew/qemu-3dfx` defaults on Linux to `mglcntx_linux.c` (`GLX` + `libX11`, requiring an Xorg server that wastes `~90 MiB` of precious RAM on a `1 GB` stick).
  * `XpLinux-3D` switches QEMU's Mesa passthrough engine to **`mglcntx_sdlgl.c`**, strips out X11/GLX dependencies, pairs it with a custom pure-SDL2 host **OpenGLide (`libglide2x.so`)** backend (`src/openglide_sdl2_qemu.cpp`), and runs `qemu-system-i386 -display sdl,full-screen=on` with `SDL_VIDEODRIVER=kmsdrm` and `SDL_RENDER_DRIVER=opengl` directly on `/dev/dri/card0` (`i915` KMS + `crocus_dri.so`).
  * Switching between the 2D Windows XP desktop and 3D games happens on the **same persistent GBM/EGL KMSDRM surface with zero HDMI mode-switch flicker** (`sdl_gui_restart` window teardown bypassed on KMSDRM, cross-thread `EGLSurface` unbinding, serialized Glide `grSstWinClose` teardown, WineD3D shared WGL contexts, SDL2/Mesa `KMSDRM_DestroySurfaces` UAF guard, and `8 MiB` thread stacks for Mesa `crocus` shader compilation on musl)—and automatically falls back to `xp_fb_viewer` (`/dev/fb0`) if `SAFE_VIDEO=1` or no KMS GPU is attached.
* **Prebuilt & Auto-Mounted Guest 3D/2D Driver Disc (`drivers_xp/` -> `xp_3dfx_drivers.iso`):**
  * Tracked ready-to-use in **[`drivers_xp/`](./drivers_xp/README.md)** and automatically attached inside Windows XP as `D:\` (`XP3D_DRIVERS`, or `E:\` when `\cdrom.iso` is also present):
    * **OpenGL 1.x–4.2 (`OPENGL\opengl32.dll` + `xp3d_unfreeze.exe`):** Patched `WRAPGL32` cross-compiled for XP SP3 (`NT 5.1`, `msvcrt.dll`) with Unreal Engine 1 `GL_EXTENSIONS` buffer-overflow protection, `WineD3D` coexistence guard, and an automatic 0%-CPU `xp3d_unfreeze.exe --watch` watchdog so force-killing a 3D process (`taskkill /F` / Task Manager) never leaves HDMI frozen (*Quake III Arena*, *Half-Life*, *Nerf ArenaBlast* OpenGL, *Nanosaur 1.4.4*).
    * **3Dfx Glide 1.x / 2.x / 3.x (`GLIDE\fxptl.sys`, `glide.dll`, `glide2x.dll`, `glide3x.dll`, `instdrv.exe`):** Installed system-wide by `D:\INSTALL_3D_DRIVERS.BAT` for Voodoo Graphics (`SST-1`, `640x480` fullscreen) pass-through via host `OpenGLide` (*Nerf ArenaBlast* Glide, *Unreal*, *Tomb Raider*, *Diablo II* `-3dfx`).
    * **3D DirectDraw 7 & Direct3D 7 / 8 / 9 (`WINED3D_DX\ddraw.dll`, `d3d8.dll`, `d3d9.dll`, `wined3d.dll`, `libwine.dll`):** Bundled LGPL WineD3D `1.8.7` (final XP SP3-native branch) translating 16/32-bit 3D DirectX calls to `qemu-3dfx` OpenGL (*Nerf ArenaBlast* D3D, *Halo*, *GTA III / Vice City*, *Morrowind*, *Warcraft III*).
    * **256-Color (8-bit) & 16-Bit 2D DirectDraw Classics (`CNC_DDRAW_2D\ddraw.dll`, `ddraw.ini`):** Patched [`cnc-ddraw v7.1.0.0+xp3d`](./patches/cnc-ddraw-starcraft-briefing-palette.patch) fixing both `VgaSave`'s lack of 8-bit DirectDraw acceleration and upstream `Smackw32.dll` black-palette corruption in *StarCraft* (*StarCraft*, *Brood War*, *Diablo*, *Command & Conquer*, *Age of Empires*, *Fallout*).
    * **Zero-Install 3D Benchmark & Regression Suite (`D:\TEST_3D_GEARS.BAT`, `D:\DEMO\`):** Runs `wglinfo.exe` + `wglgears.exe` straight off the virtual CD to display `Mesa Intel(R) HD Graphics (BYT)`, plus standalone windowed/fullscreen OpenGL, Direct3D 7, and Direct3D 9 test apps (`src/win32_tests/`).

### 2. Built-In `8 GB` Internal eMMC Installer & Cleaner (`install-to-emmc` / `clean-emmc`)
* Safely detects the soldered `8 GB` eMMC (`/dev/mmcblk0`, verifying `/sys/block/mmcblk*/device/type == MMC`, printing model `S10008` and exact size, and **never** touching `mmcblk0boot0`, `mmcblk0boot1`, `mmcblk0rpmb`, microSD cards, or the active source USB drive).
* **One-Command eMMC Wipe (`clean-emmc` / `wipe-emmc`, or `Ctrl+Alt+F12` -> `[C]`):** When booted from USB, completely wipes all partitions, primary/backup GPT & MBR headers, FAT32 UEFI bootloaders, exFAT/NTFS superblocks, and stale UEFI NVRAM entries from `/dev/mmcblk0` + issues hardware `blkdiscard` (pass `--zero` for a full sector-by-sector zero-fill with progress; refuses to run if currently booted from the eMMC).
* Partitions `/dev/mmcblk0` (`~7.28 GiB` usable) with a flash-friendly **2-Partition GPT layout**:
  * **`/dev/mmcblk0p1` (`256 MiB` `FAT32` Dual-Arch UEFI ESP, `XP3D_EFI`):**
    * Installs **64-bit UEFI** (`\EFI\BOOT\BOOTX64.EFI`, `\EFI\ubuntu\shimx64.efi`, `\EFI\ubuntu\grubx64.efi` + `\EFI\LINUX3D\XPLINUX3D.EFI`) so the Compute Stick's factory `Ubuntu 14.04 64-bit` BIOS mode boots straight into Windows XP 3D on power-on with **zero `F10` keypress**.
    * Installs **32-bit IA32 UEFI** (`\EFI\BOOT\BOOTIA32.EFI`, `\EFI\Microsoft\Boot\bootmgfw.efi` + `vmlinuz` / `initrd.img` via Linux `CONFIG_EFI_MIXED=y`) so even `Windows 32-bit` BIOS mode boots from internal eMMC!
    * Stores `\wifi.txt` on standard FAT32 so Wi-Fi credentials or `RAM_MB` remain easy to edit anytime.
  * **`/dev/mmcblk0p2` (`~7.03 GiB` `exFAT` Data Partition, `XP3D_DATA`):**
    * Stores `EFI/LINUX3D/xplinux3d.sqfs`, `winxp.img` (`2.5 GiB` default, expandable up to `~6.0 GiB` with **no 4 GiB FAT32 file-size cap** and no ext4 journal double-write wear!), and a `384 MiB` emergency overflow `xpswap.bin` (primary swap runs in RAM on `768 MiB zstd zram0` at priority `100` to protect eMMC longevity).

### 3. `1 GB` RAM & Bay Trail Stability Engineering
* **`512 MiB` Default XP Guest RAM + `255 MiB` Physical Host 3D Headroom:** `0 MB`-tmpfs loop-mounted XZ+BCJ SquashFS + `transparent_hugepage=madvise` (**2 MiB EPT huge pages** for guest RAM with `0 kB` host user-space THP bloat) + `intel_idle.max_cstate=1` (prevents Bay Trail C6/C7 GPU hangs under 3D load) + `i915.fastboot=1`.
* **Onboard Wi-Fi, HDMI Audio, & Live 3D FPS Mouse Toggle:**
  * Bridges `Realtek RTL8723BS` SDIO Wi-Fi (`\wifi.txt`) -> XP inbox `RTL8139` Ethernet.
  * Bridges Bay Trail `snd-hdmi-lpe-audio` (`48 kHz S32_LE`, `80ms/20ms` ALSA) -> XP inbox `AC'97` audio.
  * **Live On-Screen Status HUD & Hotkeys in 3D KMSDRM Mode (`libxp3d_kms_fix.so` + `xp3d_hotkeyd`):**
    * **`F12`**: Toggles the live `16px` top status **HUD bar** on/off over the 2D Windows XP desktop (`SDL_RenderPresent`), displaying KVM state, guest RAM, video mode, Wi-Fi SSID & IP, audio output, and active mouse mode (`M:Tab` / `M:PS2`). While a hardware-accelerated 3D OpenGL / Direct3D (`WineD3D`) / 3Dfx Glide game context is active, `SDL_GL_SwapWindow` and KMS/EGL surfaces are intentionally left 100% untouched (no GL overlay blits, synthetic expose redraws, or mid-game modesets) for Bay Trail GPU/thread stability, and the desktop HUD resumes automatically when returning to 2D.
    * **`F10`** (or **`Ctrl+Alt+F10`** / **`Ctrl+Alt+F2`**): Switches between Windows XP (`tty1`) and the `tty2` Hypervisor Root Shell (`F10` or `xp` returns to Windows XP; `install-to-emmc` clones to internal eMMC; `clean-emmc` wipes internal eMMC).
    * **`Ctrl+Alt+M`** (or **`Ctrl+Alt+F12` -> `[M]`**): Live-toggles between **1:1 Absolute USB HID Tablet** (desktop point-and-click) and **Relative PS/2 Mouse** (360-degree mouselook in 3D FPS games like *Quake III*, *Half-Life*, and *Unreal*!).
    * **`Ctrl+Alt+F11`** (or **`Ctrl+Alt+F12` -> `[O]`**): Sends clean ACPI powerdown (`system_powerdown`) to Windows XP and powers off the Compute Stick cleanly. (Unexpected non-zero QEMU crashes no longer force an immediate `poweroff -f`; `init_stage2.sh` restores `tty1`, logs diagnostics to `xplinux3d_qemu.log`, and offers recovery.)
    * **`Ctrl+Alt+F12`** (or **`Ctrl+Alt+F4`**): Opens the interactive **Wi-Fi / Display / Mouse / SSH / eMMC Setup Menu** (`xp_hud.sh` on `tty4`): live status, **`[W]` Wi-Fi setup (scan, pick a network, type the password; saved to `wifi.txt` and applied immediately)**, `[F]` forget Wi-Fi, **`[R]` Linux HDMI display resolution (`auto` native EDID or explicit modes like `1280x720`, `1920x1080`, `1024x768` — saved as `VIDEO_MODE=` in `wifi.txt` and switched live without rebooting Windows XP!)**, **`[M]` mouse mode (`tablet` <-> `ps2` switched live via QMP and saved as `MOUSE=` in `wifi.txt`)**, `[P]` change the SSH password, `[S]` root shell, `[E]` eMMC install/update, **`[C]` clean/wipe internal 8 GB eMMC**, **`[O]` clean XP shutdown + power off**, and `[X]` or `Ctrl+Alt+F1` back to XP. XP keeps running in the background.
   * **SSH:** `dropbear` runs in a respawn loop on port 22 (`ssh root@<ip>`, password `SSH_PASS=` from `wifi.txt`, default `xp`); the HUD shows the IP and password.

### 4. `5 GiB` Windows XP Disk (needs a non-FAT32 data partition)
* FAT32 cannot hold a file larger than `4 GiB`, so a `5 GiB` `winxp.img` lives on an **exFAT data partition**; the USB stick uses the same layout as the eMMC (`XP3D_EFI` FAT32 ESP + exFAT data).
* Grow any image offline with `python3 tools/expand_winxp_img.py old.img new.img 5` (extends the MBR partition, runs `ntfsresize`, and fixes the NTFS BPB `heads` value so SeaBIOS can still boot it). XP runs a one-time CHKDSK on the first boot afterwards.
* USB staging: `./copy_to_usb.sh /Volumes/XPVTX_EFI /Volumes/XPVTX` (ESP volume, data volume).

---

## Building Everything From Scratch (`macOS` & `Linux`)

`build_all.sh` compiles every artifact from source—automatically using a **zero-root isolated QEMU Alpine `x86_64` builder VM (`--qemu-vm`)** on macOS (or Linux without Docker), or `--docker`, `--local`, or `--remote user@host`:

```bash
cd compute-stick-linux-kvm-xp-3d

# Auto-detects Docker, local x86_64 Linux root, $LINUX_BUILD_HOST, or zero-root local QEMU VM:
./build_all.sh

# Or pick a specific build backend explicitly:
./build_all.sh --qemu-vm              # Zero-root on macOS (Apple Silicon / Intel) & Linux via QEMU
./build_all.sh --docker               # Docker / OrbStack (linux/amd64)
./build_all.sh --remote root@<ip>     # Remote x86_64 Linux host over SSH
sudo ./build_all.sh --local           # Native x86_64 Linux host
./build_all.sh --efi-only             # Rebuild only build/BOOTX64.EFI (UEFI boot menu)

# Rebuild ONLY the Windows XP SP3 guest drivers (drivers_xp/ + build/xp_3dfx_drivers.iso)
# directly from source on macOS (`brew install mingw-w64 cdrtools`), Linux, or `--docker`:
./build_all.sh --drivers-only         # (or: ./scripts/build_drivers_xp.sh / make drivers-xp)

# Or repack ONLY build/xp_3dfx_drivers.iso in <1s from the prebuilt drivers_xp/ tree:
python3 scripts/pack_xp_drivers_iso.py
```

### Staging onto a USB Drive & Installing to the Compute Stick's Internal `8 GB` eMMC

1. **Copy to a 2-partition (`FAT32` ESP + `exFAT` Data) or single-partition `FAT32` USB drive:**
   ```bash
   # Recommended 2-partition USB layout (supports >4 GiB winxp.img on exFAT):
   ./copy_to_usb.sh /Volumes/XPVTX_EFI /Volumes/XPVTX

   # Or single-partition FAT32 USB layout (winxp.img < 4 GiB):
   ./copy_to_usb.sh /Volumes/XPVTX
   ```
   *(Optional)* Edit `wifi.txt` on the ESP (`SSID=YourWiFi`, `PSK=YourPassword`, `RAM_MB=512`, `VIDEO_MODE=auto`, `MOUSE=tablet`) — or configure Wi-Fi interactively after boot via **`Ctrl+Alt+F12`**.

2. **Boot on the `STCK1A8LFC` Compute Stick (`F10` -> select USB):**
   * **Deterministic USB vs. Internal eMMC Boot Isolation:** Both `BOOTX64.EFI` (`LoadedImage` GPT `PARTUUID` / FAT32 volume serial / start LBA passed via kernel `LoadOptions` with `CONFIG_CMDLINE_OVERRIDE` disabled) and 32-bit `grub.cfg` (`probe --fs-uuid` / `--part-uuid`) tell Stage-1 `/init` the exact ESP that booted, and Stage-1 pairs `xplinux3d.sqfs` + `winxp.img` strictly from the **same physical parent block device** (`/dev/sda` vs `/dev/mmcblk0`). Booting from USB will never accidentally load an older `xplinux3d.sqfs` or `winxp.img` sitting on internal eMMC (and vice versa).
   * Select **`[1] XpLinux-3D Appliance`** (auto-boots in 2 seconds) to run directly off USB — **OR**
   * Select **`[2] Install XpLinux-3D + Windows XP onto Internal 8 GB eMMC (/dev/mmcblk0)`** in the UEFI Boot Menu (or press `F10` anytime and run `install-to-emmc`, or `install-to-emmc --update --keep-image` to update bootloaders + `xplinux3d.sqfs` + `xp_3dfx_drivers.iso` from USB without overwriting your eMMC `winxp.img`), type `YES`, unplug the USB drive when prompted, and boot Windows XP 3D straight off the Compute Stick's internal `8 GB` flash!

3. **Enable 3D & 2D Acceleration Inside Windows XP SP3 (see [`drivers_xp/README.md`](./drivers_xp/README.md)):**
   * Open **My Computer -> CD Drive (`D:`) (`XP3D_DRIVERS`)**:
     * Double-click **`TEST_3D_GEARS.BAT`** for an instant zero-install OpenGL hardware test (`Mesa Intel(R) HD Graphics (BYT)`).
     * Double-click **`INSTALL_3D_DRIVERS.BAT`** once to install 3Dfx Glide (`fxptl.sys` + `glide*.dll`) and `xp3d_unfreeze.exe` into `C:\WINDOWS\system32\`, and stage per-game kits into **`C:\3DFX_WRAPPERS\`**.
     * **OpenGL games:** Copy `C:\3DFX_WRAPPERS\OPENGL_ONLY\opengl32.dll` into the game's `.exe` folder.
     * **3D DirectX 7/8/9 games:** Drag the game folder, `.exe`, or Desktop `.lnk` shortcut onto **`C:\3DFX_WRAPPERS\ENABLE_3D_FOR_GAME.BAT`**.
     * **256-color / 16-bit 2D DirectDraw classics (*StarCraft*, *Diablo*, *C&C*, *AoE*):** Drag the game folder, `.exe`, or `.lnk` shortcut onto **`C:\3DFX_WRAPPERS\ENABLE_2D_DDRAW_FOR_GAME.BAT`** (never overwrite `C:\WINDOWS\system32\opengl32.dll` or `ddraw.dll`!).
     * **Remove per-game wrappers:** Drag the game folder, `.exe`, or `.lnk` shortcut onto **`C:\3DFX_WRAPPERS\DISABLE_3D_FOR_GAME.BAT`**.

---

## Hardware-Verified Games & Engine Configurations on `STCK1A8LFC`

Every configuration below was tested live on the physical `STCK1A8LFC` Compute Stick (`Atom Z3735F` + `Mesa Intel(R) HD Graphics (BYT)` over HDMI). Full root-cause writeups for every issue encountered are in **[`3dfixes.md`](./3dfixes.md)**:

| Game / App | Graphics API | Guest Wrapper Setup | Required Notes / Settings |
| :--- | :--- | :--- | :--- |
| ***Nerf ArenaBlast*** *(Unreal Engine 1, 1999)* | **3dfx Glide** (`GlideDrv.GlideRenderDevice`) | System `INSTALL_3D_DRIVERS.BAT` (`fxptl.sys` + `glide2x.dll`) | Set **`640x480` Fullscreen** (`SST-1` Voodoo1 max Z-buffered 3D resolution). Press `Ctrl+Alt+M` for `PS/2` 360° mouselook. |
| ***Nerf ArenaBlast*** *(Unreal Engine 1, 1999)* | **OpenGL** (`OpenGLDrv.OpenGLRenderDevice`) | Copy `OPENGL_ONLY\opengl32.dll` next to `Nerf.exe` | Patched `WRAPGL32` caps `GL_EXTENSIONS` (`<= 512B`) so UE1's `appMsgf` doesn't stack-overflow and guards against `WineD3D` `ddraw.dll` coexistence. |
| ***Nerf ArenaBlast*** *(Unreal Engine 1, 1999)* | **Direct3D 7** (`D3DDrv.D3DRenderDevice`) | Run `ENABLE_3D_FOR_GAME.BAT` on `System\` folder | Uses `WineD3D 1.8.7` (`ddraw.dll` + `wined3d.dll` + `libwine.dll` + `opengl32.dll`) -> `mesapt`. |
| ***StarCraft / Brood War*** *(1998, `640x480x8` 256-color)* | **2D DirectDraw** (`8-bit P8` + Win32 `SDlg` GDI briefings) | Run `ENABLE_2D_DDRAW_FOR_GAME.BAT` on `StarCraft\` folder | Installs patched `cnc-ddraw v7.1.0.0+xp3d` (`patches/cnc-ddraw-starcraft-briefing-palette.patch`) with `ddraw_gdi.ini` (`renderer=gdi`, `fullscreen=true`, `maintas=true`, `adjmouse=true`, **no** local `opengl32.dll` so `mesapt` never hides Win32 GDI Mission Briefing / Battle.net child dialogs, and `Smackw32.dll` never zeroes the briefing palette). |
| ***Nanosaur 1.4.4*** *(Pangea / Pomme SDL2 Win32 port)* | **OpenGL** (`SDL2` + OpenGL) | Copy `OPENGL_ONLY\opengl32.dll` next to `Nanosaur.exe` | Cross-compiled for XP SP3 (`-mcrtdll=msvcrt-os -D__LARGE_MBSTATE_T=1` to match static `libstdc++.a`'s 8-byte `mbstate_t` layout — see [`3dfixes.md` #12](./3dfixes.md)). |
| **`wglgears.exe` / `wgl_window_test.exe` / `d3d7_window_test.exe` / `d3d9_window_test.exe`** | **OpenGL 3.3 / DirectX 7 / Direct3D 9** | Included in `D:\DEMO\` (`drivers_xp/DEMO/`) | Built-in diagnostic & multi-context stress-test suite (`src/win32_tests/`); press `ESC` to close cleanly. |

---

## Automated End-to-End Verification (`tests/test_3d_ovmf_kvm.py`)

Verifies the 3D driver ISO contents, stages a 2-partition MBR USB image via `./copy_to_usb.sh`, installs onto a virtual GPT eMMC disk, and verifies simultaneous dual-disk boots (USB-first with stale eMMC attached and eMMC-first with USB attached) across **both 64-bit X64 UEFI and 32-bit IA32 UEFI**, plus in-place `install-to-emmc --update` from USB:

```bash
python3 tests/test_3d_ovmf_kvm.py
```
