$ErrorActionPreference = 'Stop'

$bootX64    = Join-Path $PSScriptRoot 'BOOTX64.EFI'
$bootIa32   = Join-Path $PSScriptRoot 'BOOTIA32.EFI'
$ntfsX64    = Join-Path $PSScriptRoot 'drivers_x64\ntfs.efi'
$ntfsIa32   = Join-Path $PSScriptRoot 'drivers_ia32\ntfs.efi'
$freeldrIni = Join-Path $PSScriptRoot 'freeldr.ini'

foreach ($req in @($bootX64, $bootIa32, $ntfsX64, $ntfsIa32, $freeldrIni)) {
    if (-not (Test-Path $req)) {
        Write-Host "[ERROR] Missing required file: $req" -ForegroundColor Red
        exit 1
    }
}

$targetDrive = $null
$cleanupMode = $null

foreach ($ch in [char[]]'DEFGHIJKLMNOPQRSTUVWXYZ') {
    if ((Test-Path "${ch}:\EFI\BOOT") -and ((Test-Path "${ch}:\EFI\Microsoft\Boot") -or (Test-Path "${ch}:\EFI\quibble"))) {
        $targetDrive = [string]$ch
        break
    }
}

if (-not $targetDrive) {
    $freeLetter = $null
    foreach ($cand in [char[]]'STUVWXYZ') {
        if (-not (Test-Path "${cand}:\")) { $freeLetter = [string]$cand; break }
    }
    if (-not $freeLetter) { $freeLetter = 'S' }

    $cPart = Get-Partition -DriveLetter C -ErrorAction SilentlyContinue
    if ($cPart) {
        $diskNum = $cPart.DiskNumber
        Write-Host "    Mounting Partition 1 on Disk $diskNum to ${freeLetter}: via diskpart..."
        $dpScript = @("select disk $diskNum", "select partition 1", "assign letter=$freeLetter", "exit") -join "`r`n"
        $dpFile = Join-Path $env:TEMP 'mount_quibble_standalone_efi.txt'
        Set-Content -Path $dpFile -Value $dpScript -Encoding Ascii
        & diskpart.exe /s $dpFile | Out-Null
        Remove-Item $dpFile -Force -ErrorAction SilentlyContinue
        Start-Sleep -Seconds 1
        if (Test-Path "${freeLetter}:\EFI") {
            $targetDrive = $freeLetter
            $cleanupMode = 'diskpart'
        }
    }

    if (-not $targetDrive) {
        Write-Host "    Trying mountvol ${freeLetter}: /S..."
        & mountvol.exe "${freeLetter}:" /S | Out-Null
        Start-Sleep -Seconds 1
        if (Test-Path "${freeLetter}:\EFI") {
            $targetDrive = $freeLetter
            $cleanupMode = 'mountvol'
        }
    }
}

if (-not $targetDrive) {
    Write-Host '[ERROR] Could not locate EFI System Partition.' -ForegroundColor Red
    exit 1
}

try {
    $bootDir       = "${targetDrive}:\EFI\BOOT"
    $bootDrvX64    = "${targetDrive}:\EFI\BOOT\drivers_x64"
    $bootDrvIa32   = "${targetDrive}:\EFI\BOOT\drivers_ia32"
    $msBootDir     = "${targetDrive}:\EFI\Microsoft\Boot"
    $msDrvIa32     = "${targetDrive}:\EFI\Microsoft\Boot\drivers_ia32"
    $backupDir     = "${targetDrive}:\EFI\Backup_PreStandalone"

    foreach ($d in @($bootDir, $bootDrvX64, $bootDrvIa32, $backupDir)) {
        New-Item -ItemType Directory -Path $d -Force | Out-Null
    }

    # Back up existing BOOTX64.EFI / BOOTIA32.EFI / 64-bit bootmgfw.efi once so rollback is effortless
    if ((Test-Path "$bootDir\BOOTX64.EFI") -and -not (Test-Path "$backupDir\BOOTX64.EFI.bak")) {
        Copy-Item "$bootDir\BOOTX64.EFI" "$backupDir\BOOTX64.EFI.bak" -Force
    }
    if ((Test-Path "$bootDir\BOOTIA32.EFI") -and -not (Test-Path "$backupDir\BOOTIA32.EFI.bak")) {
        Copy-Item "$bootDir\BOOTIA32.EFI" "$backupDir\BOOTIA32.EFI.bak" -Force
    }

    $origBootmgfw = Join-Path $msBootDir 'bootmgfw.efi'
    $x64Bootmgfw  = Join-Path $msBootDir 'bootmgfw_x64.efi'
    if (Test-Path $origBootmgfw) {
        $bytes = [System.IO.File]::ReadAllBytes($origBootmgfw)
        if ($bytes.Length -gt 0x100) {
            $peOff = [System.BitConverter]::ToInt32($bytes, 0x3C)
            if (($peOff -gt 0) -and (($peOff + 6) -lt $bytes.Length)) {
                $mach = [System.BitConverter]::ToUInt16($bytes, $peOff + 4)
                if ($mach -eq 0x8664) {
                    Copy-Item $origBootmgfw $x64Bootmgfw -Force
                    Copy-Item $origBootmgfw "$backupDir\bootmgfw_ms_x64.efi" -Force
                    Write-Host "    Backed up 64-bit Microsoft bootmgfw.efi -> bootmgfw_x64.efi" -ForegroundColor Cyan
                }
            }
        }
    }

    # Deploy pure standalone dual-mode Quibble to \EFI\BOOT\
    Copy-Item $bootX64    "$bootDir\BOOTX64.EFI" -Force
    Copy-Item $bootIa32   "$bootDir\BOOTIA32.EFI" -Force
    Copy-Item $ntfsX64    "$bootDrvX64\ntfs.efi" -Force
    Copy-Item $ntfsIa32   "$bootDrvIa32\ntfs.efi" -Force
    Copy-Item $freeldrIni "$bootDir\freeldr.ini" -Force

    # Also deploy standalone IA32 Quibble to \EFI\Microsoft\Boot\bootmgfw.efi for 32-bit Windows BIOS fixed-USB-SSD boot
    if (Test-Path $msBootDir) {
        New-Item -ItemType Directory -Path $msDrvIa32 -Force | Out-Null
        Copy-Item $bootIa32   $origBootmgfw -Force
        Copy-Item $ntfsIa32   "$msDrvIa32\ntfs.efi" -Force
        Copy-Item $freeldrIni "$msBootDir\freeldr.ini" -Force
    }

    $ok = ((Get-FileHash $bootX64  -Algorithm SHA256).Hash -eq (Get-FileHash "$bootDir\BOOTX64.EFI"  -Algorithm SHA256).Hash) -and
          ((Get-FileHash $bootIa32 -Algorithm SHA256).Hash -eq (Get-FileHash "$bootDir\BOOTIA32.EFI" -Algorithm SHA256).Hash) -and
          ((Get-FileHash $ntfsX64  -Algorithm SHA256).Hash -eq (Get-FileHash "$bootDrvX64\ntfs.efi"  -Algorithm SHA256).Hash) -and
          ((Get-FileHash $ntfsIa32 -Algorithm SHA256).Hash -eq (Get-FileHash "$bootDrvIa32\ntfs.efi" -Algorithm SHA256).Hash)

    if (-not $ok) {
        throw "SHA256 verification mismatch on ESP after copy."
    }
    Write-Host "    [OK] Verified SHA256 hashes of standalone BOOTX64.EFI, BOOTIA32.EFI, and both ntfs.efi drivers." -ForegroundColor Green
} finally {
    if ($cleanupMode -eq 'diskpart') {
        $dpClean = @("select volume $targetDrive", "remove letter=$targetDrive", "exit") -join "`r`n"
        $dpFile = Join-Path $env:TEMP 'unmount_quibble_standalone_efi.txt'
        Set-Content -Path $dpFile -Value $dpClean -Encoding Ascii
        & diskpart.exe /s $dpFile | Out-Null
        Remove-Item $dpFile -Force -ErrorAction SilentlyContinue
    } elseif ($cleanupMode -eq 'mountvol') {
        & mountvol.exe "${targetDrive}:" /D | Out-Null
    }
}
