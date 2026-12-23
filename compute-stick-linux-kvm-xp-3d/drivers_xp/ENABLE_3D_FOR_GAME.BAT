@echo off
setlocal EnableExtensions
call :parse_flags %*

echo ============================================================================
echo   XpLinux-3D -- Enable 3D Hardware Acceleration (DirectX 7/8/9 / OpenGL)
echo ============================================================================
echo.

set "RAW_ARG=%~1"
if defined RAW_ARG goto :have_input
echo Drag-and-drop a game folder, game .exe, or Desktop .lnk shortcut onto this
echo script, or enter its path below:
set "USER_IN="
set /p USER_IN="Game folder / .exe / .lnk: "
if not defined USER_IN goto :fail_input
set "RAW_ARG=%USER_IN%"

:have_input
call :resolve_target
if errorlevel 1 goto :end_fail

if "%FORCE_WINED3D%"=="1" goto :locate_src

set "DETECTED_2D="
for %%G in (
    "StarCraft.exe"
    "Diablo.exe"
    "hellfire.exe"
    "Warcraft II BNE.exe"
    "war2bne.exe"
    "C&C95.exe"
    "ra95.exe"
    "SUN.EXE"
    "ra2.exe"
    "gamemd.exe"
    "empires.exe"
    "empiresx.exe"
    "empires2.exe"
    "age2_x1.exe"
    "falloutw.exe"
    "fallout2.exe"
    "Baldur.exe"
    "torment.exe"
    "icewind.exe"
    "iwd2.exe"
    "Heroes2W.exe"
    "Heroes3.exe"
    "Heroes3 HD.exe"
) do if /I "%TARGET_EXE%"=="%%~G" set "DETECTED_2D=%%~G"

if defined DETECTED_2D goto :warn_2d_game

for %%G in (
    "StarCraft.exe"
    "Diablo.exe"
    "hellfire.exe"
    "Warcraft II BNE.exe"
    "war2bne.exe"
    "C&C95.exe"
    "ra95.exe"
    "SUN.EXE"
    "ra2.exe"
    "gamemd.exe"
    "empires.exe"
    "empiresx.exe"
    "empires2.exe"
    "age2_x1.exe"
    "falloutw.exe"
    "fallout2.exe"
    "Heroes3.exe"
) do if not defined DETECTED_2D if exist "%TARGET_DIR%\%%~G" set "DETECTED_2D=%%~G"

if not defined DETECTED_2D if exist "%TARGET_DIR%\game.exe" if exist "%TARGET_DIR%\blowfish.dll" set "DETECTED_2D=game.exe (Westwood 2D)"
if not defined DETECTED_2D goto :locate_src

:warn_2d_game
echo.
echo [!] DETECTED 2D DIRECTDRAW CLASSIC GAME: %DETECTED_2D%
echo     Target folder: "%TARGET_DIR%"
echo.
echo     8-bit/16-bit 2D DirectDraw classics (StarCraft, Diablo, C^&C, AoE, Fallout)
echo     work best with cnc-ddraw (ENABLE_2D_DDRAW_FOR_GAME.BAT), NOT WineD3D!
echo     WineD3D is meant for 3D Direct3D 7/8/9 games.
echo.

set "HELPER_2D="
if exist "%~dp0ENABLE_2D_DDRAW_FOR_GAME.BAT" set "HELPER_2D=%~dp0ENABLE_2D_DDRAW_FOR_GAME.BAT"
if not defined HELPER_2D if exist "C:\3DFX_WRAPPERS\ENABLE_2D_DDRAW_FOR_GAME.BAT" set "HELPER_2D=C:\3DFX_WRAPPERS\ENABLE_2D_DDRAW_FOR_GAME.BAT"

if not defined HELPER_2D goto :prompt_wined3d_only
if "%NO_PAUSE%"=="1" goto :delegate_2d

set "ANS="
set /p ANS="Run ENABLE_2D_DDRAW_FOR_GAME.BAT instead? [Y=Recommended / W=Force WineD3D / Q=Cancel] (default=Y): "
if not defined ANS goto :delegate_2d
if /I "%ANS%"=="Y" goto :delegate_2d
if /I "%ANS%"=="W" goto :locate_src
echo [*] Cancelled without modifying "%TARGET_DIR%".
goto :end_ok

:delegate_2d
echo [*] Delegating to "%HELPER_2D%" ...
if "%NO_PAUSE%"=="1" call "%HELPER_2D%" "%TARGET_DIR%" /Y
if not "%NO_PAUSE%"=="1" call "%HELPER_2D%" "%TARGET_DIR%"
exit /b %ERRORLEVEL%

:prompt_wined3d_only
if "%NO_PAUSE%"=="1" goto :end_fail
set "ANS="
set /p ANS="ENABLE_2D_DDRAW_FOR_GAME.BAT not found. Force WineD3D anyway? [W=Force / Q=Cancel]: "
if /I "%ANS%"=="W" goto :locate_src
goto :end_fail

:locate_src
set "SRC_DIR="
if exist "%~dp0DIRECTX_TO_OPENGL\wined3d.dll" if exist "%~dp0DIRECTX_TO_OPENGL\opengl32.dll" set "SRC_DIR=%~dp0DIRECTX_TO_OPENGL"
if not defined SRC_DIR if exist "%~dp0WINED3D_DX\wined3d.dll" if exist "%~dp0WINED3D_DX\opengl32.dll" set "SRC_DIR=%~dp0WINED3D_DX"
if not defined SRC_DIR if exist "C:\3DFX_WRAPPERS\DIRECTX_TO_OPENGL\wined3d.dll" if exist "C:\3DFX_WRAPPERS\DIRECTX_TO_OPENGL\opengl32.dll" set "SRC_DIR=C:\3DFX_WRAPPERS\DIRECTX_TO_OPENGL"
if not defined SRC_DIR goto :err_no_src

echo [*] Source wrappers : "%SRC_DIR%"
echo [*] Target game dir : "%TARGET_DIR%"

if not exist "%TARGET_DIR%\ddraw.ini" goto :copy_3d_files
echo [*] Removing previous cnc-ddraw config (ddraw.ini) from "%TARGET_DIR%"...
attrib -R "%TARGET_DIR%\ddraw.ini" >nul 2>&1
del /f /q "%TARGET_DIR%\ddraw.ini" >nul 2>&1
attrib -R "%TARGET_DIR%\ddraw_opengl.ini" >nul 2>&1
del /f /q "%TARGET_DIR%\ddraw_opengl.ini" >nul 2>&1
attrib -R "%TARGET_DIR%\ddraw_gdi.ini" >nul 2>&1
del /f /q "%TARGET_DIR%\ddraw_gdi.ini" >nul 2>&1

:copy_3d_files
for %%F in (opengl32.dll wined3d.dll ddraw.dll d3d8.dll d3d9.dll) do call :copy_one "%%~F"
if errorlevel 1 goto :end_fail
if exist "%SRC_DIR%\libwine.dll" call :copy_one "libwine.dll"
if errorlevel 1 goto :end_fail

echo.
echo [OK] Hardware 3D wrappers (WineD3D + qemu-3dfx OpenGL) installed in:
echo      "%TARGET_DIR%"
goto :end_ok

:copy_one
if exist "%TARGET_DIR%\%~1" attrib -R "%TARGET_DIR%\%~1" >nul 2>&1
copy /Y "%SRC_DIR%\%~1" "%TARGET_DIR%\%~1" >nul
if errorlevel 1 goto :copy_failed
attrib -R "%TARGET_DIR%\%~1" >nul 2>&1
echo   [+] Installed %~1
exit /b 0

:copy_failed
echo [ERROR] Failed to copy "%~1" to "%TARGET_DIR%".
exit /b 5

:err_no_src
echo [ERROR] Could not locate DIRECTX_TO_OPENGL wrapper files!
echo         Run INSTALL_3D_DRIVERS.BAT from the XP3D_DRIVERS CD-ROM first.
goto :end_fail

:fail_input
echo [ERROR] No path entered.
goto :end_fail

:parse_flags
set "NO_PAUSE=0"
set "FORCE_WINED3D=0"
set "USE_GDI=0"
if /I "%~2"=="/Y" set "NO_PAUSE=1"
if /I "%~2"=="--nopause" set "NO_PAUSE=1"
if /I "%~2"=="--gdi" set "USE_GDI=1"
if /I "%~2"=="/gdi" set "USE_GDI=1"
if /I "%~2"=="--force-wined3d" set "FORCE_WINED3D=1"
if /I "%~3"=="/Y" set "NO_PAUSE=1"
if /I "%~3"=="--nopause" set "NO_PAUSE=1"
if /I "%~3"=="--gdi" set "USE_GDI=1"
if /I "%~3"=="/gdi" set "USE_GDI=1"
if /I "%~3"=="--force-wined3d" set "FORCE_WINED3D=1"
exit /b 0

:resolve_target
set "TARGET_DIR="
set "TARGET_EXE="
set "WAS_LNK=0"
if not defined RAW_ARG goto :err_empty_input
set "RAW_ARG=%RAW_ARG:"=%"
if not defined RAW_ARG goto :err_empty_input

for %%I in ("%RAW_ARG%") do set "ARG_EXT=%%~xI"
if /I not "%ARG_EXT%"==".lnk" goto :after_lnk

if not exist "%RAW_ARG%" goto :err_not_found
set "WAS_LNK=1"
echo [*] Resolving shortcut (.lnk): "%RAW_ARG%"
set "VBS_TMP=%TEMP%\xp3d_lnk_%RANDOM%_%RANDOM%.vbs"
set "VBS_OUT=%TEMP%\xp3d_out_%RANDOM%_%RANDOM%.txt"
> "%VBS_TMP%" echo On Error Resume Next
>>"%VBS_TMP%" echo Set sh = CreateObject("WScript.Shell")
>>"%VBS_TMP%" echo Set sc = sh.CreateShortcut(WScript.Arguments(0))
>>"%VBS_TMP%" echo If Len(sc.TargetPath) ^> 0 Then
>>"%VBS_TMP%" echo   WScript.Echo sc.TargetPath
>>"%VBS_TMP%" echo Else
>>"%VBS_TMP%" echo   WScript.Echo sc.WorkingDirectory
>>"%VBS_TMP%" echo End If

"%SystemRoot%\system32\cscript.exe" //nologo "%VBS_TMP%" "%RAW_ARG%" > "%VBS_OUT%" 2>nul
set "LNK_TARGET="
if exist "%VBS_OUT%" set /p LNK_TARGET=<"%VBS_OUT%"
del /f /q "%VBS_TMP%" "%VBS_OUT%" >nul 2>&1

if not defined LNK_TARGET goto :err_bad_lnk
set "RAW_ARG=%LNK_TARGET:"=%"
echo [*] Shortcut target: "%RAW_ARG%"

:after_lnk
if not exist "%RAW_ARG%" goto :err_not_found
if exist "%RAW_ARG%\*" goto :target_is_dir

for %%F in ("%RAW_ARG%") do set "RAW_DIR=%%~dpF" & set "TARGET_EXE=%%~nxF"
for %%D in ("%RAW_DIR%\.") do set "TARGET_DIR=%%~fD"
goto :validate_safe_dir

:target_is_dir
for %%D in ("%RAW_ARG%\.") do set "TARGET_DIR=%%~fD"

:validate_safe_dir
if not defined TARGET_DIR goto :err_not_found
for %%D in ("%TARGET_DIR%") do if /I "%%~fD"=="%%~dD\" goto :err_unsafe_dir
for %%S in ("%~dp0.") do set "SELF_DIR=%%~fS"
if /I "%TARGET_DIR%"=="%SELF_DIR%" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="%SystemRoot%" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="%SystemRoot%\system32" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="%SystemRoot%\SysWOW64" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="%USERPROFILE%\Desktop" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="%ALLUSERSPROFILE%\Desktop" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="C:\3DFX_WRAPPERS" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="C:\3DFX_WRAPPERS\OPENGL_ONLY" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="C:\3DFX_WRAPPERS\DIRECTX_TO_OPENGL" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="C:\3DFX_WRAPPERS\CNC_DDRAW_2D" goto :err_unsafe_dir

set "WRITE_PROBE=%TARGET_DIR%\.xp3d_write_%RANDOM%.tmp"
> "%WRITE_PROBE%" echo test 2>nul
if not exist "%WRITE_PROBE%" goto :err_read_only
del /f /q "%WRITE_PROBE%" >nul 2>&1
exit /b 0

:err_empty_input
echo [ERROR] No game folder, .exe, or .lnk shortcut was provided.
exit /b 2

:err_not_found
echo [ERROR] Target path does not exist: "%RAW_ARG%"
exit /b 2

:err_bad_lnk
echo [ERROR] Could not resolve .lnk shortcut target via WScript.Shell.
echo         Please pass the installed game folder directly (for example C:\Program Files\Starcraft).
exit /b 2

:err_unsafe_dir
echo [ERROR] Refusing to modify protected/system/wrapper folder: "%TARGET_DIR%"
echo         Pass an installed game folder such as C:\Program Files\YourGame.
exit /b 3

:err_read_only
echo [ERROR] Target folder is not writable (read-only media or CD-ROM?): "%TARGET_DIR%"
echo         Pass the installed game folder on C:\ instead of the CD-ROM drive.
exit /b 4

:end_fail
echo.
if not "%NO_PAUSE%"=="1" pause
exit /b 1

:end_ok
echo.
if not "%NO_PAUSE%"=="1" pause
exit /b 0
