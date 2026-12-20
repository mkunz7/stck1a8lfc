Intel Compute Stick STCK1A8LFC (Bay Trail-T Atom Z3735F)
Windows 10 64-Bit (NTamd64) Verified WHQL Offline Driver Bundle
================================================================

Quick Install:
--------------
1. Copy the entire `drivers_x64` folder to a USB drive (or directly onto the
   Windows-To-Go USB SSD).
2. Boot Tiny10 x64 on the Compute Stick and double-click `install_drivers.cmd`
   (accept the Administrator prompt).
3. Press `Y` at the end to reboot once. On reboot, the updated `BOOTX64.EFI`
   exposes `PMI1._HRV = 0x03`, allowing the signed 64-bit X-Powers AXP288 PMIC
   driver (`pmic.inf`) to power up the SDIO slot and automatically bind the
   pre-staged Realtek RTL8723BS Wi-Fi driver alongside HD Graphics, HDMI Audio,
   and Bluetooth 4.0.

Optional:
---------
- Run `expand_c_drive_to_full_ssd.cmd` inside Windows if you want to expand `C:`
  from 11.7 GB to the full capacity of your 240 GB USB SSD.

Included Signed 64-Bit WHQL Packages:
-------------------------------------
00_UEFI_Shim_Update/BOOTX64.EFI
  - BayTrailWin64Shim (updated with PMI1 INT33F4 _HRV 0x02 -> 0x03)
01_Platform_SoC_Bus_PMIC/
  - 01_I2C_80860F41          : iaioi2ce.inf (604.10135.1001.53001) - 5x I2C Controllers
  - 02_GPIO_INT33FC          : iaiogpioe.inf (604.10135.1001.55518) - 3x GPIO Controllers
  - 03_VirtGPIO_INT0002      : iaiogpiovirtual.inf (604.10135.1001.55518) - Virtual GPIO
  - 04_UART_80860F0A         : iaiouart.inf (604.10135.1001.53001) - 2x HS-UART Controllers
  - 05_MBI_INT33BD           : MBI.inf (604.10146.2655.6883) - Sideband Fabric MBI
  - 06_PMIC_AXP288_INT33F4   : pmic.inf (604.10146.2656.7129) - X-Powers AXP288 PMIC
02_TXE_Security/
  - 01_TXE_8086_0F18         : TXEI.inf (2.0.0.1094) - Trusted Execution Engine
03_Graphics_HDMI_Audio/
  - 01_Intel_HD_Graphics_Gen7: igdlh64.inf (10.18.10.5161) - Intel HD Graphics (PCI\VEN_8086&DEV_0F31)
  - 02_Intel_Display_Audio_HDMI: IntcDAud.inf (6.16.0.3208) - HDMI Display Audio (8086:2882)
  - 03_Intel_SST_Audio_80860F28: isstrtc.inf (604.10135.2747.36508) - Intel SST Audio DSP
04_WiFi_Bluetooth_RTL8723BS/
  - 01_WiFi_RTL8723BS_SDIO   : netrtwlans.inf (3009.0.6.101) - Realtek RTL8723BS Wi-Fi (SD\VID_024C&PID_B723)
  - 02_Bluetooth_RTL8723BS_UART: rtkuart.inf (1.8.253.3) - Realtek RTL8723BS Bluetooth (ACPI\VEN_OBDA&DEV_8723)
