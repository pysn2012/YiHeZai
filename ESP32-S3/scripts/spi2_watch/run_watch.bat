@echo off
rem ============================================================
rem  SPI2 lost-callback test: long-run serial capture launcher
rem
rem  Usage (cmd.exe):
rem    run_watch.bat COM16
rem    run_watch.bat COM16 --hours 96 --out spi2_logs
rem
rem  Restarts spi2_watch.py automatically if it exits abnormally.
rem  The script ends by itself when the planned hours have elapsed,
rem  or when a file named STOP exists in the output directory.
rem  Closing this window also stops the capture.
rem
rem  Keep this file ASCII-only: cmd.exe parses batch files in the
rem  ANSI codepage.
rem ============================================================
if "%~1"=="" (
    echo Usage: run_watch.bat COMx [--hours 96] [--out spi2_logs]
    echo.
    echo Serial ports on this PC:
    python "%~dp0spi2_watch.py" --list
    echo.
    echo Open a command prompt in this folder and run: run_watch.bat COMx
    pause
    goto :eof
)
:again
python "%~dp0spi2_watch.py" %*
if errorlevel 2 goto :eof
if errorlevel 1 (
    echo [run_watch] script exited with code %errorlevel%, restarting in 5 seconds...
    timeout /t 5 /nobreak >nul
    goto again
)
