# `XpVtx` — A 423 KB Bare-Metal 64-Bit UEFI Intel VT-x + EPT Hypervisor for 32-Bit Windows XP

This is a highly experimental attempt at booting windows xp without linux, no csm, and no operating system, done by building our own efi hypervisor. It successfully launches windows xp. No working hardware acceleration, no networking, no audio. The fact it works at all is actually fairly impressive.

Slop below >>

`XpVtx` (`XpVtx.efi` / `BOOTX64.EFI`) is a **zero-dependency, freestanding bare-metal x86\_64 UEFI Type-1 micro-hypervisor** written from scratch in ~5,600 lines of C and x86\_64 assembly. It boots unmodified **32-bit Windows XP Professional SP3** directly on modern 64-bit-only UEFI hardware with **no Legacy BIOS / CSM**, **no host operating system**, and **no QEMU/KVM**.

Built and hardware-verified on a 1st-Gen **Intel Compute Stick (`STCK1A8LFC`)** — an `Intel Atom Z3735F` (Bay Trail-T Silvermont, 1 GB DDR3L RAM, 8 GB eMMC) running pure 64-bit UEFI firmware with no CSM, no PS/2 controller, and no legacy 8259 PIC/8254 PIT wiring exposed to legacy operating systems.

---

## Why Does This Need to Exist?

Booting 32-bit Windows XP natively on a 64-bit-only UEFI Atom SoC fails at every layer:
1. **No 16-Bit Legacy BIOS (`INT 10h` / `INT 13h` / `INT 15h` E820) or CSM:** Windows XP's `NTLDR` and `ntoskrnl.exe` require real-mode BIOS services during startup and expect standard legacy PC motherboard ports.
2. **64-Bit Long Mode UEFI Cannot Chainload 32-Bit `NTLDR`:** The firmware runs in 64-bit Long Mode with flat GOP graphics, while XP expects to start at the 16-bit x86 reset vector (`CS:IP = F000:FFF0`) or MBR (`0000:7C00`) and switch into 32-bit Protected Mode.
3. **Incompatible SoC Hardware:** Bay Trail replaces legacy PCI/ISA blocks with ACPI-enumerated I2C (`8086:0F41`), AXP288 PMIC, SDIO Wi-Fi (`RTL8723BS`), and XHCI-only USB—none of which have Windows XP drivers.

**The Solution:** Launch a tiny 64-bit UEFI application (`XpVtx.efi`) that keeps UEFI Boot Services alive as its host hardware I/O layer, executes `VMXON` to enter **Intel VT-x Root Operation**, configures **Unrestricted Guest** + **4-Level Extended Page Tables (EPT)** + **Hardware APIC TPR Shadowing**, embeds `SeaBIOS` + `SeaVGABIOS`, and emulates a complete **1997 Intel `i440FX` + `PIIX3`/`PIIX4` PC** in pure freestanding C.

---

## System Architecture

```mermaid
flowchart TD
    subgraph Guest["32-Bit Guest VM (VT-x Non-Root + Unrestricted Guest)"]
        XP["Windows XP Professional SP3 (ntoskrnl.exe + halmacpi.dll)"]
        BIOS["Embedded SeaBIOS (256 KB) + SeaVGABIOS (64 KB)"]
        XP --> BIOS
    end

    subgraph VTx["Intel Atom Z3735F Hardware Virtualization"]
        EPT["4-Level Dynamic EPT (0..4 GiB GPA + Zero-Exit LAPIC TPR + Linear VBE LFB)"]
        TPR["VT-x Hardware TPR Shadow + Virtualize APIC Accesses"]
        VMEXIT["VM-Exit Dispatcher (PIO, EPT MMIO, CPUID, MSR, CR0/3/4, HLT)"]
    end

    subgraph Chipset["Freestanding C Virtual PC Chipset (pc_chipset.c + vga_render.c)"]
        PCI["i440FX Host + PIIX3 ISA/IDE + PIIX4 ACPI PM_TMR (3.58 MHz)"]
        IDE["ATA-6 PIO + Bus-Master PRDT DMA -> 16 MB LRU Disk Cache"]
        IRQ["Dual 8259A PIC + IOAPIC + Local APIC + 8254 PIT + MC146818 RTC (IRQ8)"]
        PS2["i8042 PS/2 Keyboard & AUX Mouse + 1 kHz Pure-C Cursor Slew Pump"]
        VGA["4-Plane Planar VGA Latch Engine (0xA0000) + Bochs VBE 32-bpp + x86 MMIO Decoder"]
    end

    subgraph UEFI["64-Bit UEFI Firmware Host (Boot Services Active)"]
        GOP["EFI_GRAPHICS_OUTPUT_PROTOCOL (1920x1080 4:3 Pillarboxed Delta Blitter)"]
        FS["EFI_SIMPLE_FILE_SYSTEM_PROTOCOL (\\winxp.img on FAT32 USB SSD)"]
        HID["SimpleTextInEx + SimplePointer + AbsolutePointer (AMI SMM Drain Loop)"]
    end

    Guest <-->|"Native x86 Execution"| VTx
    VMEXIT <--> Chipset
    IDE <--> FS
    VGA --> GOP
    PS2 <--> HID
```

---

## Emulated Hardware & Hypervisor Features

| Subsystem | Implementation Details |
| :--- | :--- |
| **CPU & Execution (`src/vmx_asm.S`, `src/vtx_uefi.c`)** | Intel VT-x (`VMXON`, `VMLAUNCH`, `VMRESUME`), `FXSAVE64`/`FXRSTOR64` FPU/SSE context switching, **Unrestricted Guest** (native 16-bit Real Mode, Big Real Mode, and 32-bit Protected Mode with/without paging), CPUID leaf sanitization (hides 64-bit LM, VMX, XSAVE, HTT so XP installs standard uniprocessor ACPI HAL), `CR0` Write-Back cache pinning (`CD`/`NW` masked). |
| **4-Level Dynamic EPT (`src/vtx_uefi.c`)** | Maps `320 MiB` contiguous Guest RAM (Write-Back), traps `0xA0000–0xBFFFF` legacy VGA window for planar latch emulation, dynamically remaps PCI `BAR0` linear VBE framebuffer (`16 MiB` Write-Back) and `BAR6` Option ROM whenever SeaBIOS or Windows XP programs PCI BARs. |
| **Hardware TPR-Shadow & APIC (`src/pc_chipset.c`)** | Maps virtual Local APIC page (`0xFEE00000`) read-only in EPT (`EPT_R`) and enables Intel VT-x **`TPR_SHADOW`** + **`VIRTUALIZE_APIC_ACCESSES`**, eliminating `>500,000` VM-Exits/sec from Windows XP's `HalRaiseIrql` / `HalLowerIrql` polling. |
| **PCI & Storage (`src/pc_chipset.c`)** | Intel `82441FX` (`8086:1237`), `PIIX3` (`8086:7000`), `PIIX3` Bus-Master IDE (`8086:7010` — ATA-6 PIO + scatter-gather PRDT Bus-Master DMA + ATAPI CD-ROM `READ(10)`), backed by full RAM preload (on `>= 4 GB` hosts) or a **256-slot × 64 KB (`16 MiB`) write-through LRU block cache** over UEFI `EFI_FILE_PROTOCOL` (on the `1 GB` Compute Stick). |
| **Timers & Power (`src/pc_chipset.c`)** | Dual `8259A` PIC, `24-pin IOAPIC` (with ACPI `IRQ0 -> GSI 2` override), `Local APIC` timer, `8254` PIT, **`MC146818` CMOS RTC Periodic Interrupt (`IRQ 8` @ 1024 Hz)**, `PIIX4` `3.579545 MHz` ACPI `PM_TMR` (`0xB008`), and ACPI `S5` soft-off hooked directly to UEFI `ResetSystem(EfiResetShutdown)` so clicking **Turn Off Computer** in Windows XP physically powers off the Compute Stick. |
| **Graphics & x86 MMIO Decoder (`src/vga_render.c`)** | Full 4-plane IBM VGA planar latch engine (`Read Modes 0–1`, `Write Modes 0–3`, Set/Reset, BitMask, ALU Rotate/AND/OR/XOR) paired with a custom x86 instruction decoder (`MOV`, `MOVZX`, `XCHG`, `ADD`/`OR`/`AND`/`SUB`/`XOR`/`CMP`/`TEST`, `REP STOS`, `REP MOVS`) for the 16-color XP boot screen, plus **Bochs VBE DISPI (`1234:1111`)** linear 32-bpp desktop composited with a 4:3 pillarboxed X-LUT and 64-bit delta comparison onto `1920×1080` UEFI GOP at 30 FPS. |
| **Keyboard & Mouse (`src/pc_chipset.c`, `src/vtx_uefi.c`)** | `i8042` PS/2 controller with 1-byte `OutData` hardware latch, rising-edge IRQ1/IRQ12 tracker, IOAPIC unmask edge sync, atomic 3/4-byte `AuxBuf[240]` mouse packet guard, multi-handle UEFI `SimplePointer` + `AbsolutePointer` + USB HID report descriptor parser, 16-entry tap-to-click FIFO, and 1 kHz pure-C PS/2 cursor slew pump. |

---

## Real-Hardware Engineering War Stories

### 1. The Windows XP `HalInitSystem` Black-Screen Hang (`IRQ 8` CMOS RTC)
Early boots reached `NTLDR`, loaded all boot drivers, and froze on a black screen before the XP boot logo. Windows XP's ACPI HAL (`halmacpi.dll`) calibrates its stall counter and dispatcher clock against **both** the `3.579545 MHz` ACPI PM Timer (`0xB008`) **and** the `MC146818` CMOS Real-Time Clock **Periodic Interrupt (`IRQ 8`, Register `0x0A` rate divider + Register `0x0B` `PIE` bit + Register `0x0C` `IRQF`/`PF` clear-on-read)**. Implementing exact rate-divider periodic `IRQ 8` edges alongside `PM_TMR` brought the Windows XP boot logo and Luna desktop immediately to life.

### 2. Breaking the `HAL.DLL` APIC `TPR` VM-Exit Storm
Unlike Linux, 32-bit Windows XP raises and lowers `IRQL` (`KfRaiseIrql` / `KfLowerIrql`) on every kernel spinlock by reading and writing the Local APIC **Task Priority Register (`0xFEE00080`)**. Trapping every `0xFEE00080` MMIO access via EPT Violations generated hundreds of thousands of VM-Exits per second on the 1.33 GHz Atom core. Enabling Intel VT-x **`VIRTUALIZE_APIC_ACCESSES`** + **`USE_TPR_SHADOW`** (with `VMCS_VIRTUAL_APIC_ADDR` pointing to a 4 KB shadow page) lets the Atom CPU handle `TPR` reads and writes **in silicon with zero VM-Exits**, exiting (`Reason 43: TPR_BELOW_THRESHOLD`) only when lowering `IRQL` unblocks a queued interrupt.

### 3. Why `i8042` Keyboard/Mouse Froze After the PIC -> IOAPIC Handoff
During boot, SeaBIOS and NTLDR use the legacy `8259A` PIC, then `halmacpi.dll` masks the PIC and switches to the `IOAPIC`. Because `IOAPIC` ISA inputs (`GSI 1` and `GSI 12`) are **edge-triggered**, any byte sitting in the `i8042` output buffer (`Status.OBF = 1`) *while* XP configured and unmasked `IOAPIC` entries `1` and `12` never generated a new `0 -> 1` rising edge—permanently wedging `i8042prt.sys`! Solving this required:
* Separating the 1-byte hardware `OutData` latch from the `KbdBuf` / `AuxBuf` FIFOs (`src/pc_chipset.c`),
* Re-evaluating pending `OBF` edges whenever an `IOAPIC` redirection entry transitions from masked to unmasked (`ioapic_write`), plus a 25 ms `ObfSinceUs` self-healing edge re-pulse, and
* Enforcing **atomic whole-packet insertion** (3 bytes for standard PS/2, 4 bytes for IntelliMouse) so partial buffer drops can never shift `dx`/`dy` deltas into the button byte (which previously caused wild cursor jumps and phantom right-clicks).

### 4. AMI Aptio V SMM `AmiUsb` 1-Packet `CheckEvent` Latch
On the Intel Compute Stick, AMI Aptio's SMM USB driver (`AmiUsb`) owns the XHCI controller in System Management Mode (`SMM`). Calling `DisconnectController` only unlinks the DXE protocol while SMM silently keeps eating USB packets. Worse, AMI's `EfiUsbPoint` (`EFI_ABSOLUTE_POINTER_PROTOCOL`) buffers incoming 250 Hz USB HID reports in SMRAM and transfers **only one packet into DXE per `CheckEvent(WaitForInput)` call**. Calling `CheckEvent` *inside* the 256-iteration `GetState` drain loop—paired with `STI` windows during `HLT` idle stalls and a 1 kHz pure-C PS/2 step pump—eliminated a 1.5-second SMRAM backlog completely.

---

## Repository Layout

```text
compute-stick-vtx-xp/
├── Makefile                        # Portable macOS/Linux Clang + LLD UEFI PE32+ build system
├── build_all.sh                    # One-command clean build + host unit tests + SHA-256 manifest
├── copy_to_usb.sh                  # Standalone USB flasher (copies XpVtx as \EFI\BOOT\BOOTX64.EFI)
├── include/
│   ├── pc_machine.h                # Virtual PC chipset, VGA/VBE, PIC/APIC, IDE, and PS/2 structs
│   └── vga_font8x16.h              # IBM 8x16 VGA BIOS glyph bitmap table (for text mode & HUD)
├── src/
│   ├── vmx_asm.S                   # x86_64 assembly VMLAUNCH/VMRESUME switcher & FXSAVE/STI helpers
│   ├── vtx_uefi.c                  # UEFI entry, dynamic EPT, VMCS, x86 MMIO decoder, GOP & USB input
│   ├── pc_chipset.c                # i440FX/PIIX3/PIIX4, IDE DMA, 8259A, IOAPIC/LAPIC, PIT/RTC, i8042
│   └── vga_render.c                # 4-plane VGA latch engine, text renderer, Bochs VBE & 4:3 GOP HUD
├── tests/
│   ├── test_chipset_host.c         # Native host test suite for PCI/EPT, IDE DMA, APIC, VGA, and PS/2
│   └── test_ovmf_nested_vtx.py     # Automated x86_64 Nested KVM + OVMF + QMP boot & 250 Hz USB mouse verifier
└── tools/
    ├── bin2h.py                    # Embeds SeaBIOS (256 KB) & SeaVGABIOS (64 KB) into C headers
    ├── gen_font.py                 # Extracts 8x16 VGA font table from vgabios-stdvga.bin
    ├── prepare_freedos_img.py      # Auto-downloads FreeDOS 1.3 Lite & injects 16-bit C:\GFXTEST.COM
    ├── preinstall_winxp_qemu.sh    # Pre-installs 32-bit Windows XP SP3 into a 2.5 GiB raw winxp.img
    └── automate_winxp_setup_qmp.py # Drives Windows XP Phase-1 Text Setup (0xB8000) & GUI checks via QMP
```

---

## Building All Binaries from Source

### Prerequisites
* **macOS (Apple Silicon or Intel):**
  ```bash
  brew install llvm qemu python3
  ```
  *(Note: Apple's `/usr/bin/clang` works out-of-the-box; `lld-link` from `brew install llvm` or `rust-lld` from `rustup` is auto-detected!)*
* **Linux (`x86_64` or `arm64`, Debian/Ubuntu):**
  ```bash
  sudo apt install clang lld seabios qemu-system-data qemu-system-x86 python3 make
  ```

### Compile & Run Verification Suite
```bash
cd compute-stick-vtx-xp
./build_all.sh
```
This builds:
* `build/XpVtx.efi` & `build/BOOTX64.EFI` (~423 KB PE32+ x86\_64 UEFI application with embedded `SeaBIOS` + `SeaVGABIOS`)
* `build/test_chipset_host` (runs all 7 chipset, DMA, APIC, planar VGA/VBE, and i8042 PS/2 unit tests automatically)
* `usb_stage/EFI/BOOT/BOOTX64.EFI`

---

## Preparing `winxp.img` & Booting on Hardware

1. **Pre-install 32-bit Windows XP SP3 into a FAT32-friendly `2.5 GiB` raw image (or build the instant 32 MB FreeDOS + `GFXTEST.COM` smoke-test image):**
   ```bash
   # Interactive QEMU install (or add --qmp /tmp/qmp_xp.sock to automate Phase 1 with automate_winxp_setup_qmp.py):
   ./tools/preinstall_winxp_qemu.sh /path/to/en_windows_xp_professional_with_service_pack_3_x86.iso

   # Optional: Auto-download FreeDOS 1.3 Lite & build a 32 MB Mode 12h + VBE 32-bpp smoke-test image:
   python3 ./tools/prepare_freedos_img.py

   # Optional (on an x86_64 Linux KVM host with nested=1): Run automated Nested VT-x + OVMF QMP verification:
   python3 ./tests/test_ovmf_nested_vtx.py --auto-freedos --duration 25
   python3 ./tests/test_ovmf_nested_vtx.py --disk usb_stage/winxp.img --ram 4608 --duration 35 --test-mouse
   ```
   Complete Windows XP Setup in the QEMU window; once you reach the desktop, shut down cleanly (`usb_stage/winxp.img` is ready).

2. **Deploy to a FAT32 USB Drive / USB SSD:**
   * **Standalone (`XpVtx` only):**
     ```bash
     ./copy_to_usb.sh /Volumes/XPVTX
     ```
   * **Dual-Boot alongside `XpLinux` (`Option [1]` KVM + Wi-Fi + Audio / `Option [2]` `XpVtx`):**
     ```bash
     ../compute-stick-linux-kvm-xp/copy_dualboot_to_usb.sh /Volumes/XPVTX
     ```

3. **Boot on the Intel Compute Stick (`STCK1A8LFC`):**
   * Set BIOS OS Selection to **`Ubuntu 14.04 64-bit`** (64-bit UEFI mode) with Intel VT-x enabled.
   * Press **`F10`** at power-on and select your USB drive.

### Runtime Hotkeys
| Hotkey | Action |
| :---: | :--- |
| **`F12`** | Toggle top diagnostic HUD bar (`CS:EIP`, VM-Exit counter, IDE disk sectors read, guest mode) |
| **`F10`** | Flush live diagnostics + SeaBIOS console log to `\vtx_boot.log` on the USB drive |
| **`F11`** | Flush `\vtx_boot.log` and **power off the computer** (`EfiResetShutdown`) |
| **`Ctrl + F11`** | Flush `\vtx_boot.log` and exit back to UEFI Boot Manager / Shell |
