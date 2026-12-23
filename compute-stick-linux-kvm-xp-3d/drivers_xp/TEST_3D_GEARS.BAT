@echo off
title XpLinux-3D Hardware OpenGL 3.3 Verification (Mesa Intel HD Graphics Gen7)
echo ============================================================================
echo  XpLinux-3D — Querying Host OpenGL Renderer via qemu-3dfx mesapt...
echo ============================================================================
cd /d "%~dp0DEMO"
wglinfo.exe | findstr /I "GL_VENDOR GL_RENDERER GL_VERSION"
echo.
echo Launching hardware-accelerated 3D OpenGL Gears (close window or press Esc)...
wglgears.exe -info
pause
