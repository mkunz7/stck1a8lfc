$ErrorActionPreference = 'Continue'
$shimX64  = Join-Path $PSScriptRoot 'BOOTX64.EFI'
$shimIa32 = Join-Path $PSScriptRoot 'BOOTIA32.EFI'

if (-not (Test-Path $shimIa32)) {
    Write-Host '[ERROR] Missing source BOOTIA32.EFI next to update_shim.ps1' -ForegroundColor Red
    exit 1
}

$targetDrive = $null
$cleanupMode = $null

foreach ($ch in [char[]]'DEFGHIJKLMNOPQRSTUVWXYZ') {
    if ((Test-Path "${ch}:\EFI\Microsoft\Boot\BCD") -and (Test-Path "${ch}:\EFI\BOOT")) {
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
        $dpFile = Join-Path $env:TEMP 'mount_tiny10efi.txt'
        Set-Content -Path $dpFile -Value $dpScript -Encoding Ascii
        & diskpart.exe /s $dpFile | Out-Null
        Remove-Item $dpFile -Force -ErrorAction SilentlyContinue
        Start-Sleep -Seconds 1
        if (Test-Path "${freeLetter}:\EFI\Microsoft\Boot\BCD") {
            $targetDrive = $freeLetter
            $cleanupMode = 'diskpart'
        }
    }

    if (-not $targetDrive) {
        Write-Host "    Trying mountvol ${freeLetter}: /S..."
        & mountvol.exe "${freeLetter}:" /S | Out-Null
        Start-Sleep -Seconds 1
        if (Test-Path "${freeLetter}:\EFI\Microsoft\Boot\BCD") {
            $targetDrive = $freeLetter
            $cleanupMode = 'mountvol'
        }
    }
}

if (-not $targetDrive) {
    Write-Host '[ERROR] Could not locate TINY10EFI partition.' -ForegroundColor Red
    exit 1
}

$bootDir = "${targetDrive}:\EFI\BOOT"
New-Item -ItemType Directory -Path $bootDir -Force | Out-Null

# Install BOOTIA32.EFI (EfiThunk32to64.efi for 32-bit Windows UEFI mode)
$dstIa32 = Join-Path $bootDir 'BOOTIA32.EFI'
Copy-Item $shimIa32 $dstIa32 -Force
$hSrc32 = (Get-FileHash $shimIa32 -Algorithm SHA256).Hash
$hDst32 = (Get-FileHash $dstIa32  -Algorithm SHA256).Hash

# Also install EfiThunk32to64 at \EFI\Microsoft\Boot\bootmgfw.efi (moving 64-bit bootmgfw -> bootmgfw_x64.efi)
# so 32-bit AMI Aptio F10 fixed-disk boot auto-launches without needing UEFI Shell
$msBootDir = "${targetDrive}:\EFI\Microsoft\Boot"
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
            }
        }
    }
    if (Test-Path $x64Bootmgfw) {
        Copy-Item $shimIa32 $origBootmgfw -Force
    }
}

# Also ensure BOOTX64.EFI (BayTrailWin64Shim for 64-bit Ubuntu UEFI mode) is up to date
$ok64 = $true
if (Test-Path $shimX64) {
    $dstX64 = Join-Path $bootDir 'BOOTX64.EFI'
    Copy-Item $shimX64 $dstX64 -Force
    $ok64 = ((Get-FileHash $shimX64 -Algorithm SHA256).Hash -eq (Get-FileHash $dstX64 -Algorithm SHA256).Hash)
}

if ($cleanupMode -eq 'diskpart') {
    $dpClean = @("select volume $targetDrive", "remove letter=$targetDrive", "exit") -join "`r`n"
    $dpFile = Join-Path $env:TEMP 'unmount_tiny10efi.txt'
    Set-Content -Path $dpFile -Value $dpClean -Encoding Ascii
    & diskpart.exe /s $dpFile | Out-Null
    Remove-Item $dpFile -Force -ErrorAction SilentlyContinue
} elseif ($cleanupMode -eq 'mountvol') {
    & mountvol.exe "${targetDrive}:" /D | Out-Null
}

if (($hSrc32 -eq $hDst32) -and $ok64) {
    Write-Host "    [OK] Installed \EFI\BOOT\BOOTIA32.EFI (EfiThunk32to64) & \EFI\BOOT\BOOTX64.EFI!" -ForegroundColor Green
    Write-Host "    BOOTIA32.EFI SHA256: $hDst32" -ForegroundColor Cyan
    exit 0
} else {
    Write-Host '[ERROR] SHA256 verification failed after copy.' -ForegroundColor Red
    exit 1
}
