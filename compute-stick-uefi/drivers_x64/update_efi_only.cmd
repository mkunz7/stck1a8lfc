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
echo  STCK1A8LFC - Update BayTrailWin64Shim (BOOTX64.EFI) on TINY10EFI
echo ======================================================================
echo.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp000_UEFI_Shim_Update\update_shim.ps1"
if %errorlevel% neq 0 (
    echo.
    echo [WARN] EFI update returned an error. Please take a photo of this window.
    pause
    exit /b 1
)
echo.
echo ======================================================================
echo  BOOTX64.EFI is updated! All 12 WHQL drivers were already installed.
echo  Reboot now (and press F10 to select your USB SSD) to finish!
echo ======================================================================
echo.
choice /C YN /M "Reboot Windows now"
if errorlevel 2 goto :EOF
shutdown /r /t 4 /c "Rebooting with updated BOOTX64.EFI..."
