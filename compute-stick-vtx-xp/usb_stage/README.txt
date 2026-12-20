XpVtx v1.0 — Bare-Metal 64-Bit UEFI Intel VT-x + EPT Legacy PC Hypervisor
=========================================================================
Target Hardware: Intel Compute Stick STCK1A8LFC (Bay Trail-T Atom Z3735F)
BIOS Mode:       Ubuntu 14.04 LTS 64-Bit UEFI (Secure Boot Disabled)

USB Root Layout (FAT32):
  \EFI\BOOT\BOOTX64.EFI   - Self-contained 400 KB VT-x + EPT Hypervisor + SeaBIOS + VGABIOS
  \freedos.img            - 32 MB FreeDOS 1.3 image (preloaded to RAM) + C:\GFXTEST.COM
  \winxp.img              - (Optional) 32-bit Windows XP SP3 raw disk image (takes priority over freedos.img)
  \winxp.iso              - (Optional) Bootable ATAPI CD-ROM ISO on Secondary Master (0x170)
  \vtx_boot.log           - Written automatically on F10, F11, or ACPI shutdown with full VMX + SeaBIOS trace

Hotkeys Inside XpVtx:
  [F12]  Toggle top 16px live VMX telemetry HUD bar (Mode, CS:EIP, Exits, Disk Sectors, SeaBIOS POST)
  [F10]  Flush \vtx_boot.log diagnostics + SeaBIOS 0x402 console log to the USB stick immediately
  [F11]  Cleanly exit VMX Root Mode (VMXOFF), save \vtx_boot.log to USB, and return to UEFI
