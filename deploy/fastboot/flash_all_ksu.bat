@echo off
setlocal
:: Xiaomi Pad 5 Pro (elish) Fastboot Flash Script: Clean All (KernelSU v3.3.2)
set "ELISH_KSU=1"
call "%~dp0flash_all.bat" %*
exit /B %ERRORLEVEL%
