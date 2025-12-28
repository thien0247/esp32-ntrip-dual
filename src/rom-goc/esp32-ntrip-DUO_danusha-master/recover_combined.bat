@echo off
REM Quick recovery using combined binary (if available)
REM This is faster than flashing individual partitions
REM
REM Usage: recover_combined.bat [COM_PORT] [BAUD_RATE]
REM Example: recover_combined.bat COM3 115200

setlocal enabledelayedexpansion

REM Default values
set PORT=%1
if "%PORT%"=="" set PORT=COM3
set BAUD=%2
if "%BAUD%"=="" set BAUD=115200
set CHIP=esp32

echo ========================================
echo ESP32 Quick Recovery (Combined Binary)
echo ========================================
echo.
echo WARNING: This will ERASE ALL DATA on the device!
echo Port: %PORT%
echo Baud: %BAUD%
echo.
echo Press Ctrl+C to cancel, or
pause

REM Check if combined binary exists
set COMBINED_BIN=combined_ESP32_4MB.bin
if not exist "%COMBINED_BIN%" (
    echo Error: %COMBINED_BIN% not found!
    echo.
    echo Please run merge_bin_ota_esp32.bat first to create the combined binary.
    echo Or use recover_flash.bat to flash individual partitions.
    exit /b 1
)

REM Step 1: Erase flash
echo.
echo Erasing flash...
python -m esptool --chip %CHIP% --port %PORT% --baud %BAUD% erase_flash

if errorlevel 1 (
    echo.
    echo Error: Failed to erase flash!
    echo Please check:
    echo   1. Device is connected to %PORT%
    echo   2. Device is in download mode (hold BOOT button while pressing RESET)
    echo   3. Try a slower baud rate: recover_combined.bat %PORT% 115200
    exit /b 1
)

echo Flash erased successfully!
echo.

REM Step 2: Flash combined binary
echo Flashing combined binary...
python -m esptool --chip %CHIP% --port %PORT% --baud %BAUD% ^
    --before default_reset --after hard_reset ^
    write_flash ^
    --flash_mode dio ^
    --flash_freq 40m ^
    --flash_size 4MB ^
    0x0 %COMBINED_BIN%

if errorlevel 1 (
    echo.
    echo Error: Failed to flash combined binary!
    echo Try:
    echo   1. Use a slower baud rate: recover_combined.bat %PORT% 115200
    echo   2. Use recover_flash.bat to flash individual partitions
    exit /b 1
)

echo.
echo ========================================
echo Recovery completed successfully!
echo ========================================
echo.
echo The device should now boot normally.
echo.

