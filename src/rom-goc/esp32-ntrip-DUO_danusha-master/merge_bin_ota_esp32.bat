@echo off
REM Merge binary script for ESP32 with OTA partition table (4MB flash) - Windows
REM This script merges bootloader, partition table, firmware, and www into a single flashable binary

setlocal enabledelayedexpansion

echo ========================================
echo ESP32 OTA Merge Binary Script (4MB)
echo ========================================
echo.

REM Check if build directory exists
if not exist "build" (
    echo Error: build directory not found. Please build the project first.
    echo Run: idf.py build
    exit /b 1
)

REM Check if esptool is available
python -m esptool --help >nul 2>&1
if errorlevel 1 (
    echo Error: esptool not found. Please install it first.
    echo Run: pip install esptool
    exit /b 1
)

REM Check for required files
set MISSING_FILES=0

if not exist "build\bootloader\bootloader.bin" (
    echo Error: build\bootloader\bootloader.bin not found
    set MISSING_FILES=1
)

if not exist "build\partition_table\partition-table.bin" (
    echo Error: build\partition_table\partition-table.bin not found
    set MISSING_FILES=1
)

REM Find firmware binary
set FIRMWARE_BIN=
if exist "build\esp32-ntrip-duo.bin" (
    set FIRMWARE_BIN=build\esp32-ntrip-duo.bin
) else if exist "build\esp32s3-ntrip-duo.bin" (
    set FIRMWARE_BIN=build\esp32s3-ntrip-duo.bin
    echo Warning: Found ESP32-S3 binary, but this script is for ESP32
) else (
    echo Error: Firmware binary not found
    echo Expected: build\esp32-ntrip-duo.bin
    set MISSING_FILES=1
)

if %MISSING_FILES%==1 (
    echo.
    echo Please build the project first: idf.py build
    exit /b 1
)

echo Found required files:
echo   - Bootloader: build\bootloader\bootloader.bin
echo   - Partition Table: build\partition_table\partition-table.bin
echo   - Firmware: %FIRMWARE_BIN%
set HAS_WWW=0
if exist "build\www.bin" (
    echo   - WWW: build\www.bin
    set HAS_WWW=1
) else (
    echo   - WWW: Not found (optional)
)
echo.

REM Output file name
set OUTPUT_FILE=combined_ESP32_4MB.bin

echo Merging binaries into %OUTPUT_FILE%...
echo.

REM Build merge command
REM Partition offsets for ESP32 4MB:
REM   0x1000  - Bootloader
REM   0x8000  - Partition Table
REM   0x20000 - ota_0 (1536K)
REM   0x320000 - www (768K) - after ota_0 (0x20000) + ota_1 (0x1A0000)
set MERGE_CMD=python -m esptool --chip esp32 merge_bin -o %OUTPUT_FILE% --flash_mode dio --flash_size 4MB 0x1000 build\bootloader\bootloader.bin 0x8000 build\partition_table\partition-table.bin 0x20000 "%FIRMWARE_BIN%"

REM Add www partition if it exists
if exist "build\www.bin" (
    set MERGE_CMD=%MERGE_CMD% 0x320000 build\www.bin
    echo   - WWW partition will be included at offset 0x320000
    echo   - Web interface files are included in the merged binary
) else (
    echo   - WWW partition will NOT be included (www.bin not found)
    echo   - Web interface will not work until www.bin is flashed separately
    echo   - You can flash www.bin later using: esptool.py --chip esp32 --port COM_PORT write_flash 0x320000 build\www.bin
)

REM Execute merge command
echo Executing merge command...
echo Command: %MERGE_CMD%
echo.
%MERGE_CMD%

if errorlevel 1 (
    echo.
    echo Error: Merge failed!
    exit /b 1
)

echo.
echo ========================================
echo Merge completed successfully!
echo ========================================
echo.
echo Output file: %OUTPUT_FILE%
if exist "%OUTPUT_FILE%" (
    for %%A in ("%OUTPUT_FILE%") do (
        set SIZE=%%~zA
        set /a SIZE_MB=!SIZE! / 1048576
        set /a SIZE_KB=!SIZE! / 1024
        echo File size: !SIZE! bytes (!SIZE_KB! KB / !SIZE_MB! MB)
    )
)
echo.
echo You can now flash this file using:
echo   esptool.py --chip esp32 --port COM_PORT --baud 460800 ^
echo       --before default_reset --after hard_reset ^
echo       write_flash 0x0 %OUTPUT_FILE%
echo.
echo Or use the flash_ota.bat script:
echo   flash_ota.bat COM_PORT
echo.

