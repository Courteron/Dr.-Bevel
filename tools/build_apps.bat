
@echo off
setlocal EnableExtensions

REM ==========================================
REM Bevel OS - Build all applications
REM Windows native build script
REM ==========================================

REM Go to project root
cd /d "%~dp0.."
set "PROJECT_DIR=%CD%"

echo.
echo ==========================================
echo       BEVEL OS - APPLICATION BUILDER
echo ==========================================
echo.

REM ------------------------------------------
REM Locate ESP-IDF
REM ------------------------------------------

if defined IDF_PATH (
    if exist "%IDF_PATH%\export.bat" goto IDF_FOUND
)

set "IDF_DIR="

REM Direct installation candidates
for %%D in (
    "E:\StockageLogiciel\ESP-IDF"
    "E:\StockageLogiciel\Espressif"
    "E:\StockageLogiciel\Espressif\frameworks\esp-idf"
) do (
    if exist "%%~D\export.bat" (
        set "IDF_DIR=%%~D"
        goto IDF_SELECTED
    )
)

REM Search versioned ESP-IDF installations
for /d %%D in ("E:\StockageLogiciel\Espressif\frameworks\esp-idf*") do (
    if exist "%%~D\export.bat" (
        set "IDF_DIR=%%~D"
        goto IDF_SELECTED
    )
)

:IDF_SELECTED
if not defined IDF_DIR (
    echo ERROR: ESP-IDF installation not found.
    echo.
    echo Edit IDF_DIR in this script to specify your ESP-IDF folder.
    pause
    exit /b 1
)

set "IDF_PATH=%IDF_DIR%"

:IDF_FOUND
echo ESP-IDF: %IDF_PATH%
echo.

REM ------------------------------------------
REM Load ESP-IDF environment
REM ------------------------------------------

echo Loading ESP-IDF environment...

call "%IDF_PATH%\export.bat"

if errorlevel 1 (
    echo ERROR: Failed to load ESP-IDF.
    pause
    exit /b 1
)

REM ------------------------------------------
REM Check compiler
REM ------------------------------------------

set "CC=xtensa-esp32s3-elf-gcc"
set "STRIP=xtensa-esp32s3-elf-strip"

where %CC% >nul 2>&1
if errorlevel 1 (
    echo ERROR: ESP32-S3 compiler not found.
    pause
    exit /b 1
)

echo Compiler found.
echo.

REM ------------------------------------------
REM Create output directory
REM ------------------------------------------

if not exist "disk\Apps" mkdir "disk\Apps"

REM ------------------------------------------
REM Compile all applications
REM ------------------------------------------

set "COUNT=0"

for %%F in ("apps\*.c") do (
    if exist "%%~fF" (
        if /i not "%%~nF"=="crt" (
            call :BUILD_APP "%%~fF"
            if errorlevel 1 (
                echo.
                echo BUILD FAILED.
                pause
                exit /b 1
            )
            set /a COUNT+=1
        )
    )
)

echo.
echo ==========================================
echo BUILD SUCCESSFUL
echo Applications compiled: %COUNT%
echo Output: disk\Apps\
echo ==========================================
echo.

pause
exit /b 0

REM ==========================================
REM Build one application
REM ==========================================

:BUILD_APP

set "SRC=%~1"
set "NAME=%~n1"
set "OUT=disk\Apps\%~n1.elf"

echo.
echo Building %NAME%.elf ...

%CC% -Os -Wall -mlongcalls -fPIC -shared -nostartfiles -nostdlib -e bevel_entry ^
    -fdata-sections -ffunction-sections -Wl,--gc-sections -fvisibility=hidden ^
    -Wl,--strip-all -Wl,--strip-debug -Iapps apps\crt.c "%SRC%" -lgcc -o "%OUT%"

if errorlevel 1 exit /b 1

%STRIP% --strip-unneeded --remove-section=.comment --remove-section=.dynamic ^
    --remove-section=.xt.lit --remove-section=.xt.prop ^
    --remove-section=.xtensa.info "%OUT%"

if errorlevel 1 exit /b 1

for %%A in ("%OUT%") do echo   %NAME%.elf     %%~zA bytes

exit /b 0
