@echo off
REM Packages portable\ runtime binaries into vincenzo-portable.zip
REM Excludes build intermediates (obj\, *.pdb) and dev config (supabase_config.json).
setlocal
cd /d "%~dp0"

call build.bat
if errorlevel 1 (
    echo [ERROR] Build failed, aborting packaging.
    exit /b 1
)

if exist portable_dist rmdir /s /q portable_dist
mkdir portable_dist

copy /y portable\Vincenzo.exe portable_dist\ >nul
copy /y portable\quicksearch.exe portable_dist\ >nul
copy /y portable\qshelper.exe portable_dist\ >nul
copy /y portable\AffHook.dll portable_dist\ >nul
if exist portable\AffManaged.dll copy /y portable\AffManaged.dll portable_dist\ >nul
copy /y portable\libcef.dll portable_dist\ >nul
copy /y portable\chrome_elf.dll portable_dist\ >nul
copy /y portable\v8_context_snapshot.bin portable_dist\ >nul
copy /y portable\icudtl.dat portable_dist\ >nul
copy /y portable\chrome_100_percent.pak portable_dist\ >nul
copy /y portable\chrome_200_percent.pak portable_dist\ >nul
copy /y portable\resources.pak portable_dist\ >nul
if exist portable\supabase_config.json copy /y portable\supabase_config.json portable_dist\ >nul
xcopy /y /s /i /q portable\locales portable_dist\locales >nul

if exist vincenzo-portable.zip del /f /q vincenzo-portable.zip
powershell -NoProfile -Command "$ProgressPreference='SilentlyContinue'; Compress-Archive -Path 'portable_dist\*' -DestinationPath 'vincenzo-portable.zip' -Force"
if errorlevel 1 (
    echo [ERROR] Failed to create vincenzo-portable.zip
    rmdir /s /q portable_dist
    exit /b 1
)

rmdir /s /q portable_dist
echo.
echo Created: %cd%\vincenzo-portable.zip
endlocal
