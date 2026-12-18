@echo off
setlocal EnableExtensions
REM Bevel OS - prepare videos: drop a video file, a folder or a USB drive on this file.
if "%~1"=="" (
    echo Drop a video file, a folder or a USB drive on this file, or run:  prepare_videos.bat E:\
    echo Each MP4 gets a NAME.bvv beside it, which Bevel OS can play.
    pause
    exit /b 1
)
where python >nul 2>nul
if errorlevel 1 (
    echo Python 3 was not found. Install it from python.org and tick "Add to PATH".
    pause
    exit /b 1
)
python -c "import numpy" >nul 2>nul
if errorlevel 1 (
    echo Installing numpy...
    python -m pip install numpy
)
python "%~dp0bvv_convert.py" %*
echo.
pause
