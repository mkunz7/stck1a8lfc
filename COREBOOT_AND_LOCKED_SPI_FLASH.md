# Locked SPI Flash, External `1.8V` Hardware Flashing, and Why We Didn't Flash `coreboot` or TianoCore `Vlv2TbltDevicePkg`

A natural first question when looking at everything in this repository—`BayTrailWin64Shim`, `EfiThunk32to64.efi`, Thunk-Less `32 -> 64` `Quibble`, and our bare-metal `XpVtx.efi` VT-x hypervisor—is:

> *"Why not just re-flash the Intel Compute Stick's BIOS with TianoCore EDK II's open-source Bay Trail UEFI (`Vlv2TbltDevicePkg`) or `coreboot` + `SeaBIOS`?"*

Here is the hardware breakdown of how the `STCK1A8LFC` locks down its onboard SPI flash, why bypassing that lock requires cracking open the stick and attaching an external `1.8V` hardware programmer, how both **TianoCore EDK II (`Vlv2TbltDevicePkg`)** and **`coreboot` (with native Bay Trail DRAM init)** fit into the picture, and why our pure boot-time UEFI/VT-x architectures ended up achieving **more** than a BIOS re-flash with zero brick risk.

---

## 1. How the Stock `STCK1A8LFC` Bootloader Locks Out Software Flashing

On our stick (board `STCK1A8LFC` rev `H67494-302`, running Intel/AMI Aptio V BIOS `FCBYT10H.86A.0040.2019.0620.2018`), you **cannot** flash a modified BIOS image or `coreboot` ROM from Linux (`flashrom -p internal`) or from the UEFI Shell:

1. **Hardware SPI Controller Lock-Down (`PCI 00:1f.0` / `8086:0F1C`, `SBASE = 0xFED01000`):**
   Before exiting the DXE phase and handing control to any bootloader (`BOOTX64.EFI` / `BOOTIA32.EFI`), Intel's firmware locks the Bay Trail SPI controller registers mapped at `0xFED01000`:
   * **`BCR` (`BIOS Control Register` — `BIOSWE = 0`, `BLE = 1`, `SMM_BWP = 1`):** `SMM_BWP` (*SMM BIOS Write Protect*) restricts all SPI BIOS-region writes exclusively to processors executing inside **System Management Mode (`SMM`)**. Because `BLE` (*BIOS Lock Enable*) is latched (`1`), any attempt by the OS or an EFI app to set `BIOSWE = 1` immediately fires a synchronous hardware `SMI#`, trapping into Intel's SMM handler which clears `BIOSWE` back to `0`.
   * **`HSFS.FLOCKDN = 1` & Protected Range Registers (`PR0`–`PR4`):** Hardware-locks the SPI Flash Configuration and Protected Range registers until the next full cold platform reset (`PLTRST#`), preventing software from clearing write-protected regions of the `8 MiB` (`0xFF800000–0xFFFFFFFF`) SPI NOR flash.

2. **RSA-2048 Capsule Signature Verification & Intel `TXE` (`PCI 00:1a.0` / `8086:0F18`):**
   * Intel's built-in `F7` BIOS Update utility and `iflash2` enforce cryptographic RSA-2048 capsule signatures on `.BIO` updates—any unsigned edit to an ACPI table, DXE driver, or CSM module is rejected before flashing begins.
   * The `8 MiB` SPI flash is partitioned by an **Intel Flash Descriptor (`IFD`)** shared between the host x86 BIOS region and the **Intel Trusted Execution Engine (`TXE` / `SEC`)** firmware region. Corrupting the `IFD` or `TXE` region causes the SoC to refuse to release the Atom x86 cores from reset (or force a hardware power-off).

---

## 2. Why Writing Custom Firmware Requires an External `1.8V` Hardware Connector

Because `FLOCKDN`, `BLE`, `SMM_BWP`, and capsule signature checks are all enforced by the SoC and SMM firmware while the Atom `Z3735F` is running, the **only** way to write custom unsigned firmware (`coreboot` or a patched Aptio V ROM) is to bypass the SoC completely and talk directly to the physical SPI NOR flash chip:

```mermaid
flowchart LR
    HOST["Host PC running flashrom"] --> PROG["USB SPI Programmer<br/>(CH341A / FT2232H / RPi)"]
    PROG -->|"CRITICAL: 3.3V -> 1.8V"| LVL["1.8V Logic Level Shifter"]
    LVL -->|"SOIC-8 / WSON-8 Clip or Micro-Grabbers"| FLASH["Onboard 8 MiB 1.8V SPI NOR Flash<br/>(CS#, CLK, MOSI, MISO, 1.8V VCC, GND)"]
```

* **Physical Disassembly:** Requires prying open the Compute Stick's tightly clipped plastic housing and removing the internal EMI shield / thermal plate covering the PCB.
* **External Clip / Test-Pad Connection:** Requires connecting an external SPI programmer (`CH341A`, `Tigard` / `FT2232H`, or Raspberry Pi `linux_spi`) directly to the `8 MiB` SPI flash IC (or board SPI test pads) via a fine-pitch `SOIC-8` / `WSON-8` test clip or soldered micro-leads.
* **Strict `1.8V` Voltage Trap:** Unlike older desktop motherboards that use `3.3V` SPI flash, Bay Trail-T mobile/stick designs use **`1.8V` SPI NOR flash** (e.g., Winbond `W25Q64FW` / GigaDevice `GD25LQ64`) wired directly to the Atom SoC's `1.8V` SPI I/O bank. Attaching a standard `3.3V` programmer clip **without a `1.8V` level-shifter adapter** risks permanently frying both the flash chip and the SoC, and in-circuit flashing often back-powers the Bay Trail `1.8V` rail (causing bus contention unless `HOLD#`/`WP#` and SoC reset are carefully managed).

---

## 3. The Potential for `coreboot` on Bay Trail (Native DRAM Init Breakthrough!)

For a decade, even if you wired up an external `1.8V` SPI programmer, porting **[`coreboot`](https://www.coreboot.org/)** to a non-Chromebook Bay Trail device hit a massive obstacle: **DRAM initialization (`raminit`)**.

* `coreboot` has supported Intel Bay Trail (`src/soc/intel/baytrail`) since the 2014 Google *Rambi* Chromebook family, **but** those ports originally depended on a closed-source, undocumented Intel binary blob (`mrc.bin` — *Memory Reference Code*) extracted from a donor Chromebook to train and initialize the DDR3L memory controller before any RAM exists.
* **The Breakthrough — [Coreboot Hikes The Bay Trail To DRAM Initialization *(Hackaday)*](https://hackaday.com/2026/09/19/coreboot-hikes-the-bay-trail-to-dram-initialization/):**
  Firmware developer **Máté Kukri** achieved **100% open-source, native C DRAM initialization for Intel Bay Trail** in `coreboot` (`raminit_native.c` / `USE_NATIVE_RAMINIT`), completely eliminating the proprietary `mrc.bin` blob!
  * By combining **`SerialICE`** with the **`Unicorn Engine`** CPU emulator (`serialice-unicorn`), Kukri traced every I/O, MMIO, and **IOSF-Sideband (`IOSF-SB`)** message sent by the opaque binary blob to Bay Trail's `DUNIT` memory controller and hidden DDR3L PHY/PLL registers, translating the full training and memory-mapping sequence into clean upstream C.

This makes a future open-source `coreboot` (+ `edk2` `UEFIPayloadPkg` or `SeaBIOS`) port to Bay Trail mini-PCs and Compute Sticks genuinely viable without hunting down Chromebook `mrc.bin` blobs!

---

## 4. TianoCore EDK II's Open-Source Bay Trail Firmware (`Vlv2TbltDevicePkg`)

Alongside `coreboot`, Intel and TianoCore actually maintain official open-source EDK II UEFI firmware for Bay Trail (*ValleyView2*) in the **`Vlv2TbltDevicePkg`** (and `Silicon/Intel/Vlv2DeviceRefCodePkg`) directories of the **[TianoCore `edk2-platforms` repository](https://github.com/tianocore/edk2-platforms)**!

### Why `Vlv2TbltDevicePkg` Was Huge for Our Project (Even Without Flashing It)
Even though we never overwrote the stick's SPI flash, reading `Vlv2TbltDevicePkg` acted as an open-source **Rosetta Stone** for how Intel's stock `FCBYT10H` AMI Aptio V BIOS behaves under the hood:
* It revealed how Intel's Bay Trail reference firmware keeps LPSS (`I2C`, `HS-UART`, `DMA`) and SCC (`eMMC`, `SDIO`) controllers in **PCI mode** during UEFI DXE boot, then conditionally flips their **IOSF-Sideband `PCICFGCTR`** registers (`PciCfgDis | AcpiIntEn`) into **Windows `HW_REDUCED_ACPI` mode** at `ReadyToBoot` (`ConfigureLpssAtBoot()` / `ConfigureSccAtBoot()`) based on the `Global NVS` (`GNVS` / `OSYS`) OS selection variable!
* That exact insight directly drove the design of [`BayTrailWin64Shim`](./compute-stick-uefi/src/BayTrailWin64Shim.c) and our [`Quibble` Bay Trail ACPI patcher](./compute-stick-uefi/quibble/README_BAYTRAIL_MODS.md).

### Why You Can't Just Compile `Vlv2TbltDevicePkg` and Flash It onto the `STCK1A8LFC`
1. **Targets `Bay Trail-I` (`Atom E3800` / MinnowBoard MAX), Not `Bay Trail-T` (`Atom Z3735F`):**
   `Vlv2TbltDevicePkg` is built specifically for the embedded **Atom E3800 (`Bay Trail-I`) MinnowBoard MAX / Turbot** (discrete board voltage regulators, SATA, PCIe Ethernet, different LPSS/GPIO pinmuxes). By contrast, the Compute Stick uses the tablet-class **`Bay Trail-T` (`Z3735F`)** package, which relies on the external **X-Powers `AXP288` PMIC (`INT33F4`) over `I2C5`**, `1 GB` single-channel soldered memory-down DDR3L, eMMC-only internal storage, and `RTL8723BS` SDIO Wi-Fi + UART Bluetooth.
2. **Still Depends on `edk2-non-osi` Binary Blobs (`Vlv2SocBinPkg`) & External `1.8V` SPI Flashing:**
   Building a bootable `Vlv2TbltDevicePkg` ROM still pulls proprietary Intel `Bay Trail-I` MRC/SEC/TXE/GOP binary modules from `edk2-non-osi` (`Silicon/Intel/Vlv2SocBinPkg`), still lacks a 16-bit Legacy CSM (`INT 10h` / `INT 13h`) for Windows XP, and would still require tearing open the stick for external `1.8V` hardware SPI programming.

---

## 5. Why We Didn't Go Down the Hardware SPI Flash (`coreboot` / `Vlv2TbltDevicePkg`) Path

Despite how cool native Bay Trail DRAM init in `coreboot` is, we deliberately chose **zero-flash, pure software UEFI/VT-x engineering** for four reasons:

### 1. Reproducibility & Zero Brick Risk (Anyone Can Boot from USB)
Requiring users to crack open their Compute Stick, buy a `1.8V` SPI level-shifter + `SOIC-8`/`WSON-8` clip, dump their `IFD` + `TXE` region, and risk bricking soldered hardware makes a project inaccessible to 99% of people with a Bay Trail stick or tablet. Everything in this repository installs onto a **normal FAT32 USB drive or EFI System Partition**—100% reversible by unplugging the USB stick.

### 2. Missing `STCK1A8LFC` Board Support (`AXP288` PMIC & Windows ACPI)
Even with native DRAM init solved, `coreboot`'s upstream Bay Trail mainboards target ChromeOS hardware (*Rambi* EC + Chromebook PMICs and Linux/ChromeOS ACPI tables), whereas the `STCK1A8LFC` (`H67494-302`) uses:
* **Soldered Single-Channel `1 GB` Memory-Down DDR3L** (requiring exact board-specific memory-down timing straps rather than a standard SO-DIMM `SPD` EEPROM).
* **X-Powers `AXP288` PMIC (`ACPI\INT33F4`) over `DesignWare I2C5` (`80860F41`)** for rail sequencing, thermal management, and SDIO Wi-Fi power switching.
* **Strict Windows `HW_REDUCED_ACPI` Requirements:** `coreboot`'s Linux-oriented Bay Trail `DSDT`/`FACP` lacks the Intel Windows tablet ACPI methods (`GNVS` layout, `BCFG`, `PMI1._HRV = 0x03`, `OBDA8723` UART descriptors, `INT33BB` SDIO power resources) required by 64-bit Windows 10/11 WHQL drivers—meaning **even after flashing `coreboot`, 64-bit Windows would *still* fail to power on Wi-Fi, PMIC, SST Audio, or Bluetooth** without the exact ACPI tables we already transplant in `BayTrailWin64Shim` and `Quibble`!

### 3. Universal Compatibility Across *All* 32-Bit-UEFI Atom Devices (Clover #509)
A `coreboot` ROM is deeply tied to one exact PCB's GPIOs, PMIC, and DDR3L chips. By contrast, [`EfiThunk32to64.efi`](./compute-stick-uefi/thunk32to64/README.md) (`49 KB`) and [`Thunk-Less 32->64 Quibble`](./compute-stick-uefi/quibble/README_BAYTRAIL_MODS.md) work across **any** locked 32-bit IA32 UEFI Bay Trail or Cherry Trail tablet/stick ([CloverBootloader #509](https://github.com/CloverHackyColor/CloverBootloader/issues/509)) while keeping each device's factory-calibrated DRAM timings and native Windows `DSDT` intact!

### 4. `coreboot + SeaBIOS` Still Can't Give Windows XP Hardware That Bay Trail Silicon Lacks
For **32-bit Windows XP SP3**, flashing `coreboot` with a `SeaBIOS` payload only provides 16-bit BIOS interrupts (`INT 10h` / `INT 13h`)—it **cannot conjure physical hardware blocks that Intel deleted from the Bay Trail die**:
* Bay Trail has **no physical `i8042` PS/2 controller** and **no USB `UHCI`/`EHCI` companion controller** on its external XHCI USB ports (`Windows XP` has zero inbox USB 3.0 `XHCI` drivers, so keyboard/mouse and USB boot storage die the instant `ntoskrnl.exe` takes over from `SeaBIOS`!).
* Bay Trail has **no legacy `PIIX3` IDE controller**, **no `AC'97` audio**, and **no XP drivers** for `RTL8723BS` SDIO Wi-Fi or ValleyView LPE HDMI Audio.

Our [`XpVtx.efi`](./compute-stick-vtx-xp/README.md) (`423 KB` bare-metal UEFI VT-x + EPT hypervisor) and [`XpLinux`](./compute-stick-linux-kvm-xp/README.md) (`19 MB` EFI-stub KVM appliance) solve *both* the missing Legacy BIOS **and** the missing 1990s motherboard silicon (`i440FX`, `PIIX3` IDE DMA, `i8042` PS/2, `usb-tablet`, `RTL8139` Wi-Fi bridge, `AC'97` HDMI audio bridge)—running unmodified Windows XP SP3 at full hardware VT-x CPU speed without touching a single byte of SPI flash.
