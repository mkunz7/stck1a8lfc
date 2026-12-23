# Booting 32-Bit Windows XP SP3 on a 1 GB 64-Bit-Only UEFI Intel Compute Stick: Two Custom Hypervisors

Modern Atom / UEFI-only PCs—like the 1st-Gen **Intel Compute Stick (`STCK1A8LFC`, Bay Trail-T `Atom Z3735F`, 1 GB DDR3L RAM, 8 GB eMMC)**—cannot boot 32-bit Windows XP natively:
* There is **no Legacy BIOS or CSM (`INT 10h` / `INT 13h`)** in the 64-bit UEFI firmware.
* There is **no PS/2 controller, no legacy 8259 PIC/PIT routing for XP, and zero Windows XP drivers** for Bay Trail's ACPI I2C PMIC (`AXP288`), SDIO Wi-Fi (`Realtek RTL8723BS`), or Intel Low Power Engine (`LPE`) HDMI Audio.

To make unmodified **32-bit Windows XP Professional SP3** run at native CPU speed on this stick anyway, we built **two wildly different hypervisor architectures** that coexist side-by-side on a single FAT32 USB SSD behind a 6.5 KB custom UEFI Dual-Boot Selector (`\EFI\BOOT\BOOTX64.EFI`):

1. **[`compute-stick-vtx-xp` (`XpVtx.efi`)](./compute-stick-vtx-xp/README.md):** A **423 KB zero-dependency, bare-metal 64-bit UEFI Type-1 micro-hypervisor** written from scratch in freestanding C and x86\_64 assembly—executing `VMXON`/`VMLAUNCH` directly inside UEFI Boot Services with our own custom ~3,000-line virtual `i440FX`/`PIIX3` PC chipset, planar VGA latch + Bochs VBE engine, x86 MMIO instruction decoder, dynamic 4-level EPT, and VT-x hardware TPR-shadowing.
2. **[`compute-stick-linux-kvm-xp` (`XPLINUX.EFI` + `xplinux.sqfs`)](./compute-stick-linux-kvm-xp/README.md):** A **15 MB Unified EFI-Stub Micro-Linux + KVM appliance** paired with a custom **66 KB direct-to-`/dev/fb0` C console (`xp_fb_viewer`)** that uses Linux strictly as a *hardware driver translation layer*—bridging onboard `RTL8723BS` SDIO Wi-Fi into a virtual `RTL8139` NIC, Bay Trail `snd-hdmi-lpe-audio` into a virtual `AC'97` sound card, XHCI USB into a hot-switchable `usb-tablet` / `PS/2` mouse, and squeezing **`768 MB` of Windows XP guest RAM** onto a `1 GB` stick via `zram` + backing swap + KSM.

---

## Side-by-Side Architectural Comparison

Both projects execute 32-bit Windows XP instructions **natively on the Atom `Z3735F` silicon** using Intel VT-x (`Unrestricted Guest`) + EPT—neither emulates the CPU. Both emulate a classic ~1997 `i440FX` + `PIIX3` PC motherboard around that real CPU whenever XP traps on I/O ports or MMIO. Everything *underneath* that virtual motherboard is completely different:

| Dimension | Project 1: [`XpVtx` (`compute-stick-vtx-xp`)](./compute-stick-vtx-xp/README.md) | Project 2: [`XpLinux` (`compute-stick-linux-kvm-xp`)](./compute-stick-linux-kvm-xp/README.md) |
| :--- | :--- | :--- |
| **Binary Footprint** | **`~423 KB` single `.efi` file** (includes `256 KB` SeaBIOS + `64 KB` SeaVGABIOS!) | **`~19 MB` `XPLINUX.EFI`** UKI + **`~22 MB` `xplinux.sqfs`** Stage-2 SquashFS |
| **Host OS** | **None.** Runs directly on bare-metal 64-bit UEFI Boot Services. | **Alpine LTS `x86_64` Micro-Linux** (`ExitBootServices()` takes full hardware control). |
| **Virtual Motherboard & Chipset** | **100% written from scratch in C** (`pc_chipset.c`, `vga_render.c`): PCI, IDE PRDT DMA, 8259A PIC, IOAPIC, Local APIC, PIT, CMOS RTC (`IRQ8`), ACPI `PM_TMR`, `i8042` PS/2, 4-plane VGA + VBE, x86 MMIO decoder. | **Linux `kvm-intel.ko` + `qemu-system-i386`:** In-kernel PIC/IOAPIC/APIC/PIT + QEMU PCI, IDE, StdVGA, USB `UHCI`, `RTL8139`, `AC'97`. |
| **Guest RAM on `1 GB` Stick** | **`320 MB`** contiguous physical RAM (`AllocatePages`) + `16 MB` write-through LRU disk cache. | **`768 MB`** overcommitted via `0 MB`-copy loop SquashFS + `768 MB zstd zram0` + `512 MB \xpswap.bin` + KSM. |
| **Graphics Pipeline** | Custom 4:3 pillarboxed X-LUT + 64-bit delta blitter directly into `1920×1080` UEFI GOP at 30 FPS. | Custom 66 KB `xp_fb_viewer` blitting Unix-socket RFB frames directly onto `/dev/fb0` (zero X11/Wayland). |
| **Keyboard & Mouse** | Polls UEFI `SimpleTextInEx`, `SimplePointer`, and `AbsolutePointer` (with AMI SMM `CheckEvent` loop + 1 kHz pure-C PS/2 cursor pump). | Native Linux `xhci_hcd` + `evdev` + `/dev/input/mice` -> live **`Ctrl+Alt+M` toggle** between USB Tablet & PS/2. |
| **Onboard Wi-Fi (`RTL8723BS`)** | Not available in UEFI (no UEFI SDIO Wi-Fi driver). | **Working out-of-the-box:** `r8723bs` + `wpa_supplicant` (`\wifi.txt`) -> SLIRP NAT -> inbox XP `RTL8139` NIC. |
| **HDMI Audio (`LPE Audio`)** | Not available in UEFI (no UEFI LPE audio driver). | **Working out-of-the-box:** `i915` + `snd-hdmi-lpe-audio` (`48 kHz S32_LE`, `80ms/20ms` ALSA) -> inbox XP `AC'97`. |
| **Live Host Inspection** | `F12` live VMCS HUD (`CS:EIP`, VM-Exits, IDE sectors) + `F10`/`F11` `\vtx_boot.log` dump. | `F12` live HUD + **`F10` instant local root shell (`tty2`, type `xp` to return)** + **Dropbear SSH (`:22`)**. |
| **Power-Off Behavior** | XP "Turn Off Computer" (ACPI `S5`) or `F11` -> flushes log & calls UEFI `EfiResetShutdown`. | XP "Turn Off Computer" or `F11` -> flushes QEMU IDE cache, detaches swap cleanly, calls `poweroff -f`. |

---

## Shared FAT32 Dual-Boot USB Layout

Both hypervisors boot the **exact same `\winxp.img`** (`2.5 GiB` raw disk image, `< 4 GiB` FAT32 limit) so files you save on the Windows XP desktop in one hypervisor are immediately there in the other:

```text
/Volumes/XPVTX  (FAT32 MBR USB Flash Drive or USB SSD)
├── EFI/
│   ├── BOOT/
│   │   └── BOOTX64.EFI         # 6.5 KB Dual-Boot Selector ([1] XpLinux in 2s, [2] XpVtx)
│   ├── LINUX/
│   │   ├── XPLINUX.EFI         # 15 MB Unified EFI-Stub Linux Kernel + Stage-1 Initramfs
│   │   └── xplinux.sqfs        # 34 MB Stage-2 Read-Only SquashFS (KVM, Wi-Fi, Audio, QEMU, Viewer)
│   └── XPVTX/
│       └── XpVtx.efi           # 423 KB Bare-Metal UEFI Intel VT-x + EPT Micro-Hypervisor
├── wifi.txt                    # Plain-text config: SSID=, PSK=, RAM_MB=768, MOUSE=tablet, SSH_PASS=xp
├── winxp.img                   # 2.5 GiB 32-bit Windows XP Professional SP3 raw ATA disk image
└── cdrom.iso                   # (Optional) Mounted automatically as D:\ ATAPI CD-ROM in both!
```

---

## Rebuilding Every Binary from Scratch

A single master script at the repository root builds **all binaries across both projects** and runs the host virtual chipset verification suite:

```bash
# Auto-detects Docker/OrbStack (macOS/Linux), local x86_64 Linux root, or $LINUX_BUILD_HOST:
./build_xp_projects.sh

# Explicit backend flags:
./build_xp_projects.sh --docker                  # Build everything locally via Docker/OrbStack (zero root!)
./build_xp_projects.sh --remote root@<linux-ip>  # Build Linux UKI/SquashFS via SSH on an x86_64 Linux box
sudo ./build_xp_projects.sh --local              # Build natively on an x86_64 Linux machine
./build_xp_projects.sh --efi-only                # Build only the freestanding UEFI PE32+ binaries (XpVtx.efi + BOOTX64.EFI)
```

### Complete List of Built Binaries

| Binary | Size | Source(s) | Toolchain |
| :--- | :---: | :--- | :--- |
| [`compute-stick-vtx-xp/build/XpVtx.efi`](./compute-stick-vtx-xp/build_all.sh) | `~423 KB` | `src/vtx_uefi.c`, `src/pc_chipset.c`, `src/vga_render.c`, `src/vmx_asm.S` + SeaBIOS/VGABIOS blobs | `clang -target x86_64-unknown-windows` + `lld-link` / `rust-lld` |
| [`compute-stick-vtx-xp/build/test_chipset_host`](./compute-stick-vtx-xp/tests/test_chipset_host.c) | `~68 KB` | `tests/test_chipset_host.c`, `src/pc_chipset.c`, `src/vga_render.c` | Native host `clang` |
| [`compute-stick-linux-kvm-xp/build/BOOTX64.EFI`](./compute-stick-linux-kvm-xp/src/boot_chooser.c) | `~6.5 KB` | `src/boot_chooser.c` | `clang -target x86_64-unknown-windows` + `lld-link` / `rust-lld` |
| [`compute-stick-linux-kvm-xp/build/xp_fb_viewer`](./compute-stick-linux-kvm-xp/src/xp_fb_viewer.c) | `~66 KB` | `src/xp_fb_viewer.c`, `include/vga_font8x16.h` | Alpine `x86_64` `gcc -O2 -static` (`musl`) |
| [`compute-stick-linux-kvm-xp/build/XPLINUX.EFI`](./compute-stick-linux-kvm-xp/scripts/build_appliance_remote.sh) | `~19 MB` | Alpine `vmlinuz-lts` + `zstd -19` Stage-1 initramfs + `linuxx64.efi.stub` | `ukify` (`systemd-efistub`) |
| [`compute-stick-linux-kvm-xp/build/xplinux.sqfs`](./compute-stick-linux-kvm-xp/scripts/build_appliance_remote.sh) | `~22 MB` | Stage-2 runtime (`xp_fb_viewer`, `qemu-system-i386`, `kvm-intel`, `r8723bs`, `snd-hdmi-lpe-audio`, scripts) | `mksquashfs -comp xz -Xbcj x86` |

### Flashing to USB
1. Pre-install a `2.5 GiB` `winxp.img` if you don't already have one in `compute-stick-vtx-xp/usb_stage/winxp.img`:
   ```bash
   ./compute-stick-vtx-xp/tools/preinstall_winxp_qemu.sh /path/to/Windows_XP_SP3_x86.iso
   ```
2. Edit [`compute-stick-linux-kvm-xp/wifi.txt`](./compute-stick-linux-kvm-xp/wifi.txt) with your `SSID=` and `PSK=`.
3. Copy both hypervisors, the dual-boot selector, `wifi.txt`, and `winxp.img` to your mounted FAT32 USB drive:
   ```bash
   ./compute-stick-linux-kvm-xp/copy_dualboot_to_usb.sh /Volumes/XPVTX
   ```

---

## Deep-Dive Project Writeups
* **[`compute-stick-vtx-xp/README.md`](./compute-stick-vtx-xp/README.md)** — Full internals of the 423 KB bare-metal UEFI VT-x + EPT hypervisor, custom C chipset, planar VGA latch engine, and Windows XP HAL/APIC/SMM debugging war stories.
* **[`compute-stick-linux-kvm-xp/README.md`](./compute-stick-linux-kvm-xp/README.md)** — Full internals of the 15 MB EFI-stub Micro-Linux + KVM appliance, two-stage `0 MB`-tmpfs SquashFS split, `768 MB` memory multiplier, `xp_fb_viewer`, and Bay Trail LPE HDMI audio `80ms/20ms` timing fix.
* **[`compute-stick-linux-kvm-xp-3d/README.md`](./compute-stick-linux-kvm-xp-3d/README.md)** — Hardware 3D & 2D accelerated (`qemu-3dfx` + Mesa `crocus` OpenGL + OpenGLide + `WineD3D 1.8.7` DirectX 7/8/9 + `cnc-ddraw v7.1.0.0+xp3d` 256-color DirectDraw) zero-X11 `SDL2 KMSDRM` upgrade of `XpLinux`, complete with prebuilt Windows XP SP3 guest drivers ([`drivers_xp/`](./compute-stick-linux-kvm-xp-3d/drivers_xp/README.md)), a 12-bug engineering fix log ([`3dfixes.md`](./compute-stick-linux-kvm-xp-3d/3dfixes.md)), and an automated dual-UEFI `8 GB` internal eMMC installer (`install-to-emmc`).
