@echo off
REM Builds Vincenzo and packages it into Vincenzo-Setup.exe using Inno Setup 6.
setlocal
cd /d "%~dp0"

call build.bat
if errorlevel 1 (
    echo [ERROR] Build failed, aborting installer creation.
    exit /b 1
)

set "ISCC="
where iscc >nul 2>nul
if not errorlevel 1 set "ISCC=iscc"
if "%ISCC%"=="" if exist "C:\Program Files (x86)\Inno Setup 6\ISCC.exe" set "ISCC=C:\Program Files (x86)\Inno Setup 6\ISCC.exe"
if "%ISCC%"=="" if exist "C:\Program Files\Inno Setup 6\ISCC.exe" set "ISCC=C:\Program Files\Inno Setup 6\ISCC.exe"

if "%ISCC%"=="" (
    echo [ERROR] Inno Setup 6 ^(ISCC.exe^) not found.
    echo Install it with: winget install JRSoftware.InnoSetup
    exit /b 1
)

"%ISCC%" installer.iss
if errorlevel 1 (
    echo [ERROR] Installer compilation failed.
    exit /b 1
)

echo.
echo Created: %cd%\Vincenzo-Setup.exe
endlocal
