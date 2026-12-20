$ErrorActionPreference = 'Stop'

$targetDrive = $null
$cleanupMode = $null

foreach ($ch in [char[]]'DEFGHIJKLMNOPQRSTUVWXYZ') {
    if (Test-Path "${ch}:\EFI\Backup_PreStandalone") {
        $targetDrive = [string]$ch
        break
    }
}

if (-not $targetDrive) {
    $freeLetter = 'S'
    foreach ($cand in [char[]]'STUVWXYZ') {
        if (-not (Test-Path "${cand}:\")) { $freeLetter = [string]$cand; break }
    }
    $cPart = Get-Partition -DriveLetter C -ErrorAction SilentlyContinue
    if ($cPart) {
        $dpScript = @("select disk $($cPart.DiskNumber)", "select partition 1", "assign letter=$freeLetter", "exit") -join "`r`n"
        $dpFile = Join-Path $env:TEMP 'mount_restore_efi.txt'
        Set-Content -Path $dpFile -Value $dpScript -Encoding Ascii
        & diskpart.exe /s $dpFile | Out-Null
        Remove-Item $dpFile -Force -ErrorAction SilentlyContinue
        Start-Sleep -Seconds 1
        if (Test-Path "${freeLetter}:\EFI") {
            $targetDrive = $freeLetter
            $cleanupMode = 'diskpart'
        }
    }
}

if (-not $targetDrive) {
    Write-Host '[ERROR] Could not locate EFI System Partition backup.' -ForegroundColor Red
    exit 1
}

try {
    $bootDir   = "${targetDrive}:\EFI\BOOT"
    $msBootDir = "${targetDrive}:\EFI\Microsoft\Boot"
    $backupDir = "${targetDrive}:\EFI\Backup_PreStandalone"

    if (Test-Path "$backupDir\BOOTX64.EFI.bak") {
        Copy-Item "$backupDir\BOOTX64.EFI.bak" "$bootDir\BOOTX64.EFI" -Force
        Write-Host "[OK] Restored previous \EFI\BOOT\BOOTX64.EFI" -ForegroundColor Green
    }
    if (Test-Path "$backupDir\BOOTIA32.EFI.bak") {
        Copy-Item "$backupDir\BOOTIA32.EFI.bak" "$bootDir\BOOTIA32.EFI" -Force
        Write-Host "[OK] Restored previous \EFI\BOOT\BOOTIA32.EFI" -ForegroundColor Green
    }
    if (Test-Path "$backupDir\bootmgfw_ms_x64.efi") {
        Copy-Item "$backupDir\bootmgfw_ms_x64.efi" "$msBootDir\bootmgfw.efi" -Force
        Write-Host "[OK] Restored 64-bit Microsoft \EFI\Microsoft\Boot\bootmgfw.efi" -ForegroundColor Green
    } elseif (Test-Path "$msBootDir\bootmgfw_x64.efi") {
        Copy-Item "$msBootDir\bootmgfw_x64.efi" "$msBootDir\bootmgfw.efi" -Force
        Write-Host "[OK] Restored 64-bit Microsoft \EFI\Microsoft\Boot\bootmgfw.efi" -ForegroundColor Green
    }
} finally {
    if ($cleanupMode -eq 'diskpart') {
        $dpClean = @("select volume $targetDrive", "remove letter=$targetDrive", "exit") -join "`r`n"
        $dpFile = Join-Path $env:TEMP 'unmount_restore_efi.txt'
        Set-Content -Path $dpFile -Value $dpClean -Encoding Ascii
        & diskpart.exe /s $dpFile | Out-Null
        Remove-Item $dpFile -Force -ErrorAction SilentlyContinue
    }
}
