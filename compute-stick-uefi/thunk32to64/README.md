# EfiThunk32to64 (`BOOTIA32.EFI`)

Standalone **42 KB** 32-bit IA32 UEFI → 64-bit X64 UEFI thunk bootloader that boots **unmodified 64-bit Windows 10/11 (`bootmgfw.efi` → `winload.efi` → `ntoskrnl.exe`)** and other 64-bit UEFI payloads directly on **32-bit-only Class-3 IA32 UEFI hardware** (Intel Bay Trail / Cherry Trail tablets & Compute Sticks, early 32-bit-EFI Intel Macs, etc.) with **no legacy CSM BIOS required**.

## Architecture

1. **`src/entry32.c` + `src/switch32to64.S` (32-bit IA32 PE32 Entry)**
   - Verifies CPU `Long Mode` (`CPUID.80000001:EDX[29]`) and `NX` (`EDX[20]`).
   - Builds `0..64 GiB` 1:1 identity page tables (`PML4` + `PDPT` + 64 `PD`s with 2 MiB pages) in `EfiLoaderData` and a mixed 32/64-bit GDT.
   - Relocates `rt64.efi` into `EfiRuntimeServicesCode` (with `RT64_SHARED_DATA` in `EfiRuntimeServicesData`) and `core64.efi` into `EfiBootServicesCode` below 2 GiB.
   - Saves the 32-bit UEFI firmware's live `CR0`, `CR3`, `CR4`, `IA32_EFER` (preserving PAE `NXE`), `GDTR`, `IDTR`, `EFLAGS`, segments, and stack pointer, then switches into 64-bit Long Mode.

2. **`src/core64.c` + `src/trampoline64.S` (64-bit Boot Services, Protocol & IRQ Thunk)**
   - Exposes a synthesized 64-bit UEFI 2.70 `EFI_SYSTEM_TABLE` and `EFI_BOOT_SERVICES` (`ms_abi`).
   - Wraps 32-bit UEFI protocols (`LoadedImage`, `LoadedImageDevicePath`, `DevicePath`, `BlockIo`, `DiskIo`, `SimpleFileSystem`/`EFI_FILE`, `GraphicsOutput`, `SimpleTextInput`, `SimpleTextInputEx`, `SimpleTextOutput`) using `< 2 GiB` scratch/bounce buffers so calls remain safe even when `winload.efi` runs on high `0xFFFF...` virtual stacks or `> 4 GiB` buffers.
   - **Live 256-Vector 64→32 Hardware IRQ Forwarding:** Installs a 256-entry 64-bit IDT (`0..31` exception diagnostics, `32..255` hardware IRQ trampolines with `fxsave64`/`fxrstor64` + full 16-GPR preservation) that forwards live hardware interrupts (`STI` in `bootmgfw.efi`/`winload.efi`) down to the 32-bit firmware's `IDT` via a simulated `iretl` frame.
   - **Dynamic Bay Trail ACPI Quirk Pass:** Automatically scans `DSDT` for 32-bit Bay Trail PMICs (`INT33F4`, `INT33FD`, `INT33F5`) with `Name (_HRV, 0x02)` and clones/patches `_HRV` to `0x03` in `EfiACPIReclaimMemory` so signed 64-bit Windows 10 WHQL `pmic.inf` binds out-of-the-box.

3. **`src/rt64.c` (Pure 64-bit Post-`ExitBootServices` Runtime Services)**
   - Snapshots all 32-bit UEFI NVRAM variables into an `EfiRuntimeServicesData` RAM store at startup.
   - Handles `SetVirtualAddressMap()` and `ConvertPointer()` natively when `winload.efi` relocates Runtime Services into high canonical kernel virtual space (`0xFFFFF800...`).
   - Serves `GetTime`/`SetTime` (CMOS `0x70`/`0x71`), `GetVariable`/`GetNextVariableName`/`SetVariable`/`QueryVariableInfo` (RAM cache), and `ResetSystem` (`0xCF9` + ACPI `PM1a_CNT_BLK` `_S5_`) in **100% pure 64-bit Long Mode** without ever dropping out of paging inside `ntoskrnl.exe`.

## Building

```sh
make all
```

Outputs:
- `build/BOOTIA32.EFI` (`build/EfiThunk32to64.efi`) — Drop into `\EFI\BOOT\BOOTIA32.EFI` on any 64-bit Windows 10/11 USB installer or Windows-To-Go drive.

## Payload Discovery Order

`EfiThunk32to64.efi` automatically searches its own boot volume first, followed by all other `SimpleFileSystem` volumes, for:
1. `\EFI\Microsoft\Boot\bootmgfw.efi`
2. `\EFI\BOOT\BOOTX64_REAL.EFI`
3. `\EFI\BOOT\BOOTX64.EFI`
4. `\EFI\BOOT\grubx64.efi`
