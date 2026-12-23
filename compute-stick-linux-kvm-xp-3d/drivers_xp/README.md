# Prebuilt 32-Bit Windows XP SP3 3D & 2D Acceleration Driver Suite (`drivers_xp/`)

This directory contains the complete, hardware-verified **32-bit Windows XP Professional SP3 (`NT 5.1`, `i686` + SSE2)** guest driver, wrapper, recovery, and diagnostic suite for **`XpLinux-3D`** (`qemu-system-i386` + [`kjliew/qemu-3dfx`](https://github.com/kjliew/qemu-3dfx) running on the Intel Compute Stick `STCK1A8LFC`'s Valleyview / Bay Trail Gen7 GPU via zero-X11 `SDL2 KMSDRM` + Mesa `crocus`).

At boot, `XpLinux-3D` attaches this tree inside Windows XP as the virtual CD-ROM **`XP3D_DRIVERS` (`D:\`)** (`xp_3dfx_drivers.iso`). We track the unpacked tree directly in Git (just like [`compute-stick-uefi/drivers_x64/`](../../compute-stick-uefi/drivers_x64/SOURCING.md)) so anyone can:
1. **Inspect or copy the prebuilt XP guest DLLs/tools immediately** without waiting for a full Alpine + QEMU `9.2.2` + MinGW-w64 cross-build,
2. **Repack `build/xp_3dfx_drivers.iso` in under 1 second** via `python3 scripts/pack_xp_drivers_iso.py`, or
3. **Rebuild every binary from source** via `./build_all.sh` (see [`scripts/build_appliance_3d.sh`](../scripts/build_appliance_3d.sh) Step 3 and [`3dfixes.md`](../3dfixes.md)).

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
| **`OPENGL/opengl32.dll`**<br/>*(also staged in `DEMO/`, `WINED3D_DX/`, `CNC_DDRAW_2D/`)* | Per-game OpenGL 1.x–4.2 hardware pass-through ICD/wrapper (`WRAPGL32` -> QEMU `mesapt`) | **[`kjliew/qemu-3dfx`](https://github.com/kjliew/qemu-3dfx)** (`wrappers/mesa/src/wrapgl32.c`, **GPL-2.0+**), cross-compiled with `i686-w64-mingw32-gcc -mcrtdll=msvcrt-os -march=pentium4 -msse2` plus three `XpLinux-3D` patches (`PYWRAP` in `scripts/build_appliance_3d.sh`):<br/>1. **`xp3d_cap_ue1_extensions()`**: Caps `GL_EXTENSIONS` to `<= 512` bytes for pre-2003 Unreal Engine 1 `OpenGLDrv.dll` callers (fixes 1024-`TCHAR` stack overflow) while keeping full extensions for `wined3d.dll`.<br/>2. **`g_xp3d_native_gl_owned`**: Prevents `WineD3D` `ddraw.dll` from clobbering `WRAPGL32` state when loaded alongside `OpenGLDrv.dll` in the same UE1 process.<br/>3. **`xp3d_arm_orphan_watchdog()`**: Spawns `xp3d_unfreeze.exe --watch` (`CREATE_NO_WINDOW`, 0% CPU) on context creation and signals clean exit on `DLL_PROCESS_DETACH` so `TerminateProcess` / `taskkill /F` never freezes HDMI on the last 3D frame. |
| **`OPENGL/xp3d_unfreeze.exe`**<br/>*(also installed to `C:\WINDOWS\system32\xp3d_unfreeze.exe`)* | Instant manual or automatic (`--watch <pid> <evt>`) KMSDRM 3D-to-2D unfreeze helper | **First-party (`src/win32_tests/xp3d_unfreeze.c`, GPL-3.0)**. Loads `WRAPGL32` `opengl32.dll`, runs a hidden `16x16` `WS_POPUP` WGL purge/delete cycle, and invokes `FreeLibrary` (`0xD0` `FiniMESAGL`) to unpause QEMU's 2D `SDL_Renderer` within ~100 ms of an abnormal 3D process kill. |
| **`OPENGL/wglinfo.exe`**, **`DEMO/wglgears.exe`** | Prints host `GL_VENDOR` / `GL_RENDERER` (`Mesa Intel(R) HD Graphics (BYT)`) and runs spinning 3D gears | **[`kjliew/qemu-3dfx`](https://github.com/kjliew/qemu-3dfx)** (`wrappers/mesa/src/wglinfo.c`, `wrappers/mesa/demos/wglgears.c`, **GPL-2.0+ / Public Domain Mesa Gears**), built for `NT 5.1` `msvcrt.dll`. |
| **`GLIDE/fxptl.sys`**, **`fxmemmap.vxd`**, **`instdrv.exe`**, **`glide.dll`**, **`glide2x.dll`**, **`glide3x.dll`** | System-wide 3dfx Voodoo Graphics (`SST-1`) kernel physical-memory mapper & Glide 1.x / 2.x / 3.x pass-through DLLs | **[`kjliew/qemu-3dfx`](https://github.com/kjliew/qemu-3dfx)** (`wrappers/3dfx/`, **GPL-2.0+ / 3dfx Glide General Public License**), paired with host `libglide2x.so` (`src/openglide_sdl2_qemu.cpp`). Note: Voodoo1 `SST-1` supports Z-buffered 3D up to **`640x480`** fullscreen. |
| **`WINED3D_DX/ddraw.dll`**, **`d3d8.dll`**, **`d3d9.dll`**, **`wined3d.dll`**, **`libwine.dll`** *(+ Vista+ `d3d10*.dll`/`d3d11.dll`/`dxgi.dll` from upstream archive)* | Translates 16/32-bit 3D DirectDraw 7, Direct3D 7, Direct3D 8, and Direct3D 9 calls into OpenGL (`opengl32.dll` -> `mesapt`) | **[WineHQ / Federico Dossena `WineD3DForWindows_1.8.7.zip`](https://fdossena.com/?p=wined3d/index.frag)** (**LGPL-2.1+**, SHA-256 `1c6faa4c41c8c3a050689d3dc32b8b419fc4ed1bacb22f02b6f6bd1fc77da513`) — the final WineD3D branch maintaining native Windows XP SP3 compatibility (`ENABLE_3D_FOR_GAME.BAT` installs `ddraw.dll`, `d3d8.dll`, `d3d9.dll`, `wined3d.dll`, `libwine.dll`, and `opengl32.dll` per game). |
| **`CNC_DDRAW_2D/ddraw.dll`**, **`ddraw.ini`**, **`ddraw_opengl.ini`**, **`ddraw_gdi.ini`**, **`Shaders/`** | Translates 8-bit (`256-color`) & 16-bit 2D DirectDraw classics (*StarCraft*, *Diablo*, *Warcraft II*, *C&C*, *Age of Empires*, *Fallout*) to 4:3-pillarboxed GDI or OpenGL | **[`FunkyFr3sh/cnc-ddraw` `v7.1.0.0`](https://github.com/FunkyFr3sh/cnc-ddraw)** (**MIT License**, source SHA-256 `25f910ddee138f3fbed7584ddd88239d1c9bec326cb5a993df3b7a96aa8b57b1`) recompiled from source for XP SP3 with **[`patches/cnc-ddraw-starcraft-briefing-palette.patch`](../patches/cnc-ddraw-starcraft-briefing-palette.patch)** (fixes `cnc-ddraw#415`/`#510` where `Smackw32.dll`'s empty GDI `RealizePalette` turned *StarCraft*'s Episode 1 Mission Briefing and cursor black; includes GLSL upscaling shaders under MIT/GPL-compatible upstream terms). |
| **`DEMO/OPENGL_WINDOWED/wgl_window_test.exe`**<br/>**`DEMO/DIRECTX_WINDOWED/d3d7_window_test.exe`**<br/>**`DEMO/DIRECTX_WINDOWED/d3d9_window_test.exe`** | Self-contained `640x480` windowed/fullscreen regression tests (`--stress-probe`, `--ext-test`, `--frames N`, `--log <file>`) | **First-party (`src/win32_tests/*.c`, GPL-3.0)**. Tests WineD3D-style multi-context WGL probes, DirectX 7 (`DirectDrawCreateEx` + `IID_IDirect3D7` HW T&L), and Direct3D 9 (`HW_VP`) without needing commercial game binaries. Press **`ESC`** (or **`Alt+F4`**) to close cleanly on KMSDRM. |
| **`INSTALL_3D_DRIVERS.BAT`**, **`ENABLE_3D_FOR_GAME.BAT`**, **`ENABLE_2D_DDRAW_FOR_GAME.BAT`**, **`DISABLE_3D_FOR_GAME.BAT`**, **`TEST_3D_GEARS.BAT`** | One-click XP installer & drag-and-drop per-game wrapper scripts (`.lnk` shortcut resolution, protected-folder guards, 2D game auto-detection) | **First-party (`scripts/build_appliance_3d.sh`, GPL-3.0)**. |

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

## 4. Repacking `build/xp_3dfx_drivers.iso` Standalone

If you customize a `.BAT` script, `.ini` profile, or guest DLL in `drivers_xp/` (or cloned this repo and want `build/xp_3dfx_drivers.iso` immediately without running `./build_all.sh`), run:

```bash
cd compute-stick-linux-kvm-xp-3d
python3 scripts/pack_xp_drivers_iso.py
```

`copy_to_usb.sh` also invokes `scripts/pack_xp_drivers_iso.py` automatically whenever `build/xp_3dfx_drivers.iso` is not yet built and `drivers_xp/` is present.
