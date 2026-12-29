@echo off
setlocal
cd /d "%~dp0"
set "ROOT=%~1"
if "%ROOT%"=="" (
    set /p "ROOT=Enter your GTA6-Tequila or GTA6-Vodka folder path (e.g. C:\Games\GTA6-Tequila): "
)
if exist ".git" (
    echo Pulling latest updates...
    git pull --ff-only
    if errorlevel 1 (
        echo git pull failed. Fix git state or re-clone, then re-run.
        pause
        exit /b 1
    )
)
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0Install-Or-Update.ps1" -InstallRoot "%ROOT%"
pause
