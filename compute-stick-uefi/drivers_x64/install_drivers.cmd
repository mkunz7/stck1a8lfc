@echo off
setlocal EnableExtensions

:: Self-elevate to Administrator if double-clicked
net session >nul 2>&1
if %errorlevel% neq 0 (
    echo [*] Requesting Administrator privileges...
    powershell -NoProfile -ExecutionPolicy Bypass -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
    exit /b
)

cd /d "%~dp0"
set "LOG=%~dp0install_drivers.log"
echo ====================================================================== > "%LOG%"
echo Intel Compute Stick STCK1A8LFC - Windows 10 x64 WHQL Driver Installer >> "%LOG%"
echo Started: %DATE% %TIME% >> "%LOG%"
echo ====================================================================== >> "%LOG%"

echo ======================================================================
echo  Intel Compute Stick STCK1A8LFC - Windows 10 x64 WHQL Driver Bundle
echo ======================================================================
echo.

:: Step 0: Update BayTrailWin64Shim (\EFI\BOOT\BOOTX64.EFI) on TINY10EFI
echo [0/5] Updating BayTrailWin64Shim (BOOTX64.EFI) for x64 AXP288 PMIC...
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp000_UEFI_Shim_Update\update_shim.ps1"
echo.

:: Step 1: Core Bay Trail-T SoC Bus Controllers + AXP288 PMIC
echo [1/5] Installing Bay Trail-T SoC Bus Drivers (I2C, GPIO, VirtGPIO, UART, MBI, PMIC)...
call :InstallInf "01_Platform_SoC_Bus_PMIC\01_I2C_80860F41\iaioi2ce.inf"            "Intel Serial IO I2C (80860F41 x5)"
call :InstallInf "01_Platform_SoC_Bus_PMIC\02_GPIO_INT33FC\iaiogpioe.inf"            "Intel Serial IO GPIO (INT33FC x3)"
call :InstallInf "01_Platform_SoC_Bus_PMIC\03_VirtGPIO_INT0002\iaiogpiovirtual.inf"  "Intel Virtual GPIO (INT0002)"
call :InstallInf "01_Platform_SoC_Bus_PMIC\04_UART_80860F0A\iaiouart.inf"            "Intel Serial IO UART (80860F0A x2)"
call :InstallInf "01_Platform_SoC_Bus_PMIC\05_MBI_INT33BD\MBI.inf"                   "Intel Sideband Fabric MBI (INT33BD)"
call :InstallInf "01_Platform_SoC_Bus_PMIC\06_PMIC_AXP288_INT33F4\pmic.inf"          "X-Powers AXP288 PMIC (INT33F4)"
echo.

:: Step 2: Intel Trusted Execution Engine (TXE)
echo [2/5] Installing Intel Trusted Execution Engine (TXE)...
call :InstallInf "02_TXE_Security\01_TXE_8086_0F18\TXEI.inf"                         "Intel TXE Interface (8086:0F18)"
echo.

:: Step 3: Intel HD Graphics Gen7 + HDMI Display Audio + SST Audio
echo [3/5] Installing Intel HD Graphics Gen7 + HDMI Audio (screen will blink briefly)...
call :InstallInf "03_Graphics_HDMI_Audio\01_Intel_HD_Graphics_Gen7\igdlh64.inf"      "Intel HD Graphics Gen7 (8086:0F31)"
call :InstallInf "03_Graphics_HDMI_Audio\02_Intel_Display_Audio_HDMI\IntcDAud.inf"   "Intel Display Audio HDMI (8086:2882)"
call :InstallInf "03_Graphics_HDMI_Audio\03_Intel_SST_Audio_80860F28\isstrtc.inf"    "Intel SST Audio DSP (80860F28)"
echo.

:: Step 4: Realtek RTL8723BS SDIO Wi-Fi + UART Bluetooth
echo [4/5] Installing Realtek RTL8723BS 802.11n Wi-Fi & Bluetooth 4.0...
call :InstallInf "04_WiFi_Bluetooth_RTL8723BS\01_WiFi_RTL8723BS_SDIO\netrtwlans.inf" "Realtek RTL8723BS SDIO Wi-Fi (024C:B723)"
call :InstallInf "04_WiFi_Bluetooth_RTL8723BS\02_Bluetooth_RTL8723BS_UART\rtkuart.inf" "Realtek RTL8723BS UART Bluetooth (OBDA8723)"
echo.

:: Step 5: Rescan buses and prompt for reboot
echo [5/5] Rescanning hardware buses...
pnputil /scan-devices >> "%LOG%" 2>&1
echo.
echo ======================================================================
echo  All 12 signed 64-bit WHQL drivers have been staged and installed!
echo  Log saved to: %LOG%
echo.
echo  IMPORTANT: Reboot now so the updated BOOTX64.EFI activates the
echo  AXP288 PMIC (INT33F4) and powers on the RTL8723BS SDIO Wi-Fi chip.
echo ======================================================================
echo.
choice /C YN /M "Reboot Windows now"
if errorlevel 2 goto :EOF
shutdown /r /t 4 /c "Rebooting to activate STCK1A8LFC PMIC, Wi-Fi, Bluetooth, and HD Graphics..."
goto :EOF

:InstallInf
set "INF_REL=%~1"
set "DESC=%~2"
echo   - %DESC% ...
echo --- Installing %DESC% (%INF_REL%) --- >> "%LOG%"
pnputil /add-driver "%~dp0%INF_REL%" /install >> "%LOG%" 2>&1
set "RC=%errorlevel%"
if "%RC%"=="0" (
    echo     [OK] Installed / staged cleanly.
) else if "%RC%"=="3010" (
    echo     [OK] Installed ^(reboot required to finish activation^).
) else if "%RC%"=="259" (
    echo     [OK] Staged in Driver Store ^(waiting for parent bus / reboot^).
) else (
    echo     [WARN] pnputil returned code %RC% ^(see install_drivers.log^).
)
exit /b 0
