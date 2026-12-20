@echo off
setlocal
net session >nul 2>&1
if %errorlevel% neq 0 (
    powershell -NoProfile -ExecutionPolicy Bypass -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
    exit /b
)
echo Extending C: volume across all remaining unallocated space on the USB SSD...
(
echo select volume C
echo extend
echo exit
) | diskpart
echo.
echo Done! Current C: drive capacity:
powershell -NoProfile -Command "Get-Volume -DriveLetter C | Format-Table DriveLetter,FileSystemLabel,@{N='SizeGB';E={[math]::Round($_.Size/1GB,1)}},@{N='FreeGB';E={[math]::Round($_.SizeRemaining/1GB,1)}}"
pause
