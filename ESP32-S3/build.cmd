@echo off
rem ============================================================
rem  YiHezai one-command build script (ESP32-S3, ESP-IDF 6.0.2)
rem
rem  Usage (cmd.exe):
rem    build.cmd              build yihezai firmware (incremental)
rem    build.cmd clean        remove build dir and rebuild from scratch
rem    build.cmd flash        build + flash to serial port (default COM3)
rem    build.cmd flash COM16  build + flash to the given port
rem    build.cmd monitor      open idf.py monitor on the serial port
rem    build.cmd fc           build + flash + monitor (debug loop)
rem
rem  Usage (PowerShell - does not run commands from the current dir):
rem    .\build.cmd [clean^|flash^|monitor^|fc] [COMx]
rem
rem  Environment overrides (the COMx argument, when given, wins):
rem    YIHEZAI_IDF_PATH   directory of ESP-IDF v6.0.2 (contains export.bat)
rem    IDF_TOOLS_PATH     Espressif tools root (auto-detected by default)
rem    COM                serial port for flash/monitor (default COM3)
rem
rem  Keep this file ASCII-only: cmd.exe parses batch files in the
rem  ANSI codepage.
rem ============================================================
setlocal enabledelayedexpansion
rem ---- serial port: 2nd argument wins over the COM variable, default COM3 ----
if not "%~2"=="" set "COM=%~2"
if "%COM%"=="" set "COM=COM3"
set "COM=%COM:com=COM%"

set "CMD=%~1"
if "%CMD%"=="" set "CMD=build"
if /i "%CMD%"=="fc" set "CMD=flashmonitor"

rem ---- locate ESP-IDF v6.0.2 ----
set "IDF_BAT="
if not "%YIHEZAI_IDF_PATH%"=="" (
    if exist "%YIHEZAI_IDF_PATH%\export.bat" (
        set "IDF_BAT=%YIHEZAI_IDF_PATH%\export.bat"
    ) else (
        echo [ERROR] YIHEZAI_IDF_PATH=%YIHEZAI_IDF_PATH% has no export.bat
        echo         Fix the variable or unset it to use auto-detection.
        exit /b 1
    )
)
if "!IDF_BAT!"=="" if exist "D:\Espressif\frameworks\esp-idf-v6.0.2\export.bat" set "IDF_BAT=D:\Espressif\frameworks\esp-idf-v6.0.2\export.bat"
if "!IDF_BAT!"=="" if exist "C:\Espressif\frameworks\esp-idf-v6.0.2\export.bat" set "IDF_BAT=C:\Espressif\frameworks\esp-idf-v6.0.2\export.bat"
if "!IDF_BAT!"=="" if exist "%USERPROFILE%\.espressif\frameworks\esp-idf-v6.0.2\export.bat" set "IDF_BAT=%USERPROFILE%\.espressif\frameworks\esp-idf-v6.0.2\export.bat"
if "!IDF_BAT!"=="" if exist "%USERPROFILE%\esp\esp-idf\v6.0.2\export.bat" set "IDF_BAT=%USERPROFILE%\esp\esp-idf\v6.0.2\export.bat"
if "!IDF_BAT!"=="" (
    echo [ERROR] ESP-IDF v6.0.2 not found.
    echo         Set YIHEZAI_IDF_PATH to the ESP-IDF directory, e.g.:
    echo         set YIHEZAI_IDF_PATH=D:\Espressif\frameworks\esp-idf-v6.0.2
    exit /b 1
)
echo [INFO] ESP-IDF: !IDF_BAT!

rem ---- tools root (Espressif installer layout aware) ----
if "%IDF_TOOLS_PATH%"=="" (
    if exist "D:\Espressif\tools" set "IDF_TOOLS_PATH=D:\Espressif"
)
if "%IDF_TOOLS_PATH%"=="" set "IDF_TOOLS_PATH=%USERPROFILE%\.espressif"
set "MSYSTEM="
set "PYTHONUTF8=1"

call "!IDF_BAT!"
if errorlevel 1 (
    echo [ERROR] Failed to activate ESP-IDF environment.
    exit /b 1
)

rem ---- cmake pin: prefer 3.30.x when available (4.0.3 fastfail-crashes
rem ---- inside the IDF 6.x configure chain on some machines) ----
set "CMAKE3="
for /d %%D in ("%IDF_TOOLS_PATH%\tools\cmake\3.30.*") do set "CMAKE3=%%D"
if defined CMAKE3 set "PATH=!CMAKE3!\bin;%PATH%"

cd /d "%~dp0"

if /i "%CMD%"=="monitor" (
    python "%IDF_PATH%\tools\idf.py" -p %COM% monitor
    exit /b %errorlevel%
)

if /i "%CMD%"=="clean" (
    echo [INFO] Removing build directory ...
    if exist build rmdir /s /q build
)

echo [INFO] Building yihezai firmware (variant: qlb/yihezai) ...
python scripts\build.py qlb/yihezai --name yihezai
if errorlevel 1 (
    echo [ERROR] Build failed.
    exit /b 1
)

if /i "%CMD%"=="flash" goto :doflash
if /i "%CMD%"=="flashmonitor" goto :doflash
exit /b 0

:doflash
echo [INFO] Flashing to %COM% ...
python "%IDF_PATH%\tools\idf.py" -p %COM% flash
if errorlevel 1 (
    echo [ERROR] Flash failed. Close any program using %COM%, e.g. the VSCode IDF monitor.
    exit /b 1
)
if /i "%CMD%"=="flashmonitor" (
    python "%IDF_PATH%\tools\idf.py" -p %COM% monitor
)
exit /b 0
