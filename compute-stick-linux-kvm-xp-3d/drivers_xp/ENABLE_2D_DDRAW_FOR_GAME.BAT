@echo off
setlocal EnableExtensions
call :parse_flags %*

echo ============================================================================
echo   XpLinux-3D -- Enable 2D DirectDraw Wrapper (cnc-ddraw v7.1.0.0)
echo   For StarCraft, Diablo, Command ^& Conquer, Age of Empires, Fallout, etc.
echo ============================================================================
echo.

set "RAW_ARG=%~1"
if defined RAW_ARG goto :have_input
echo Drag-and-drop a 2D game folder, game .exe, or Desktop .lnk shortcut onto
echo this script, or enter its path below:
set "USER_IN="
set /p USER_IN="Game folder / .exe / .lnk: "
if not defined USER_IN goto :fail_input
set "RAW_ARG=%USER_IN%"

:have_input
call :resolve_target
if errorlevel 1 goto :end_fail

set "SRC_DIR="
if exist "%~dp0CNC_DDRAW_2D\ddraw.dll" set "SRC_DIR=%~dp0CNC_DDRAW_2D"
if not defined SRC_DIR if exist "C:\3DFX_WRAPPERS\CNC_DDRAW_2D\ddraw.dll" set "SRC_DIR=C:\3DFX_WRAPPERS\CNC_DDRAW_2D"
if not defined SRC_DIR if exist "%~dp0ddraw.dll" if exist "%~dp0ddraw_opengl.ini" set "SRC_DIR=%~dp0."
if not defined SRC_DIR goto :err_no_src

for %%S in ("%SRC_DIR%\.") do set "SRC_DIR=%%~fS"

set "GL_DLL="
if exist "%SRC_DIR%\opengl32.dll" set "GL_DLL=%SRC_DIR%\opengl32.dll"
if not defined GL_DLL if exist "%~dp0OPENGL_ONLY\opengl32.dll" set "GL_DLL=%~dp0OPENGL_ONLY\opengl32.dll"
if not defined GL_DLL if exist "%~dp0OPENGL\opengl32.dll" set "GL_DLL=%~dp0OPENGL\opengl32.dll"
if not defined GL_DLL if exist "C:\3DFX_WRAPPERS\OPENGL_ONLY\opengl32.dll" set "GL_DLL=C:\3DFX_WRAPPERS\OPENGL_ONLY\opengl32.dll"

echo [*] Source cnc-ddraw : "%SRC_DIR%"
echo [*] Target game dir  : "%TARGET_DIR%"

rem Remove conflicting WineD3D DLLs if ENABLE_3D_FOR_GAME.BAT was previously used here
for %%W in (wined3d.dll libwine.dll d3d8.dll d3d9.dll) do call :remove_stale "%%~W"

call :copy_from "%SRC_DIR%\ddraw.dll" "ddraw.dll"
if errorlevel 1 goto :end_fail

call :copy_from "%SRC_DIR%\ddraw_opengl.ini" "ddraw_opengl.ini"
if errorlevel 1 goto :end_fail

call :copy_from "%SRC_DIR%\ddraw_gdi.ini" "ddraw_gdi.ini"
if errorlevel 1 goto :end_fail

if /I "%TARGET_EXE%"=="StarCraft.exe" set "USE_GDI=1"
if exist "%TARGET_DIR%\StarCraft.exe" set "USE_GDI=1"
if "%USE_GDI%"=="1" goto :install_gdi_mode

if not defined GL_DLL goto :fallback_no_gl
call :copy_from "%GL_DLL%" "opengl32.dll"
if errorlevel 1 goto :end_fail
call :copy_from "%SRC_DIR%\ddraw_opengl.ini" "ddraw.ini"
if errorlevel 1 goto :end_fail
set "ACTIVE_MODE=OpenGL hardware upscaling (renderer=opengl + qemu-3dfx opengl32.dll)"
goto :copy_shaders

:fallback_no_gl
echo [!] Notice: qemu-3dfx opengl32.dll not found alongside CNC_DDRAW_2D;
echo     selecting pure GDI fallback config (ddraw_gdi.ini) automatically.
goto :install_gdi_mode

:install_gdi_mode
if exist "%TARGET_DIR%\opengl32.dll" attrib -R "%TARGET_DIR%\opengl32.dll" >nul 2>&1
if exist "%TARGET_DIR%\opengl32.dll" del /f /q "%TARGET_DIR%\opengl32.dll" >nul 2>&1
call :copy_from "%SRC_DIR%\ddraw_gdi.ini" "ddraw.ini"
if errorlevel 1 goto :end_fail
set "ACTIVE_MODE=Pure Win32 GDI fallback (renderer=gdi, no opengl32.dll)"

:copy_shaders
if not exist "%SRC_DIR%\Shaders\*" goto :finish_2d
xcopy /E /I /Y /Q "%SRC_DIR%\Shaders" "%TARGET_DIR%\Shaders" >nul
if errorlevel 1 goto :err_shaders
attrib -R "%TARGET_DIR%\Shaders\*.*" /S >nul 2>&1
echo   [+] Installed Shaders\

:finish_2d
echo.
echo [OK] cnc-ddraw v7.1.0.0 installed in: "%TARGET_DIR%"
echo      Active mode : %ACTIVE_MODE%
echo      Switch to GDI fallback anytime: copy /Y ddraw_gdi.ini ddraw.ini
goto :end_ok

:remove_stale
if not exist "%TARGET_DIR%\%~1" exit /b 0
attrib -R "%TARGET_DIR%\%~1" >nul 2>&1
del /f /q "%TARGET_DIR%\%~1" >nul 2>&1
echo   [-] Removed conflicting WineD3D file: %~1
exit /b 0

:copy_from
if exist "%TARGET_DIR%\%~2" attrib -R "%TARGET_DIR%\%~2" >nul 2>&1
copy /Y "%~1" "%TARGET_DIR%\%~2" >nul
if errorlevel 1 goto :copy_failed
attrib -R "%TARGET_DIR%\%~2" >nul 2>&1
echo   [+] Installed %~2
exit /b 0

:copy_failed
echo [ERROR] Failed to copy "%~2" into "%TARGET_DIR%".
exit /b 5

:err_shaders
echo [ERROR] Failed to copy Shaders directory into "%TARGET_DIR%\Shaders".
goto :end_fail

:err_no_src
echo [ERROR] Could not locate CNC_DDRAW_2D wrapper files!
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
