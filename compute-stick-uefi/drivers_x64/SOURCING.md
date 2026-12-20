# How We Sourced the 64-Bit Windows 10/11 WHQL Drivers for the `STCK1A8LFC`

Intel **never released a 64-bit Windows driver pack** for the 1st-Gen Bay Trail-T Intel Compute Sticks (`STCK1A8LFC` 1 GB Ubuntu edition and `STCK1A32WFC` 2 GB Windows 8.1/10 edition)—both models officially shipped only with 32-bit (`x86`) Windows drivers because Intel paired them with 32-bit IA32 UEFI firmware.

When you first boot 64-bit Windows 10 (`Tiny10 x64`) or Windows 11 on the `STCK1A8LFC`, Device Manager greets you with **14 `Unknown device` / `PCI Encryption/Decryption Controller` warnings**, `Microsoft Basic Display Adapter` (unaccelerated graphics, no HDMI audio), and **completely invisible Wi-Fi and Bluetooth** (they do not even appear as unknown devices!).

Every driver in this `drivers_x64/` folder is an **unmodified, Microsoft WHQL-authenticode-signed (`NTamd64`) binary** (`bcdedit testsigning` is **NOT** required) sourced by cross-referencing the stick's exact ACPI, PCI, HDAUDIO, and SDIO Hardware IDs against **64-bit Bay Trail-T (`Atom Z3735F` / `Z3775` / `Z3795`) Windows 10 OEM driver submissions** published on the **Microsoft Update Catalog (`catalog.update.microsoft.com`)** and **Intel Download Center**.

---

## 1. The Hidden Bus Dependency Chain (Why Wi-Fi & Bluetooth Were Invisible)

On desktop PCs, Wi-Fi sits on PCIe and Bluetooth sits on USB—both self-enumerating at boot. On the Bay Trail-T `STCK1A8LFC` SoC, they sit behind a multi-layer ACPI bus & power dependency tree:

```mermaid
flowchart LR
    MBI["ACPI\\INT33BD<br/>IOSF-Sideband MBI"] --> I2C["ACPI\\80860F41 (I2C5)<br/>Intel Serial IO I2C ES2"]
    GPIO["ACPI\\INT33FC + INT0002<br/>Intel Serial IO GPIO"] --> PMIC["ACPI\\INT33F4 (REV_0003)<br/>X-Powers AXP288 PMIC"]
    I2C --> PMIC
    PMIC -->|"Switches SDIO _PS0 Rail"| WIFI["SD\\VID_024C&PID_B723<br/>Realtek RTL8723BS 802.11n Wi-Fi"]
    UART["ACPI\\80860F0A (UART1)<br/>Intel Serial IO HS-UART"] --> BT["ACPI\\VEN_OBDA&DEV_8723<br/>Realtek RTL8723BS Bluetooth 4.0"]
    GPU["PCI\\VEN_8086&DEV_0F31<br/>Intel HD Graphics Gen7"] --> HDMI["HDAUDIO\\VEN_8086&DEV_2882<br/>Intel Display Audio (HDMI)"]
```

1. **Wi-Fi (`SD\VID_024C&PID_B723`)** is physically unpowered until the **X-Powers `AXP288` PMIC (`ACPI\INT33F4`)** executes the SDIO slot's `_PS0` ACPI power-on OpRegion method over **I2C Controller #5 (`ACPI\80860F41`)** and **GPIO (`ACPI\INT33FC`)** + **MBI (`ACPI\INT33BD`)**.
2. **Bluetooth (`ACPI\VEN_OBDA&DEV_8723`)** is wired to **High-Speed UART #1 (`ACPI\80860F0A`)** rather than USB, so Windows only discovers it once `iaiouart.sys` initializes the LPSS UART controller.
3. **HDMI Audio (`HDAUDIO\FUNC_01&VEN_8086&DEV_2882`)** is enumerated dynamically by the **Intel Gen7 Display Driver (`igdkmd64.sys`)** rather than a standalone PCI HDA controller.

---

## 2. The Crucial `AXP288` PMIC `_HRV` Discovery (`REV_0002` vs. `REV_0003`)

Searching the Microsoft Update Catalog for `ACPI\VEN_INT&DEV_33F4` revealed a subtle trap:
* Every `REV_0002` package on Windows Update (`20782949`, `20795165`) is **32-bit `NTx86` only**!
* Every **64-bit `NTamd64`** X-Powers `AXP288` PMIC package signed by Microsoft (`pmic.inf`, `604.10146.2656.7129`—shipped for 64-bit Bay Trail / Cherry Trail systems like the 4 GB LattePanda and Lenovo 64-bit tablets) matches **`ACPI\VEN_INT&DEV_33F4&REV_0003`** (`_HRV = 0x03`), whereas the `STCK1A8LFC`'s stock 32-bit DSDT reports `Name (_HRV, 0x02)`.
* **How we kept 100% WHQL Signing:** If you edit `pmic.inf` to change `REV_0003` -> `REV_0002`, you break `pmic.cat`'s Microsoft digital signature (which Windows 10/11 64-bit Kernel-Mode Code Signing blocks unless Test Signing is forced). Inspecting the `PMIC.sys` (`604.10146.2656.7129`) binary strings confirmed the driver handles the `AXP288` I2C OpRegion identically and does not branch on `_HRV`. Instead of breaking the `.cat` signature, all three of our custom UEFI bootloaders (`BayTrailWin64Shim`, `EfiThunk32to64.efi`, and `Standalone Quibble`) **patch the 1-byte `PMI1._HRV` in the in-memory ACPI `DSDT` from `0x02` to `0x03` at boot**—so the unmodified, Microsoft-signed `pmic.inf` binds cleanly out of the box!

---

## 3. Exact Provenance & Download URLs for All 12 Signed Packages

Every CAB/ZIP below can be independently downloaded and verified using [`fetch_drivers_x64.py`](./fetch_drivers_x64.py) (`cabextract` + `bsdtar`) and inspected with `signtool verify /pa /c <file.cat> <file.sys>`.

### `01_Platform_SoC_Bus_PMIC/` — Bay Trail-T LPSS Serial IO, MBI, & X-Powers PMIC

| Subfolder | Hardware ID(s) | INF & `DriverVer` | Upstream Source & Hash-Pinned Direct URL |
| :--- | :--- | :--- | :--- |
| `01_I2C_80860F41` | `ACPI\VEN_8086&DEV_0F41` (×5 controllers) | `iaioi2ce.inf`<br/>`604.10135.1001.53001` (`03/23/2015`) | **Microsoft Update Catalog** (`UpdateID: e0b028e2-fda4-4f8c-8af0-c4146216b348`)<br/>`https://catalog.s.download.windowsupdate.com/c/msdownload/update/driver/drvs/2015/09/20742789_64a16622a94fd94839f920c08706772cd2a570ec.cab` |
| `02_GPIO_INT33FC` | `ACPI\VEN_INT&DEV_33FC` (×3 GPIO banks) | `iaiogpioe.inf`<br/>`604.10135.1001.55518` (`05/20/2015`) | **Microsoft Update Catalog** (*Intel Serial IO GPIO Controller — Bay Trail x64*)<br/>`https://catalog.s.download.windowsupdate.com/c/msdownload/update/driver/drvs/2015/09/20742781_c58be0842d4661cd62b8a2340600e25b0219a7aa.cab` |
| `03_VirtGPIO_INT0002` | `ACPI\VEN_INT&DEV_0002` | `iaiogpiovirtual.inf`<br/>`604.10135.1001.55518` (`05/20/2015`) | **Microsoft Update Catalog** (*Intel Virtual GPIO Controller — x64*)<br/>`https://catalog.s.download.windowsupdate.com/c/msdownload/update/driver/drvs/2015/09/20738305_434b9a2872975459d23a68ee224d22595b545655.cab` |
| `04_UART_80860F0A` | `ACPI\VEN_8086&DEV_0F0A` (×2 HS-UARTs) | `iaiouart.inf`<br/>`604.10135.1001.53001` (`03/23/2015`) | **Microsoft Update Catalog** (*Intel Serial IO UART Controller — Bay Trail x64*)<br/>`https://catalog.s.download.windowsupdate.com/d/msdownload/update/driver/drvs/2015/09/20738311_e53a320a5bac893ec3545f344eac7791338f06b4.cab` |
| `05_MBI_INT33BD` | `ACPI\VEN_INT&DEV_33BD` | `MBI.inf`<br/>`604.10146.2655.6883` (`10/29/2015`) | **Microsoft Update Catalog** (*Intel Sideband Fabric MBI Device — x64*)<br/>`https://catalog.s.download.windowsupdate.com/d/msdownload/update/driver/drvs/2016/08/20908466_939e61831b6c6343c0fce8c8f6be1fdb874cb2a7.cab` |
| `06_PMIC_AXP288_INT33F4` | `ACPI\VEN_INT&DEV_33F4&REV_0003` | `pmic.inf`<br/>`604.10146.2656.7129` (`11/05/2015`) | **Microsoft Update Catalog** (*Intel / X-Powers AXP288 PMIC — x64*)<br/>`https://catalog.s.download.windowsupdate.com/c/msdownload/update/driver/drvs/2021/04/pmic.inf_e38e_02e6d145cf81086f0bba8547f6c4aff7881e9a8f.cab` |

### `02_TXE_Security/` — Intel Trusted Execution Engine (Bay Trail SEC)

| Subfolder | Hardware ID(s) | INF & `DriverVer` | Upstream Source & Hash-Pinned Direct URL |
| :--- | :--- | :--- | :--- |
| `01_TXE_8086_0F18` | `PCI\VEN_8086&DEV_0F18` | `TXEI.inf`<br/>`2.0.0.1094` (`09/21/2015`) | **Microsoft Update Catalog** (*Intel Trusted Execution Engine Interface — Bay Trail x64*)<br/>`https://catalog.s.download.windowsupdate.com/d/msdownload/update/driver/drvs/2021/05/txei.inf_3114b_86d2036b6208a0fe9896aac300ed587068e0431f.cab` |

### `03_Graphics_HDMI_Audio/` — ValleyView Gen7 GPU, HDMI Audio, & SST DSP

| Subfolder | Hardware ID(s) | INF & `DriverVer` | Upstream Source & Hash-Pinned Direct URL |
| :--- | :--- | :--- | :--- |
| `01_Intel_HD_Graphics_Gen7` | `PCI\VEN_8086&DEV_0F31` (`SUBSYS_20618086`) | `igdlh64.inf`<br/>`10.18.10.5161` (`08/06/2020`) | **Intel Download Center** (*Intel® Graphics Driver `15.33.53.5161` for Windows 10 64-Bit — final Gen7 Bay Trail WHQL release, `Graphics/` directory*)<br/>`https://downloadmirror.intel.com/29969/a08/win64_15.33.53.5161.zip` |
| `02_Intel_Display_Audio_HDMI` | `HDAUDIO\FUNC_01&VEN_8086&DEV_2882` | `IntcDAud.inf`<br/>`6.16.0.3208` (`10/08/2018`) | **Microsoft Update Catalog** (*Intel Display Audio `2882` — ValleyView HDMI x64*; note that `15.33.53.5161`'s bundled `DisplayAudio` omitted `DEV_2882` on x64, so we sourced the dedicated signed `6.16.0.3208` `DEV_2882` CAB separately)<br/>`https://catalog.s.download.windowsupdate.com/c/msdownload/update/driver/drvs/2019/04/intcdaud.fa08_4eebec957282a5db241289bbbc16d75037f214ff.cab` |
| `03_Intel_SST_Audio_80860F28` | `ACPI\VEN_8086&DEV_0F28` | `isstrtc.inf`<br/>`604.10135.2747.36508` (`06/08/2015`) | **Microsoft Update Catalog** (*Intel Smart Sound Technology LPE Audio DSP — Bay Trail x64*)<br/>`https://catalog.s.download.windowsupdate.com/c/msdownload/update/driver/drvs/2018/03/isstrtc_x64_new_5647e3388e54eabb434350859161356788a09afc.cab` |

### `04_WiFi_Bluetooth_RTL8723BS/` — Realtek `RTL8723BS` SDIO Wi-Fi + UART Bluetooth 4.0

| Subfolder | Hardware ID(s) | INF & `DriverVer` | Upstream Source & Hash-Pinned Direct URL |
| :--- | :--- | :--- | :--- |
| `01_WiFi_RTL8723BS_SDIO` | `SD\VID_024C&PID_B723` | `netrtwlans.inf`<br/>`3009.0.6.101` (`10/31/2017`) | **Microsoft Update Catalog** (*Realtek RTL8723BS Wireless LAN 802.11n SDIO Network Adapter — Windows 10 x64*)<br/>`https://catalog.s.download.windowsupdate.com/d/msdownload/update/driver/drvs/2021/04/netrtwlans.inf_adb1_c7cae6df93ba4f9ddb800f32bbe38e41001b05e3.cab` |
| `02_Bluetooth_RTL8723BS_UART` | `ACPI\VEN_OBDA&DEV_8723` | `rtkuart.inf`<br/>`1.8.253.3` (`12/06/2017`) | **Microsoft Update Catalog** (*Realtek Bluetooth UART Bus Driver — `OBDA8723` Windows 10 x64*)<br/>`https://catalog.s.download.windowsupdate.com/c/msdownload/update/driver/drvs/2020/11/36b8d4be-7663-42f7-95f9-8df66317c910_176d703679d91305728cb162dc2886c1875ba84c.cab` |
