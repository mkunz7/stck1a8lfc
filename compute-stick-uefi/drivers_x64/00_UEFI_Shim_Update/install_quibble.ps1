$ErrorActionPreference = 'Continue'

$shimIa32   = Join-Path $PSScriptRoot 'BOOTIA32.EFI'
$shimX64    = Join-Path $PSScriptRoot 'BOOTX64.EFI'
$quibbleEfi = Join-Path $PSScriptRoot 'quibble\quibble.efi'
$ntfsEfi    = Join-Path $PSScriptRoot 'quibble\drivers\ntfs.efi'
$freeldrIni = Join-Path $PSScriptRoot 'freeldr.ini'

foreach ($req in @($shimIa32, $quibbleEfi, $ntfsEfi, $freeldrIni)) {
    if (-not (Test-Path $req)) {
        Write-Host "[ERROR] Missing required file: $req" -ForegroundColor Red
        exit 1
    }
}

$targetDrive = $null
$cleanupMode = $null

foreach ($ch in [char[]]'DEFGHIJKLMNOPQRSTUVWXYZ') {
    if ((Test-Path "${ch}:\EFI\BOOT") -and ((Test-Path "${ch}:\EFI\Microsoft\Boot\BCD") -or (Test-Path "${ch}:\EFI\quibble"))) {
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
        $dpFile = Join-Path $env:TEMP 'mount_quibble_efi.txt'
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

$bootDir     = "${targetDrive}:\EFI\BOOT"
$quibDir     = "${targetDrive}:\EFI\quibble"
$quibDrvDir  = "${targetDrive}:\EFI\quibble\drivers"
$msBootDir   = "${targetDrive}:\EFI\Microsoft\Boot"

New-Item -ItemType Directory -Path $bootDir    -Force | Out-Null
New-Item -ItemType Directory -Path $quibDir    -Force | Out-Null
New-Item -ItemType Directory -Path $quibDrvDir -Force | Out-Null

# 1. Deploy altered Quibble (quibble.efi + drivers\ntfs.efi + freeldr.ini + dedicated quibble_ia32.efi launcher)
Copy-Item $quibbleEfi (Join-Path $quibDir 'quibble.efi') -Force
Copy-Item $ntfsEfi    (Join-Path $quibDrvDir 'ntfs.efi') -Force
Copy-Item $freeldrIni (Join-Path $quibDir 'freeldr.ini') -Force
Copy-Item $shimIa32   (Join-Path $quibDir 'quibble_ia32.efi') -Force

# 2. Deploy upgraded EfiThunk32to64 (with 64-bit DriverBinding + Dual-Boot Quibble / BootMgr menu)
$dstIa32 = Join-Path $bootDir 'BOOTIA32.EFI'
Copy-Item $shimIa32 $dstIa32 -Force

# 3. Non-destructively update \EFI\Microsoft\Boot\bootmgfw.efi for automatic 32-bit F10 fixed-disk boot
#    while preserving genuine 64-bit Microsoft Boot Manager at \EFI\Microsoft\Boot\bootmgfw_x64.efi!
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
                Write-Host "    Backed up 64-bit Microsoft bootmgfw.efi -> bootmgfw_x64.efi" -ForegroundColor Cyan
            }
        }
    }
    if (Test-Path $x64Bootmgfw) {
        Copy-Item $shimIa32 $origBootmgfw -Force
    }
}

if (Test-Path $shimX64) {
    Copy-Item $shimX64 (Join-Path $bootDir 'BOOTX64.EFI') -Force
}

$ok = ((Get-FileHash $quibbleEfi -Algorithm SHA256).Hash -eq (Get-FileHash (Join-Path $quibDir 'quibble.efi') -Algorithm SHA256).Hash) -and
      ((Get-FileHash $ntfsEfi    -Algorithm SHA256).Hash -eq (Get-FileHash (Join-Path $quibDrvDir 'ntfs.efi') -Algorithm SHA256).Hash) -and
      ((Get-FileHash $shimIa32   -Algorithm SHA256).Hash -eq (Get-FileHash $dstIa32 -Algorithm SHA256).Hash)

if ($cleanupMode -eq 'diskpart') {
    $dpClean = @("select volume $targetDrive", "remove letter=$targetDrive", "exit") -join "`r`n"
    $dpFile = Join-Path $env:TEMP 'unmount_quibble_efi.txt'
    Set-Content -Path $dpFile -Value $dpClean -Encoding Ascii
    & diskpart.exe /s $dpFile | Out-Null
    Remove-Item $dpFile -Force -ErrorAction SilentlyContinue
} elseif ($cleanupMode -eq 'mountvol') {
    & mountvol.exe "${targetDrive}:" /D | Out-Null
}

if ($ok) {
    Write-Host "    [OK] Installed Altered Quibble + ntfs.efi + EfiThunk32to64 Dual-Boot Selector!" -ForegroundColor Green
    exit 0
} else {
    Write-Host "[ERROR] SHA256 verification failed after copying Quibble files." -ForegroundColor Red
    exit 1
}
