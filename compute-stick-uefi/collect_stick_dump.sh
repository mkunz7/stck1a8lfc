#!/bin/sh
# Read-only hardware, UEFI, ACPI, NVRAM, PCI, and i915 VBT/OpRegion dump script
# for Intel Compute Stick STCK1A8LFC (Bay Trail Z3735F, BIOS FCBYT10H.86A).
#
# Run as root once in "Ubuntu 14.04 LTS 64-bit" BIOS mode and once in
# "Windows 8.1/10 32-bit" BIOS mode:
#   sudo sh ./collect_stick_dump.sh

set -u

if [ "$(id -u)" -ne 0 ]; then
    echo "ERROR: Please run as root: sudo sh $0" >&2
    exit 1
fi

SCRIPT_DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
STAMP="$(date -u +%Y%m%dT%H%M%SZ 2>/dev/null || echo unknown)"

EFI_BITS="noefi"
if [ -r /sys/firmware/efi/fw_platform_size ]; then
    EFI_BITS="efi$(cat /sys/firmware/efi/fw_platform_size | tr -d '[:space:]')"
fi

TAG="${1:-${EFI_BITS}_${STAMP}}"
WORK_BASE="/tmp/stick_dump_${TAG}"
OUT_TAR="${SCRIPT_DIR}/stick_dump_${TAG}.tar.gz"

rm -rf "${WORK_BASE}"
mkdir -p \
    "${WORK_BASE}/meta" \
    "${WORK_BASE}/dmi" \
    "${WORK_BASE}/efi/efivars" \
    "${WORK_BASE}/efi/runtime-map" \
    "${WORK_BASE}/acpi/tables/dynamic" \
    "${WORK_BASE}/acpi/tables/data" \
    "${WORK_BASE}/acpi/devices" \
    "${WORK_BASE}/acpi/nvs_mem" \
    "${WORK_BASE}/pci" \
    "${WORK_BASE}/devices" \
    "${WORK_BASE}/gpu" \
    "${WORK_BASE}/proc"

echo "[*] Collecting dump into ${WORK_BASE} (mode detected: ${EFI_BITS})..."

# 1. Basic kernel & system metadata
uname -a > "${WORK_BASE}/meta/uname.txt" 2>&1
cat /proc/cmdline > "${WORK_BASE}/meta/cmdline.txt" 2>&1
dmesg > "${WORK_BASE}/meta/dmesg.txt" 2>&1

for cmd in "lsblk -f -a" "lsusb -v" "lspci -nnvvxxxx" "efibootmgr -v" "dmidecode"; do
    bin="${cmd%% *}"
    if command -v "${bin}" >/dev/null 2>&1; then
        # shellcheck disable=SC2086
        ${cmd} > "${WORK_BASE}/meta/${bin}.txt" 2>&1 || true
    fi
done

# 2. DMI / SMBIOS strings
for f in /sys/class/dmi/id/*; do
    [ -f "$f" ] || continue
    base="$(basename "$f")"
    cat "$f" > "${WORK_BASE}/dmi/${base}" 2>/dev/null || true
done

# 3. /proc maps (physical memory map, I/O ports, IRQs, CPU)
for p in iomem ioports interrupts cpuinfo meminfo mounts modules; do
    [ -r "/proc/${p}" ] && cat "/proc/${p}" > "${WORK_BASE}/proc/${p}.txt" 2>/dev/null || true
done

# 4. EFI firmware info, runtime map, and raw NVRAM variables (including AMI Setup)
if [ -d /sys/firmware/efi ]; then
    for f in fw_platform_size fw_vendor runtime systab config_table flags; do
        [ -r "/sys/firmware/efi/${f}" ] && cat "/sys/firmware/efi/${f}" > "${WORK_BASE}/efi/${f}.txt" 2>/dev/null || true
    done

    if [ -d /sys/firmware/efi/runtime-map ]; then
        for d in /sys/firmware/efi/runtime-map/*; do
            [ -d "$d" ] || continue
            idx="$(basename "$d")"
            mkdir -p "${WORK_BASE}/efi/runtime-map/${idx}"
            for attr in type phys_addr virt_addr num_pages attribute; do
                [ -r "${d}/${attr}" ] && cat "${d}/${attr}" > "${WORK_BASE}/efi/runtime-map/${idx}/${attr}" 2>/dev/null || true
            done
        done
    fi

    if ! mount | grep -q "/sys/firmware/efi/efivars"; then
        mount -t efivarfs efivarfs /sys/firmware/efi/efivars 2>/dev/null || true
    fi
    if [ -d /sys/firmware/efi/efivars ]; then
        ls -la /sys/firmware/efi/efivars > "${WORK_BASE}/efi/efivars_index.txt" 2>&1 || true
        for v in /sys/firmware/efi/efivars/*; do
            [ -f "$v" ] || continue
            cp "$v" "${WORK_BASE}/efi/efivars/$(basename "$v")" 2>/dev/null || true
        done
    fi
fi

# 5. Raw ACPI tables (DSDT, FACP, SSDTs, LPIT, MCFG, etc.)
if [ -d /sys/firmware/acpi/tables ]; then
    for t in /sys/firmware/acpi/tables/*; do
        [ -f "$t" ] && cp "$t" "${WORK_BASE}/acpi/tables/$(basename "$t")" 2>/dev/null || true
    done
    if [ -d /sys/firmware/acpi/tables/dynamic ]; then
        for t in /sys/firmware/acpi/tables/dynamic/*; do
            [ -f "$t" ] && cp "$t" "${WORK_BASE}/acpi/tables/dynamic/$(basename "$t")" 2>/dev/null || true
        done
    fi
    if [ -d /sys/firmware/acpi/tables/data ]; then
        for t in /sys/firmware/acpi/tables/data/*; do
            [ -f "$t" ] && cp "$t" "${WORK_BASE}/acpi/tables/data/$(basename "$t")" 2>/dev/null || true
        done
    fi
fi

# 6. Enumerated ACPI devices (_HID, _STA status, path, physical_node)
if [ -d /sys/bus/acpi/devices ]; then
    for d in /sys/bus/acpi/devices/*; do
        [ -d "$d" ] || continue
        name="$(basename "$d")"
        out="${WORK_BASE}/acpi/devices/${name}.txt"
        {
            echo "=== ${name} ==="
            for attr in hid path status uid modalias; do
                if [ -r "${d}/${attr}" ]; then
                    printf "%s: " "${attr}"
                    cat "${d}/${attr}" 2>/dev/null || true
                fi
            done
            if [ -L "${d}/physical_node" ]; then
                printf "physical_node: "
                readlink "${d}/physical_node" 2>/dev/null || true
            fi
            if [ -L "${d}/driver" ]; then
                printf "driver: "
                readlink "${d}/driver" 2>/dev/null || true
            fi
        } > "${out}" 2>&1
    done
fi

# 7. Raw PCI configuration space (captures 00:02.0 ASLS OpRegion ptr, LPSS, SCC, LPC)
if [ -d /sys/bus/pci/devices ]; then
    for d in /sys/bus/pci/devices/*; do
        [ -d "$d" ] || continue
        bdf="$(basename "$d")"
        pdir="${WORK_BASE}/pci/${bdf}"
        mkdir -p "${pdir}"
        [ -r "${d}/config" ] && cp "${d}/config" "${pdir}/config.bin" 2>/dev/null || true
        for attr in vendor device subsystem_vendor subsystem_device class irq resource uevent firmware_node/path; do
            if [ -r "${d}/${attr}" ]; then
                safe_attr="$(echo "${attr}" | tr '/' '_')"
                cat "${d}/${attr}" > "${pdir}/${safe_attr}.txt" 2>/dev/null || true
            fi
        done
    done
fi

# 8. Platform, MMC (eMMC/SD), and SDIO (RTL8723BS Wi-Fi) device inventory
for bus in platform mmc sdio i2c spi; do
    if [ -d "/sys/bus/${bus}/devices" ]; then
        {
            for d in "/sys/bus/${bus}/devices"/*; do
                [ -e "$d" ] || continue
                echo "=== $(basename "$d") -> $(readlink "$d" 2>/dev/null || true) ==="
                [ -r "${d}/uevent" ] && cat "${d}/uevent" 2>/dev/null || true
                [ -L "${d}/driver" ] && echo "DRIVER=$(readlink "${d}/driver" 2>/dev/null)" || true
                for extra in cid csd name type vendor device class modalias; do
                    if [ -r "${d}/${extra}" ]; then
                        printf "%s=" "${extra}"
                        cat "${d}/${extra}" 2>/dev/null || true
                    fi
                done
                echo ""
            done
        } > "${WORK_BASE}/devices/${bus}.txt" 2>&1
    fi
done

# 9. Intel i915 VBT & IGD OpRegion via debugfs (if mounted or mountable)
if ! mount | grep -q "/sys/kernel/debug"; then
    mount -t debugfs debugfs /sys/kernel/debug 2>/dev/null || true
fi
if [ -d /sys/kernel/debug/dri ]; then
    for card in /sys/kernel/debug/dri/*; do
        [ -d "$card" ] || continue
        cid="$(basename "$card")"
        for gf in i915_vbt i915_opregion i915_capabilities i915_display_info; do
            [ -r "${card}/${gf}" ] && cp "${card}/${gf}" "${WORK_BASE}/gpu/dri_${cid}_${gf}" 2>/dev/null || true
        done
    done
fi

# 10. Optional read-only snapshot of small (<4 MiB) ACPI Non-volatile Storage regions
# (captures live Global NVS struct if /dev/mem allows non-RAM ACPI NVS reads)
if [ -r /dev/mem ] && [ -r /proc/iomem ]; then
    grep "ACPI Non-volatile Storage" /proc/iomem | while IFS= read -r line; do
        range="$(echo "${line}" | awk '{print $1}')"
        start_hex="0x${range%-*}"
        end_hex="0x${range#*-}"
        start_dec="$(printf "%d" "${start_hex}" 2>/dev/null || echo 0)"
        end_dec="$(printf "%d" "${end_hex}" 2>/dev/null || echo 0)"
        size=$((end_dec - start_dec + 1))
        if [ "${size}" -gt 0 ] && [ "${size}" -le 4194304 ] && [ "${end_dec}" -lt 4294967296 ]; then
            skip_blocks=$((start_dec / 4096))
            count_blocks=$(((size + 4095) / 4096))
            if [ $((skip_blocks * 4096)) -eq "${start_dec}" ]; then
                dd if=/dev/mem of="${WORK_BASE}/acpi/nvs_mem/nvs_${range}.bin" \
                    bs=4096 skip="${skip_blocks}" count="${count_blocks}" 2>/dev/null || true
            fi
        fi
    done
fi

# Package everything cleanly onto the USB / script directory
tar -C /tmp -czf "${OUT_TAR}" "stick_dump_${TAG}"
sync
rm -rf "${WORK_BASE}"

echo "[+] Done! Saved archive to:"
echo "    ${OUT_TAR}"
ls -lh "${OUT_TAR}"
