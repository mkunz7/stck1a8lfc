# Prebuilt 32-Bit Windows XP SP3 3D & 2D Acceleration Driver Suite (`drivers_xp/`)

This directory contains the complete, hardware-verified **32-bit Windows XP Professional SP3 (`NT 5.1`, `i686` + SSE2)** guest driver, wrapper, recovery, and diagnostic suite for **`XpLinux-3D`** (`qemu-system-i386` + [`kjliew/qemu-3dfx`](https://github.com/kjliew/qemu-3dfx) running on the Intel Compute Stick `STCK1A8LFC`'s Valleyview / Bay Trail Gen7 GPU via zero-X11 `SDL2 KMSDRM` + Mesa `crocus`).

At boot, `XpLinux-3D` attaches this tree inside Windows XP as the virtual CD-ROM **`XP3D_DRIVERS` (`D:\`)** (`xp_3dfx_drivers.iso`). We track the unpacked tree **and** its standalone cross-platform builder ([`scripts/build_drivers_xp.sh`](../scripts/build_drivers_xp.sh)) directly in Git so anyone can:
1. **Inspect or copy the prebuilt XP guest DLLs/tools immediately** without waiting for a full Alpine + QEMU `9.2.2` appliance build,
2. **Rebuild every guest driver/wrapper binary from source in ~15 seconds** on macOS or Linux via `./scripts/build_drivers_xp.sh` (or `./build_all.sh --drivers-only` / `make drivers-xp`), or
3. **Repack `build/xp_3dfx_drivers.iso` in under 1 second** via `python3 scripts/pack_xp_drivers_iso.py` (see [`3dfixes.md`](../3dfixes.md) for full technical background).

---

## 1. End-to-End Guest-to-Host Graphics Pipeline

Windows XP SP3 uses its inbox `VgaSave` / Bochs VBE adapter (`-vga std`) for the normal 2D GDI desktop, while 3D and classic 2D games route through per-API guest wrappers directly to the Linux host's Intel Gen7 GPU (`/dev/dri/card0` / `card1`):

```mermaid
flowchart LR
    subgraph XP["32-Bit Windows XP SP3 Guest"]
        GLGAME["OpenGL 1.x–4.2 Game<br/>(Quake III, Nanosaur, UE1 OpenGLDrv)"] --> WRAPGL["OPENGL\\opengl32.dll<br/>(Patched WRAPGL32 + xp3d_unfreeze watchdog)"]
        DXGAME["3D DirectX 7/8/9 Game<br/>(UE1 D3DDrv, Halo, Morrowind)"] --> WINED3D["WINED3D_DX\\ddraw/d3d8/d3d9.dll<br/>(WineD3D 1.8.7 -> wined3d.dll)"]
        WINED3D --> WRAPGL
        GLIDEGAME["3dfx Glide 1/2/3 Game<br/>(UE1 GlideDrv, Diablo II, Tomb Raider)"] --> GLIDEDLL["GLIDE\\glide/glide2x/glide3x.dll<br/>+ fxptl.sys kernel mapper"]
        DD2D["256-Color 2D DirectDraw Classic<br/>(StarCraft, Diablo, C&C, AoE)"] --> CNCDDRAW["CNC_DDRAW_2D\\ddraw.dll<br/>(cnc-ddraw v7.1.0.0+xp3d)"]
    end
    subgraph HOST["XpLinux-3D Host (Zero-X11 SDL2 KMSDRM + Mesa crocus)"]
        WRAPGL -->|"I/O + SHM FIFO"| MESAPT["QEMU mesapt<br/>(mglcntx_sdlgl.c)"]
        GLIDEDLL -->|"fxptl MMIO/FIFO"| GLIDEPT["QEMU glidept + libglide2x.so<br/>(src/openglide_sdl2_qemu.cpp)"]
        CNCDDRAW -->|"renderer=gdi (StarCraft)<br/>or renderer=opengl"| KMS["Persistent KMSDRM Window<br/>Mesa Intel HD Graphics (BYT)"]
        MESAPT --> KMS
        GLIDEPT --> KMS
    end
```

---

## 2. Directory Layout, Provenance, & Open-Source Licenses

Every XP SP3 target binary in this tree has been statically audited with [`tools/xp_pe_check.py`](../tools/xp_pe_check.py) against a real Windows XP SP3 `system32` export table (`NT 5.1` subsystem, legacy `msvcrt.dll` runtime, zero Vista+ UCRT or `api-ms-win-*` imports).

| Path | Role in Windows XP SP3 | Upstream Source, Custom Patches, & License |
| :--- | :--- | :--- |
| **`OPENGL/opengl32.dll`**<br/>*(also staged in `DEMO/`, `WINED3D_DX/`, `CNC_DDRAW_2D/`)* | Per-game OpenGL 1.x–4.2 hardware pass-through ICD/wrapper (`WRAPGL32` -> QEMU `mesapt`) | **[`kjliew/qemu-3dfx`](https://github.com/kjliew/qemu-3dfx)** (`wrappers/mesa/src/wrapgl32.c`, **GPL-2.0+**), cross-compiled with `i686-w64-mingw32-gcc -mcrtdll=msvcrt-os -march=pentium4 -msse2` plus three `XpLinux-3D` patches ([`patches/patch_wrapgl32_xp3d.py`](../patches/patch_wrapgl32_xp3d.py)):<br/>1. **`xp3d_cap_ue1_extensions()`**: Caps `GL_EXTENSIONS` to `<= 512` bytes for pre-2003 Unreal Engine 1 `OpenGLDrv.dll` callers (fixes 1024-`TCHAR` stack overflow) while keeping full extensions for `wined3d.dll`.<br/>2. **`g_xp3d_native_gl_owned`**: Prevents `WineD3D` `ddraw.dll` from clobbering `WRAPGL32` state when loaded alongside `OpenGLDrv.dll` in the same UE1 process.<br/>3. **`xp3d_arm_orphan_watchdog()`**: Spawns `xp3d_unfreeze.exe --watch` (`CREATE_NO_WINDOW`, 0% CPU) on context creation and signals clean exit on `DLL_PROCESS_DETACH` so `TerminateProcess` / `taskkill /F` never freezes HDMI on the last 3D frame. |
| **`OPENGL/xp3d_unfreeze.exe`**<br/>*(also installed to `C:\WINDOWS\system32\xp3d_unfreeze.exe`)* | Instant manual or automatic (`--watch <pid> <evt>`) KMSDRM 3D-to-2D unfreeze helper | **First-party (`src/win32_tests/xp3d_unfreeze.c`, GPL-3.0)**. Loads `WRAPGL32` `opengl32.dll`, runs a hidden `16x16` `WS_POPUP` WGL purge/delete cycle, and invokes `FreeLibrary` (`0xD0` `FiniMESAGL`) to unpause QEMU's 2D `SDL_Renderer` within ~100 ms of an abnormal 3D process kill. |
| **`OPENGL/wglinfo.exe`**, **`DEMO/wglgears.exe`** | Prints host `GL_VENDOR` / `GL_RENDERER` (`Mesa Intel(R) HD Graphics (BYT)`) and runs spinning 3D gears | **[`kjliew/qemu-3dfx`](https://github.com/kjliew/qemu-3dfx)** (`wrappers/mesa/src/wglinfo.c`, `wrappers/mesa/demos/wglgears.c`, **GPL-2.0+ / Public Domain Mesa Gears**), built for `NT 5.1` `msvcrt.dll`. |
| **`GLIDE/fxptl.sys`**, **`fxmemmap.vxd`**, **`instdrv.exe`**, **`glide.dll`**, **`glide2x.dll`**, **`glide3x.dll`** | System-wide 3dfx Voodoo Graphics (`SST-1`) kernel physical-memory mapper & Glide 1.x / 2.x / 3.x pass-through DLLs | **[`kjliew/qemu-3dfx`](https://github.com/kjliew/qemu-3dfx)** (`wrappers/3dfx/`, **GPL-2.0+ / 3dfx Glide General Public License**), paired with host `libglide2x.so` (`src/openglide_sdl2_qemu.cpp`). Note: Voodoo1 `SST-1` supports Z-buffered 3D up to **`640x480`** fullscreen. |
| **`WINED3D_DX/ddraw.dll`**, **`d3d8.dll`**, **`d3d9.dll`**, **`wined3d.dll`**, **`libwine.dll`** *(+ Vista+ `d3d10*.dll`/`d3d11.dll`/`dxgi.dll` from upstream archive)* | Translates 16/32-bit 3D DirectDraw 7, Direct3D 7, Direct3D 8, and Direct3D 9 calls into OpenGL (`opengl32.dll` -> `mesapt`) | **[WineHQ / Federico Dossena `WineD3DForWindows_1.8.7.zip`](https://fdossena.com/?p=wined3d/index.frag)** (**LGPL-2.1+**, SHA-256 `1c6faa4c41c8c3a050689d3dc32b8b419fc4ed1bacb22f02b6f6bd1fc77da513`) — the final WineD3D branch maintaining native Windows XP SP3 compatibility (`ENABLE_3D_FOR_GAME.BAT` installs `ddraw.dll`, `d3d8.dll`, `d3d9.dll`, `wined3d.dll`, `libwine.dll`, and `opengl32.dll` per game). |
| **`CNC_DDRAW_2D/ddraw.dll`**, **`ddraw.ini`**, **`ddraw_opengl.ini`**, **`ddraw_gdi.ini`**, **`Shaders/`** | Translates 8-bit (`256-color`) & 16-bit 2D DirectDraw classics (*StarCraft*, *Diablo*, *Warcraft II*, *C&C*, *Age of Empires*, *Fallout*) to 4:3-pillarboxed GDI or OpenGL | **[`FunkyFr3sh/cnc-ddraw` `v7.1.0.0`](https://github.com/FunkyFr3sh/cnc-ddraw)** (**MIT License**, source SHA-256 `25f910ddee138f3fbed7584ddd88239d1c9bec326cb5a993df3b7a96aa8b57b1`) recompiled from source for XP SP3 with **[`patches/cnc-ddraw-starcraft-briefing-palette.patch`](../patches/cnc-ddraw-starcraft-briefing-palette.patch)** (fixes `cnc-ddraw#415`/`#510` where `Smackw32.dll`'s empty GDI `RealizePalette` turned *StarCraft*'s Episode 1 Mission Briefing and cursor black; includes GLSL upscaling shaders under MIT/GPL-compatible upstream terms). |
| **`DEMO/OPENGL_WINDOWED/wgl_window_test.exe`**<br/>**`DEMO/DIRECTX_WINDOWED/d3d7_window_test.exe`**<br/>**`DEMO/DIRECTX_WINDOWED/d3d9_window_test.exe`** | Self-contained `640x480` windowed/fullscreen regression tests (`--stress-probe`, `--ext-test`, `--frames N`, `--log <file>`) | **First-party (`src/win32_tests/*.c`, GPL-3.0)**. Tests WineD3D-style multi-context WGL probes, DirectX 7 (`DirectDrawCreateEx` + `IID_IDirect3D7` HW T&L), and Direct3D 9 (`HW_VP`) without needing commercial game binaries. Press **`ESC`** (or **`Alt+F4`**) to close cleanly on KMSDRM. |
| **`INSTALL_3D_DRIVERS.BAT`**, **`ENABLE_3D_FOR_GAME.BAT`**, **`ENABLE_2D_DDRAW_FOR_GAME.BAT`**, **`DISABLE_3D_FOR_GAME.BAT`**, **`TEST_3D_GEARS.BAT`** | One-click XP installer & drag-and-drop per-game wrapper scripts (`.lnk` shortcut resolution, protected-folder guards, 2D game auto-detection) | **First-party ([`scripts/build_drivers_xp.sh`](../scripts/build_drivers_xp.sh), GPL-3.0)**. |

---

## 3. Installing & Using Inside Windows XP SP3

> **CRITICAL RULE:** **Never** copy `opengl32.dll`, `ddraw.dll`, `d3d8.dll`, or `d3d9.dll` into `C:\WINDOWS\system32\`! Replacing XP's inbox `System32` DLLs globally breaks GDI/explorer tools; always keep OpenGL, WineD3D, and `cnc-ddraw` DLLs inside each individual game's `.exe` folder (only 3dfx Glide's `fxptl.sys` and `glide*.dll` belong in `System32`).

1. **Instant Zero-Install 3D Test:**
   * Open **My Computer -> `XP3D_DRIVERS (D:)`** and double-click **`TEST_3D_GEARS.BAT`** to print `GL_RENDERER: Mesa Intel(R) HD Graphics (BYT)` and launch spinning 3D OpenGL gears.
2. **One-Time System Setup (`INSTALL_3D_DRIVERS.BAT`):**
   * Double-click **`D:\INSTALL_3D_DRIVERS.BAT`**. It installs `fxptl.sys` + `glide.dll`/`glide2x.dll`/`glide3x.dll` system-wide, installs `xp3d_unfreeze.exe` into `C:\WINDOWS\system32\`, and stages all per-game kits and helper scripts into **`C:\3DFX_WRAPPERS\`**.
3. **Enabling Acceleration Per Game:**
   * **3dfx Glide 1/2/3 games** (*Nerf ArenaBlast* Glide, *Unreal*, *Diablo II* `-3dfx`): Work automatically after step 2 (`640x480` fullscreen for Voodoo1 `SST-1`).
   * **OpenGL games** (*Quake III Arena*, *Half-Life*, *Nanosaur 1.4.4*, *Nerf ArenaBlast* OpenGL): Copy `C:\3DFX_WRAPPERS\OPENGL_ONLY\opengl32.dll` next to the game's `.exe`.
   * **3D DirectX 7 / 8 / 9 games** (*Nerf ArenaBlast* D3D, *Halo*, *Morrowind*, *Warcraft III*): Drag the game folder, `.exe`, or Desktop `.lnk` shortcut onto **`C:\3DFX_WRAPPERS\ENABLE_3D_FOR_GAME.BAT`**.
   * **256-Color / 16-Bit 2D DirectDraw classics** (*StarCraft*, *Diablo*, *Command & Conquer*, *Age of Empires*, *Fallout*): Drag the game folder, `.exe`, or Desktop `.lnk` shortcut onto **`C:\3DFX_WRAPPERS\ENABLE_2D_DDRAW_FOR_GAME.BAT`** (`ENABLE_3D_FOR_GAME.BAT` also recognizes 20+ classic 2D executables automatically and delegates here; for `StarCraft.exe`, it automatically selects `ddraw_gdi.ini` without `opengl32.dll` so Win32 GDI dialogs stay visible on zero-X11 KMSDRM).
   * **Removing wrappers from a game:** Drag the game folder, `.exe`, or `.lnk` shortcut onto **`C:\3DFX_WRAPPERS\DISABLE_3D_FOR_GAME.BAT`**.
   * **360° FPS Mouselook:** Press **`Ctrl+Alt+M`** anytime to switch live between the 1:1 absolute USB Tablet and relative PS/2 mouse.

---

## 4. Rebuilding `drivers_xp/` & `xp_3dfx_drivers.iso` Standalone From Source

You do **not** need to build the Linux kernel, Alpine rootfs, Mesa, or QEMU to rebuild `drivers_xp/` from source. [`scripts/build_drivers_xp.sh`](../scripts/build_drivers_xp.sh) compiles every C/Win32 binary (`opengl32.dll`, `glide*.dll`, `fxptl.sys`, `fxmemmap.vxd`, `instdrv.exe`, `wglinfo.exe`, `wglgears.exe`, `cnc-ddraw` `ddraw.dll`, `xp3d_unfreeze.exe`, `wgl_window_test.exe`, `d3d7_window_test.exe`, `d3d9_window_test.exe`), verifies SHA-256 checksums on upstream archives, audits all 18 XP SP3 target binaries against [`tools/xp_sp3_core_exports.json`](../tools/xp_sp3_core_exports.json) (`NT 5.1` + `msvcrt.dll`), updates `drivers_xp/`, and packs `build/xp_3dfx_drivers.iso`:

```bash
cd compute-stick-linux-kvm-xp-3d

# Install 32-bit MinGW-w64 + ISO packer once:
#   macOS         : brew install mingw-w64 cdrtools
#   Debian/Ubuntu : sudo apt install gcc-mingw-w64-i686 binutils-mingw-w64-i686 genisoimage
#   (Or skip host packages and pass --docker to build inside alpine:latest!)

# Rebuild all of drivers_xp/ + build/xp_3dfx_drivers.iso from source:
./scripts/build_drivers_xp.sh
# Equivalent shortcuts:
./build_all.sh --drivers-only
make drivers-xp

# Clean rebuild or Dockerized Alpine build:
./scripts/build_drivers_xp.sh --clean
./scripts/build_drivers_xp.sh --docker
```

### Source Files Used by `scripts/build_drivers_xp.sh`

* [`scripts/build_drivers_xp.sh`](../scripts/build_drivers_xp.sh) — Standalone POSIX `/bin/sh` driver builder (also called by `scripts/build_appliance_3d.sh` Step 3 so standalone and full-appliance builds share one single source of truth).
* [`patches/patch_wrapgl32_xp3d.py`](../patches/patch_wrapgl32_xp3d.py) — Applies the UE1 `GL_EXTENSIONS` cap, `WineD3D` coexistence guard, and `xp3d_unfreeze` orphan-watchdog patches to `kjliew/qemu-3dfx/wrappers/mesa/src/wrapgl32.c`.
* [`patches/cnc-ddraw-starcraft-briefing-palette.patch`](../patches/cnc-ddraw-starcraft-briefing-palette.patch) — Fixes `Smackw32.dll` empty-palette corruption in `FunkyFr3sh/cnc-ddraw` `v7.1.0.0`.
* [`src/win32_tests/`](../src/win32_tests/) — C sources and `Makefile` for `xp3d_unfreeze.exe`, `wgl_window_test.exe`, `d3d7_window_test.exe`, and `d3d9_window_test.exe`.
* [`scripts/gendef_pe32.py`](../scripts/gendef_pe32.py) — Pure-Python PE32 `.def` export generator (`gendef` replacement for macOS Homebrew `mingw-w64`).
* [`tools/xp_pe_check.py`](../tools/xp_pe_check.py) + [`tools/xp_sp3_core_exports.json`](../tools/xp_sp3_core_exports.json) — Static Windows XP SP3 (`NT 5.1`) PE32 import/export verifier.
* [`scripts/pack_xp_drivers_iso.py`](../scripts/pack_xp_drivers_iso.py) — Packs `drivers_xp/` into `build/xp_3dfx_drivers.iso` (Joliet + Rock Ridge, volume ID `XP3D_DRIVERS`).

### Repacking `build/xp_3dfx_drivers.iso` Instantly (Without Recompiling)

If you only edited a `.BAT` script or `.ini` profile in `drivers_xp/` (or cloned this repo and want `build/xp_3dfx_drivers.iso` immediately without installing `mingw-w64`), run:

```bash
cd compute-stick-linux-kvm-xp-3d
python3 scripts/pack_xp_drivers_iso.py
```

`copy_to_usb.sh` also invokes `scripts/pack_xp_drivers_iso.py` automatically whenever `build/xp_3dfx_drivers.iso` is not yet built and `drivers_xp/` is present.
