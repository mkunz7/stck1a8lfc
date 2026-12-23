@echo off
title XpLinux-3D — Windows XP SP3 3Dfx Glide, OpenGL, Direct3D & 2D DirectDraw Setup
echo ============================================================================
echo  Intel Compute Stick (STCK1A8LFC) — XpLinux-3D Guest Driver Setup
echo ============================================================================
echo.
echo [1/3] Installing 3Dfx Glide kernel mapper (FXPTL.SYS) + Glide 1/2/3 DLLs...
copy /Y "%~dp0GLIDE\fxptl.sys"   "%SystemRoot%\system32\drivers\fxptl.sys" >nul
copy /Y "%~dp0GLIDE\glide.dll"   "%SystemRoot%\system32\glide.dll" >nul
copy /Y "%~dp0GLIDE\glide2x.dll" "%SystemRoot%\system32\glide2x.dll" >nul
copy /Y "%~dp0GLIDE\glide3x.dll" "%SystemRoot%\system32\glide3x.dll" >nul
pushd "%~dp0GLIDE"
instdrv.exe
popd
echo.
echo [2/3] Creating C:\3DFX_WRAPPERS helper folder on C:\...
if not exist "C:\3DFX_WRAPPERS\OPENGL_ONLY" mkdir "C:\3DFX_WRAPPERS\OPENGL_ONLY"
if not exist "C:\3DFX_WRAPPERS\DIRECTX_TO_OPENGL" mkdir "C:\3DFX_WRAPPERS\DIRECTX_TO_OPENGL"
if not exist "C:\3DFX_WRAPPERS\CNC_DDRAW_2D" mkdir "C:\3DFX_WRAPPERS\CNC_DDRAW_2D"
if not exist "C:\3DFX_WRAPPERS\DEMO" mkdir "C:\3DFX_WRAPPERS\DEMO"
if not exist "C:\3DFX_WRAPPERS\DEMO\OPENGL_WINDOWED" mkdir "C:\3DFX_WRAPPERS\DEMO\OPENGL_WINDOWED"
if not exist "C:\3DFX_WRAPPERS\DEMO\DIRECTX_WINDOWED" mkdir "C:\3DFX_WRAPPERS\DEMO\DIRECTX_WINDOWED"
copy /Y "%~dp0OPENGL\opengl32.dll"              "C:\3DFX_WRAPPERS\OPENGL_ONLY\" >nul
copy /Y "%~dp0OPENGL\xp3d_unfreeze.exe"         "C:\3DFX_WRAPPERS\OPENGL_ONLY\" >nul
copy /Y "%~dp0OPENGL\xp3d_unfreeze.exe"         "%SystemRoot%\system32\xp3d_unfreeze.exe" >nul
copy /Y "%~dp0WINED3D_DX\*.dll"                 "C:\3DFX_WRAPPERS\DIRECTX_TO_OPENGL\" >nul
copy /Y "%~dp0CNC_DDRAW_2D\ddraw.dll"           "C:\3DFX_WRAPPERS\CNC_DDRAW_2D\" >nul
copy /Y "%~dp0CNC_DDRAW_2D\opengl32.dll"        "C:\3DFX_WRAPPERS\CNC_DDRAW_2D\" >nul
copy /Y "%~dp0CNC_DDRAW_2D\*.ini"               "C:\3DFX_WRAPPERS\CNC_DDRAW_2D\" >nul
if exist "%~dp0CNC_DDRAW_2D\Shaders\*" xcopy /E /I /Y /Q "%~dp0CNC_DDRAW_2D\Shaders" "C:\3DFX_WRAPPERS\CNC_DDRAW_2D\Shaders" >nul
copy /Y "%~dp0DEMO\*.*"                         "C:\3DFX_WRAPPERS\DEMO\" >nul
copy /Y "%~dp0DEMO\OPENGL_WINDOWED\*.*"         "C:\3DFX_WRAPPERS\DEMO\OPENGL_WINDOWED\" >nul
copy /Y "%~dp0DEMO\DIRECTX_WINDOWED\*.*"        "C:\3DFX_WRAPPERS\DEMO\DIRECTX_WINDOWED\" >nul
copy /Y "%~dp0ENABLE_3D_FOR_GAME.BAT"           "C:\3DFX_WRAPPERS\" >nul
copy /Y "%~dp0ENABLE_2D_DDRAW_FOR_GAME.BAT"     "C:\3DFX_WRAPPERS\" >nul
copy /Y "%~dp0DISABLE_3D_FOR_GAME.BAT"          "C:\3DFX_WRAPPERS\" >nul
echo.
echo [3/3] Done! How to accelerate games in Windows XP:
echo   * 3Dfx Glide games : Work system-wide automatically right now!
echo   * OpenGL games     : Copy C:\3DFX_WRAPPERS\OPENGL_ONLY\opengl32.dll
echo                        into the game's .exe folder (do NOT overwrite System32!).
echo   * 3D DirectX 7/8/9 : Drag the game folder, .exe, or Desktop .lnk shortcut
echo                        onto C:\3DFX_WRAPPERS\ENABLE_3D_FOR_GAME.BAT.
echo   * 2D DirectDraw    : Drag 8-bit/16-bit classics (StarCraft, Diablo, C^&C, AoE)
echo                        onto C:\3DFX_WRAPPERS\ENABLE_2D_DDRAW_FOR_GAME.BAT
echo                        (ENABLE_3D_FOR_GAME.BAT also auto-detects these!).
echo.
echo Launching 3D OpenGL Gears test to verify hardware acceleration...
"C:\3DFX_WRAPPERS\DEMO\wglgears.exe" -info
pause
