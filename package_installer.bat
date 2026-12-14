@echo off
REM Builds Vincenzo and packages it into Vincenzo-Setup.exe using Inno Setup 6.
REM Usage: package_installer.bat [version] [--skip-build]
setlocal
cd /d "%~dp0"

set "APP_VER=2.0.0"
set "SKIP_BUILD=0"
if /I "%~1"=="--skip-build" (
    set "SKIP_BUILD=1"
) else if not "%~1"=="" (
    set "APP_VER=%~1"
    if /I "%~2"=="--skip-build" set "SKIP_BUILD=1"
)

if "%SKIP_BUILD%"=="0" (
    call build.bat
    if errorlevel 1 (
        echo [ERROR] Build failed, aborting installer creation.
        exit /b 1
    )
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

"%ISCC%" /DMyAppVersion="%APP_VER%" installer.iss
if errorlevel 1 (
    echo [ERROR] Installer compilation failed.
    exit /b 1
)

echo.
echo Created: %cd%\Vincenzo-Setup.exe ^(v%APP_VER%^)
endlocal
