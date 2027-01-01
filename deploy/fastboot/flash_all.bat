@echo off
setlocal DisableDelayedExpansion
chcp 65001 >nul 2>&1
:: Xiaomi Pad 5 Pro (elish) HyperOS 4 (OS4.0.6.0) + Linux 6.18.32 Fastboot Flash Script (Clean All)
:: CLI: flash_all.bat --erase-data [-s SERIAL] [--no-magisk|--ksu]

set "BASE_DIR=%~dp0"
set "IMG_DIR=%BASE_DIR%images"
set "PATH=%BASE_DIR%;%PATH%"
setlocal EnableDelayedExpansion

set "ERASE_CONFIRMED=0"
set "SERIAL="

:parse_fb_args
if "%~1"=="" goto fb_args_done
if /I "%~1"=="--erase-data" (
    set "ERASE_CONFIRMED=1"
    shift
    goto parse_fb_args
)
if /I "%~1"=="--no-magisk" (
    set "ELISH_NO_MAGISK=1"
    shift
    goto parse_fb_args
)
if /I "%~1"=="--ksu" (
    set "ELISH_KSU=1"
    shift
    goto parse_fb_args
)
if /I "%~1"=="-s" (
    if defined SERIAL (
        echo Stopped before flashing. Specify -s only once.
        exit /B 1
    )
    if "%~2"=="" (
        echo Stopped before flashing. Missing serial after -s.
        exit /B 1
    )
    set "SERIAL=%~2"
    shift
    shift
    goto parse_fb_args
)
echo Stopped before flashing. Unknown argument: %~1
echo Clean install accepts only: --erase-data, -s SERIAL, --no-magisk, --ksu
exit /B 1

:fb_args_done
if not "!ERASE_CONFIRMED!"=="1" (
    echo Stopped before flashing. This script wipes ALL user data.
    echo Back up first and run from Command Prompt ^(cmd^) or PowerShell:
    echo   flash_all.bat --erase-data
    call :pause_if_explorer
    exit /B 1
)
if not exist "!IMG_DIR!\metadata.img" (
    echo Stopped before flashing. Missing required image: !IMG_DIR!\metadata.img
    exit /B 1
)
for %%F in ("!IMG_DIR!\metadata.img") do if %%~zF EQU 0 (
    echo Stopped before flashing. Empty required image: !IMG_DIR!\metadata.img
    exit /B 1
)

where fastboot.exe >nul 2>&1
if errorlevel 1 (
    echo Stopped before flashing. fastboot.exe not found in PATH or script directory.
    echo Install Android SDK Platform-Tools and add it to PATH.
    exit /B 1
)

:: Lock validation, wipe, and reboot onto one exact USB Fastboot serial.
if not defined SERIAL set "SERIAL=!ANDROID_SERIAL!"
if defined SERIAL goto validate_serial
for /f "tokens=1,2" %%D in ('fastboot devices 2^>nul') do if /I "%%E"=="fastboot" (
    if defined SERIAL (
        echo Stopped before flashing. Multiple Fastboot devices detected. Specify -s SERIAL.
        exit /B 1
    )
    set "SERIAL=%%D"
)

:validate_serial
if not defined SERIAL (
    echo Stopped before flashing. No Fastboot device detected.
    echo Power off the tablet, hold Power + Volume Down to enter Fastboot, and check USB driver.
    exit /B 1
)
if /I "!SERIAL!"=="unknown" (
    echo Stopped before flashing. Invalid Fastboot serial: !SERIAL!
    exit /B 1
)
if "!SERIAL:~0,1!"=="-" (
    echo Stopped before flashing. Invalid Fastboot serial: !SERIAL!
    exit /B 1
)
for /f "eol=- delims=0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_-" %%C in ("!SERIAL!") do (
    if not "%%C"=="" (
        echo Stopped before flashing. Invalid characters in Fastboot serial: !SERIAL!
        exit /B 1
    )
)
for /f "tokens=1,2" %%D in ('fastboot devices 2^>nul') do (
    if /I "%%D:%%E"=="!SERIAL!:fastboot" goto target_ready
)
echo Selected Fastboot device !SERIAL! not connected. Nothing flashed.
exit /B 1

:target_ready
set "FB_ONLY_ARGS=-s !SERIAL!"
set "ELISH_CLEAN_INSTALL=1"
call "!BASE_DIR!flash_all_except_storage.bat" --erase-data !FB_ONLY_ARGS!
if errorlevel 1 exit /B 1

fastboot !FB_ONLY_ARGS! erase userdata || (echo Erase userdata error & exit /B 1)
fastboot !FB_ONLY_ARGS! format:f2fs userdata || (echo Format userdata error & exit /B 1)

fastboot !FB_ONLY_ARGS! flash metadata "!IMG_DIR!\metadata.img" || (echo Flash metadata error & exit /B 1)

fastboot !FB_ONLY_ARGS! set_active a || fastboot !FB_ONLY_ARGS! --set-active=a || (echo Set active slot a error & exit /B 1)
fastboot !FB_ONLY_ARGS! continue || fastboot !FB_ONLY_ARGS! reboot || (echo Reboot error & exit /B 1)
exit /B 0

:pause_if_explorer
set LAUNCH_CMD=!CMDCMDLINE:"=#!
if not "!LAUNCH_CMD!"=="!LAUNCH_CMD:/c ##=!" pause
exit /B 0
