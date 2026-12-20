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
echo  Install Altered Quibble + EfiThunk32to64 Dual-Boot Loader
echo ======================================================================
echo.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp000_UEFI_Shim_Update\install_quibble.ps1"
if %errorlevel% neq 0 (
    echo.
    echo [WARN] Failed to install Quibble onto the EFI System Partition.
    pause
    exit /b 1
)
echo.
echo ======================================================================
echo  SUCCESS! Installed non-destructively alongside Windows Boot Manager:
echo    - \EFI\quibble\quibble.efi         (Altered 64-bit Quibble loader)
echo    - \EFI\quibble\drivers\ntfs.efi    (64-bit NTFS + WOF LZX driver)
echo    - \EFI\quibble\freeldr.ini         (Auto-detect USB/SSD Windows)
echo    - \EFI\quibble\quibble_ia32.efi    (Direct 32->64 Quibble launcher)
echo    - \EFI\BOOT\BOOTIA32.EFI           (3s menu: [1] Quibble [2] BootMgr)
echo ======================================================================
echo.
pause
