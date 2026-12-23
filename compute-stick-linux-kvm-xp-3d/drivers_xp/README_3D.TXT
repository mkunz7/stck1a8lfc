============================================================================
 XpLinux-3D — Hardware 3D & 2D Acceleration Disc
   * OpenGL (kjliew/qemu-3dfx mesapt)
   * 3Dfx Glide 1/2/3 (glidept + OpenGLide)
   * 3D DirectX 7/8/9 (WineD3D 1.8.7 -> OpenGL)
   * 2D DirectDraw 8-bit/16-bit Classics (cnc-ddraw v7.1.0.0 -> OpenGL/GDI)
============================================================================

This virtual CD-ROM is automatically attached inside Windows XP SP3:

1. INSTANT 3D TEST (no install needed):
   Double-click TEST_3D_GEARS.BAT on this CD drive to print the host Intel
   HD Graphics OpenGL renderer string and run spinning 3D OpenGL gears!

2. ONE-CLICK SYSTEM SETUP:
   Double-click INSTALL_3D_DRIVERS.BAT to install 3Dfx Glide (FXPTL.SYS +
   GLIDE/GLIDE2X/GLIDE3X.DLL) system-wide and copy OpenGL, DirectX 7/8/9,
   and 2D DirectDraw (cnc-ddraw) wrapper kits to C:\3DFX_WRAPPERS\.

3. PER-GAME OPENGL, DIRECTX 7/8/9 & 2D DIRECTDRAW SETUP:
   IMPORTANT: Never replace C:\WINDOWS\system32\opengl32.dll or ddraw.dll!
   * 3D DirectX 7/8/9 games: Drag the game folder, .exe, or Desktop .lnk
     shortcut onto ENABLE_3D_FOR_GAME.BAT.
   * 2D DirectDraw classics (StarCraft, Diablo, C&C, Age of Empires,
     Fallout): Drag the game folder, .exe, or .lnk shortcut onto
     ENABLE_2D_DDRAW_FOR_GAME.BAT (ENABLE_3D_FOR_GAME.BAT also auto-detects
     classic 2D titles and delegates automatically).
   * Remove per-game wrappers anytime via DISABLE_3D_FOR_GAME.BAT.

4. 3D FPS MOUSELOOK TIP:
   Press Ctrl+Alt+M at any time to toggle live between the 1:1 Desktop USB
   Tablet and Relative PS/2 Mouse (ideal for 360-degree FPS mouselook)!
============================================================================
