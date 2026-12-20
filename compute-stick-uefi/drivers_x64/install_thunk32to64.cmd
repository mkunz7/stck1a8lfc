@echo off
setlocal EnableExtensions

net session >nul 2>&1
if %errorlevel% neq 0 (
    echo [*] Requesting Administrator privileges...
    powershell -NoProfile -ExecutionPolicy Bypass -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
    exit /b
)

cd /d "%~dp0"
echo ======================================================================
echo  Install EfiThunk32to64 (\EFI\BOOT\BOOTIA32.EFI) onto TINY10EFI
echo ======================================================================
echo.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp000_UEFI_Shim_Update\update_shim.ps1"
if %errorlevel% neq 0 (
    echo.
    echo [WARN] Failed to install BOOTIA32.EFI.
    pause
    exit /b 1
)
echo.
echo ======================================================================
echo  SUCCESS! Your USB SSD can now boot 64-bit Windows 10 in EITHER mode:
echo    - Windows 8.1/10 32-bit BIOS mode -> via \EFI\BOOT\BOOTIA32.EFI
echo    - Ubuntu 14.04   64-bit BIOS mode -> via \EFI\BOOT\BOOTX64.EFI
echo.
echo  To test 32-bit UEFI mode: reboot, press F2 for BIOS Setup, switch
echo  OS Selection to "Windows 8.1 / 10 32-bit", press F10 to Save, then
echo  press F10 to boot from your USB SSD!
echo ======================================================================
echo.
choice /C YN /M "Reboot now so you can press F2 and switch BIOS to 32-bit mode"
if errorlevel 2 goto :EOF
shutdown /r /t 4 /c "Rebooting - press F2 to switch BIOS to Windows 32-bit mode..."
