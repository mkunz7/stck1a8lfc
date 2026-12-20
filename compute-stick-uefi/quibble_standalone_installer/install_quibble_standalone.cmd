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
echo  Install Dual-Mode Standalone Quibble (No EfiThunk / No BayTrailShim)
echo ======================================================================
echo.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0payload\install_quibble_standalone.ps1"
if %errorlevel% neq 0 (
    echo.
    echo [WARN] Failed to install Standalone Quibble onto the EFI System Partition.
    pause
    exit /b 1
)
echo.
echo ======================================================================
echo  SUCCESS! Installed Dual-Mode Standalone Quibble onto the ESP:
echo    - \EFI\BOOT\BOOTX64.EFI            (64-bit Quibble + Bay Trail ACPI)
echo    - \EFI\BOOT\BOOTIA32.EFI           (32-bit IA32 -> Win64 Quibble)
echo    - \EFI\BOOT\drivers_x64\ntfs.efi   (64-bit NTFS + LZX WOF driver)
echo    - \EFI\BOOT\drivers_ia32\ntfs.efi  (32-bit NTFS + LZX WOF driver)
echo    - \EFI\BOOT\freeldr.ini            (Auto-detect USB/SSD Windows)
echo    - \EFI\Backup_PreStandalone\       (Automatic backup of prior EFI)
echo ======================================================================
echo.
pause
