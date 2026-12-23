@echo off
setlocal EnableExtensions
call :parse_flags %*

echo ============================================================================
echo   XpLinux-3D -- Remove 2D/3D Wrapper DLLs from a Game Folder
echo ============================================================================
echo.

set "RAW_ARG=%~1"
if defined RAW_ARG goto :have_input
echo Drag-and-drop a game folder, game .exe, or Desktop .lnk shortcut onto this
echo script to remove XpLinux-3D wrapper files, or enter its path below:
set "USER_IN="
set /p USER_IN="Game folder / .exe / .lnk: "
if not defined USER_IN goto :fail_input
set "RAW_ARG=%USER_IN%"

:have_input
call :resolve_target
if errorlevel 1 goto :end_fail

echo [*] Cleaning wrapper DLLs from: "%TARGET_DIR%"
set "REMOVED_ANY=0"

for %%F in (
    opengl32.dll
    wined3d.dll
    libwine.dll
    ddraw.dll
    ddraw.ini
    ddraw_opengl.ini
    ddraw_gdi.ini
    d3d8.dll
    d3d9.dll
    glide.dll
    glide2x.dll
    glide3x.dll
) do call :del_one "%%~F"

if not exist "%TARGET_DIR%\Shaders\interpolation\catmull-rom-bilinear.glsl" goto :done_clean
attrib -R "%TARGET_DIR%\Shaders\*.*" /S >nul 2>&1
rmdir /S /Q "%TARGET_DIR%\Shaders" >nul 2>&1
echo   [-] Removed Shaders\
set "REMOVED_ANY=1"

:done_clean
echo.
if "%REMOVED_ANY%"=="1" echo [OK] Wrapper files removed from "%TARGET_DIR%".
if "%REMOVED_ANY%"=="0" echo [*] No XpLinux-3D wrapper files were present in "%TARGET_DIR%".
goto :end_ok

:del_one
if not exist "%TARGET_DIR%\%~1" exit /b 0
attrib -R "%TARGET_DIR%\%~1" >nul 2>&1
del /f /q "%TARGET_DIR%\%~1" >nul 2>&1
if exist "%TARGET_DIR%\%~1" goto :del_warn
echo   [-] Removed %~1
set "REMOVED_ANY=1"
exit /b 0

:del_warn
echo   [!] Could not delete "%TARGET_DIR%\%~1" (is the game still running?)
exit /b 0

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
