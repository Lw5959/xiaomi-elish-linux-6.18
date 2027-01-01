@echo off
setlocal DisableDelayedExpansion
chcp 65001 >nul 2>&1
:: Xiaomi Pad 5 Pro (elish) HyperOS 4 (OS4.0.6.0) + Linux 6.18.32 Fastboot Flash Script (Keep User Storage)
:: CLI: flash_all_except_storage.bat --keep-data [-s SERIAL] [--no-magisk|--ksu]

set "BASE_DIR=%~dp0"
set "IMG_DIR=%BASE_DIR%images"
set "PATH=%BASE_DIR%;%PATH%"
setlocal EnableDelayedExpansion

set "NO_MAGISK=!ELISH_NO_MAGISK!"
if "!NO_MAGISK!"=="" set "NO_MAGISK=0"
set "USE_KSU=!ELISH_KSU!"
if "!USE_KSU!"=="" set "USE_KSU=0"
set "FB_ARGS="
set "REQUESTED="
set "KEEP_DATA=0"
set "CLEAN=0"
if /I "!ELISH_CLEAN_INSTALL!:%~1"=="1:--erase-data" (
    set "CLEAN=1"
    shift
)

:parse_args
if "%~1"=="" goto args_done
if /I "%~1"=="--keep-data" (
    set "KEEP_DATA=1"
    shift
    goto parse_args
)
if /I "%~1"=="--from-v3" (
    set "KEEP_DATA=1"
    shift
    goto parse_args
)
if /I "%~1"=="-s" (
    if "%~2"=="" (
        echo Stopped before flashing. Missing serial after -s.
        exit /B 1
    )
    if defined REQUESTED (
        echo Stopped before flashing. Specify -s only once.
        exit /B 1
    )
    set "REQUESTED=%~2"
    shift
    shift
    goto parse_args
)
if /I "%~1"=="--no-magisk" (
    set "NO_MAGISK=1"
    shift
    goto parse_args
)
if /I "%~1"=="--ksu" (
    set "USE_KSU=1"
    shift
    goto parse_args
)
echo Stopped before flashing. Unknown argument: %~1
echo Supported arguments: --keep-data, -s SERIAL, --no-magisk, --ksu
exit /B 1

:args_done
if "!NO_MAGISK!!USE_KSU!"=="11" (
    echo Stopped before flashing. Cannot combine --no-magisk and --ksu.
    exit /B 1
)
if not defined REQUESTED set "REQUESTED=!ANDROID_SERIAL!"
if not defined REQUESTED goto serial_checked
if /I "!REQUESTED!"=="unknown" (
    echo Stopped before flashing. Invalid serial: !REQUESTED!
    exit /B 1
)
if "!REQUESTED:~0,1!"=="-" (
    echo Stopped before flashing. Invalid serial: !REQUESTED!
    exit /B 1
)
for /f "eol=- delims=0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_-" %%C in ("!REQUESTED!") do (
    if not "%%C"=="" (
        echo Stopped before flashing. Invalid characters in serial: !REQUESTED!
        exit /B 1
    )
)
set "FB_ARGS=-s !REQUESTED!"

:serial_checked
if "!KEEP_DATA!!CLEAN!"=="11" (
    echo Stopped before flashing. Do not use the clean script with --keep-data.
    exit /B 1
)
if "!KEEP_DATA!!CLEAN!"=="00" (
    echo Stopped before flashing. Back up first, unlock Android, and pass --keep-data.
    echo Run from Command Prompt ^(cmd^) or PowerShell:
    echo   flash_all_except_storage.bat --keep-data
    call :pause_if_explorer
    exit /B 1
)

where fastboot.exe >nul 2>&1
if errorlevel 1 (
    echo Stopped before flashing. fastboot.exe not found in PATH or script directory.
    echo Install Android SDK Platform-Tools and add it to PATH.
    exit /B 1
)

if "!CLEAN!"=="1" (
    if not defined FB_ARGS (
        echo Stopped before flashing. Clean install requires a locked Fastboot serial.
        exit /B 1
    )
    set "FB_PATH="
    for /f "delims=" %%F in ('where fastboot.exe 2^>nul') do if not defined FB_PATH set "FB_PATH=%%~dpF"
    if not defined FB_PATH (
        echo Stopped before flashing. Cannot locate fastboot.exe directory.
        exit /B 1
    )
    if not exist "!FB_PATH!make_f2fs.exe" (
        echo Stopped before flashing. make_f2fs.exe not found next to fastboot.exe ^(!FB_PATH!^).
        echo Install complete Android SDK Platform-Tools with make_f2fs.exe.
        exit /B 1
    )
    set "UD_TYPE="
    for /f "tokens=1,2,* delims=: " %%A in ('fastboot !FB_ARGS! getvar partition-type:userdata 2^>^&1') do (
        if /I "%%A:%%B"=="partition-type:userdata" set "UD_TYPE=%%C"
    )
    if not defined UD_TYPE (
        echo Stopped before flashing. Cannot confirm partition-type:userdata from fastboot.
        exit /B 1
    )
    set "UD_SIZE="
    for /f "tokens=1,2,* delims=: " %%A in ('fastboot !FB_ARGS! getvar partition-size:userdata 2^>^&1') do (
        if /I "%%A:%%B"=="partition-size:userdata" set "UD_SIZE=%%C"
    )
    if not defined UD_SIZE (
        echo Stopped before flashing. Cannot confirm partition-size:userdata from fastboot.
        exit /B 1
    )
)

:: Resolve Linux 6.18.32 boot image (boot.img = Magisk v31.1, boot_noroot.img = pure GKI no-root, boot_ksu.img = KernelSU v3.3.2 LKM)
if "!USE_KSU!"=="1" (
    set "BOOT_IMG=!IMG_DIR!\boot_ksu.img"
) else if "!NO_MAGISK!"=="1" (
    set "BOOT_IMG=!IMG_DIR!\boot_noroot.img"
) else (
    set "BOOT_IMG=!IMG_DIR!\boot.img"
)
set "DTBO_IMG=!IMG_DIR!\dtbo.img"
set "VBOOT_IMG=!IMG_DIR!\vendor_boot.img"

for %%F in ("!IMG_DIR!\vbmeta.img" "!IMG_DIR!\vbmeta_system.img" "!BOOT_IMG!" "!VBOOT_IMG!" "!DTBO_IMG!" "!IMG_DIR!\super.img") do (
    if not exist "%%~F" (
        echo Stopped before flashing. Missing required image: %%~F
        exit /B 1
    )
    if "%%~zF"=="0" (
        echo Stopped before flashing. Empty required image: %%~F
        exit /B 1
    )
)

:: Keep-data upgrade: verify running Android system and lock onto the exact same USB serial before rebooting to Fastboot.
if "!KEEP_DATA!"=="1" (
    if not exist "!BASE_DIR!check-upgrade.sh" (
        echo Stopped before flashing. Missing check-upgrade.sh in !BASE_DIR!
        exit /B 1
    )
    for %%F in ("!BASE_DIR!check-upgrade.sh") do if %%~zF EQU 0 (
        echo Stopped before flashing. Empty check-upgrade.sh.
        exit /B 1
    )
    where adb.exe >nul 2>&1
    if errorlevel 1 (
        echo Stopped before flashing. adb.exe not found in PATH or script directory.
        echo Install Android SDK Platform-Tools and add it to PATH.
        exit /B 1
    )
    adb start-server >nul 2>&1
    set "SERIAL="
    for /f "tokens=1" %%S in ('adb !FB_ARGS! get-serialno 2^>nul') do if not defined SERIAL set "SERIAL=%%S"
    if not defined SERIAL (
        echo Stopped before flashing. No single authorized ADB device found.
        echo Boot into Android, unlock it, enable USB debugging, authorize this PC, and pass -s SERIAL if multiple devices are connected.
        exit /B 1
    )
    if /I "!SERIAL!"=="unknown" (
        echo Stopped before flashing. ADB returned unknown serial. Check USB debugging authorization.
        exit /B 1
    )
    if "!SERIAL:~0,1!"=="-" (
        echo Stopped before flashing. Invalid ADB serial: !SERIAL!
        exit /B 1
    )
    for /f "eol=- delims=0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_-" %%C in ("!SERIAL!") do (
        if not "%%C"=="" (
            echo Stopped before flashing. Non-USB or invalid ADB serial: !SERIAL!
            exit /B 1
        )
    )
    if defined REQUESTED if /I not "!SERIAL!"=="!REQUESTED!" (
        echo Stopped before flashing. Connected device !SERIAL! does not match -s !REQUESTED!.
        exit /B 1
    )
    set "FB_ARGS=-s !SERIAL!"

    set "CHECK_OUT=!TEMP!\elish_check_!RANDOM!_!RANDOM!.txt"
    adb !FB_ARGS! shell -T sh < "!BASE_DIR!check-upgrade.sh" > "!CHECK_OUT!"
    set "ADB_RC=!ERRORLEVEL!"
    set "CHECK_LAST="
    if exist "!CHECK_OUT!" (
        type "!CHECK_OUT!"
        for /f "usebackq delims=" %%L in ("!CHECK_OUT!") do set "CHECK_LAST=%%L"
        del /f /q "!CHECK_OUT!" >nul 2>&1
    )
    if not "!ADB_RC!"=="0" (
        echo Upgrade pre-check failed ^(exit !ADB_RC!^). Not rebooting or flashing.
        exit /B 1
    )
    if not "!CHECK_LAST!"=="ELISH_KEEP_DATA_CHECK_OK" (
        echo Incomplete upgrade check ^(last line: !CHECK_LAST!^). Not rebooting or flashing.
        exit /B 1
    )

    adb !FB_ARGS! reboot bootloader
    if errorlevel 1 (
        echo Failed to reboot device into bootloader. Nothing flashed.
        exit /B 1
    )
    echo Waiting for Fastboot device !SERIAL!...
    for /L %%N in (1,1,60) do (
        for /f "tokens=1,2" %%D in ('fastboot devices 2^>nul') do (
            if /I "%%D:%%E"=="!SERIAL!:fastboot" goto device_ready
        )
        timeout /t 1 /nobreak >nul 2>&1 || ping -n 2 127.0.0.1 >nul
    )
    echo Fastboot device !SERIAL! not found within 60s. Nothing flashed.
    echo Check Windows Fastboot USB driver and cable, then hold Power to return to Android.
    exit /B 1
)

:device_ready
set "FB_PRODUCT="
for /f "tokens=1,2 delims=: " %%A in ('fastboot !FB_ARGS! getvar product 2^>^&1') do (
    if /I "%%A"=="product" set "FB_PRODUCT=%%B"
)
if /I not "!FB_PRODUCT!"=="elish" (
    echo Mismatching image and device ^(expected product: elish, got: !FB_PRODUCT!^). Stopped before flashing.
    exit /B 1
)

set "FB_UNLOCKED="
for /f "tokens=1,2 delims=: " %%A in ('fastboot !FB_ARGS! getvar unlocked 2^>^&1') do (
    if /I "%%A"=="unlocked" set "FB_UNLOCKED=%%B"
)
if /I not "!FB_UNLOCKED!"=="yes" (
    echo Cannot confirm unlocked bootloader ^(got: !FB_UNLOCKED!^). Stopped before flashing.
    exit /B 1
)

if "!KEEP_DATA!"=="1" (
    set "FB_SLOT="
    for /f "tokens=1,2 delims=: " %%A in ('fastboot !FB_ARGS! getvar current-slot 2^>^&1') do (
        if /I "%%A"=="current-slot" set "FB_SLOT=%%B"
    )
    if /I not "!FB_SLOT!"=="a" (
        echo Cannot confirm current slot A ^(got: !FB_SLOT!^). Do not switch slots manually. Stopped before flashing.
        exit /B 1
    )
)

echo ==^> Target verified: elish ^| Linux 6.18.32 ^(!BOOT_IMG!^)

:: Flash vbmeta_a/b and vbmeta_system_a/b (flags=0x00000003)
fastboot !FB_ARGS! flash vbmeta_a "!IMG_DIR!\vbmeta.img" || (echo Flash vbmeta_a error & exit /B 1)
fastboot !FB_ARGS! flash vbmeta_b "!IMG_DIR!\vbmeta.img" || (echo Flash vbmeta_b error & exit /B 1)
fastboot !FB_ARGS! flash vbmeta_system_a "!IMG_DIR!\vbmeta_system.img" || (echo Flash vbmeta_system_a error & exit /B 1)
fastboot !FB_ARGS! flash vbmeta_system_b "!IMG_DIR!\vbmeta_system.img" || (echo Flash vbmeta_system_b error & exit /B 1)

:: Flash Linux 6.18.32 kernel chain to slot A
fastboot !FB_ARGS! flash dtbo_a "!DTBO_IMG!" || (echo Flash dtbo_a error & exit /B 1)
fastboot !FB_ARGS! flash vendor_boot_a "!VBOOT_IMG!" || (echo Flash vendor_boot_a error & exit /B 1)
fastboot !FB_ARGS! flash boot_a "!BOOT_IMG!" || (echo Flash boot_a error & exit /B 1)

:: Flash super dynamic partitions
fastboot !FB_ARGS! flash super "!IMG_DIR!\super.img" || (echo Flash super error & exit /B 1)

:: Activate slot A and reboot
fastboot !FB_ARGS! set_active a || fastboot !FB_ARGS! --set-active=a || (echo Set active slot a error & exit /B 1)
if "!CLEAN!"=="0" (
    fastboot !FB_ARGS! continue || fastboot !FB_ARGS! reboot || (echo Reboot error & exit /B 1)
)
exit /B 0

:pause_if_explorer
set LAUNCH_CMD=!CMDCMDLINE:"=#!
if not "!LAUNCH_CMD!"=="!LAUNCH_CMD:/c ##=!" pause
exit /B 0
