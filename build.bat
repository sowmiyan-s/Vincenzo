@echo off
REM Unified Vincenzo build & packaging script.
REM Usage:
REM   build.bat                  Build all binaries (MSVC x64)
REM   build.bat panel            Build only portable\Vincenzo.exe (MSVC or LLVM-MinGW)
REM   build.bat wrapper          Rebuild thirdparty\libcef_dll_wrapper.lib (CMake + Ninja)
REM   build.bat zip              Package portable\ into vincenzo-portable.zip
REM   build.bat installer [ver]  Package portable\ into Vincenzo-Setup.exe (Inno Setup 6)
REM   build.bat all [ver]        Build all + package ZIP and Installer
REM Add --skip-build to zip/installer/all to skip compiling binaries first.
setlocal EnableDelayedExpansion
cd /d "%~dp0"

set "CMD=build"
set "APP_VER=2.0.0"
set "SKIP_BUILD=0"

for %%A in (%*) do (
    if /I "%%~A"=="--skip-build" (
        set "SKIP_BUILD=1"
    ) else if /I "%%~A"=="panel" (
        set "CMD=panel"
    ) else if /I "%%~A"=="wrapper" (
        set "CMD=wrapper"
    ) else if /I "%%~A"=="zip" (
        set "CMD=zip"
    ) else if /I "%%~A"=="installer" (
        set "CMD=installer"
    ) else if /I "%%~A"=="all" (
        set "CMD=all"
    ) else (
        set "APP_VER=%%~A"
    )
)

if /I "%CMD%"=="panel" goto :build_panel
if /I "%CMD%"=="wrapper" goto :build_wrapper
if /I "%CMD%"=="zip" goto :do_zip
if /I "%CMD%"=="installer" goto :do_installer
if /I "%CMD%"=="all" goto :do_all

:build_all
call :setup_msvc >nul 2>nul
if errorlevel 1 (
    if exist "portable\quicksearch.exe" (
        echo [WARN] MSVC not found - rebuilding Control Panel with LLVM-MinGW and reusing existing quicksearch.exe.
        call :build_panel_only || exit /b 1
        if /I "%CMD%"=="build" exit /b 0
        goto :eof
    )
    echo [ERROR] MSVC vcvars64.bat not found and portable\quicksearch.exe does not exist.
    exit /b 1
)
set "CEF=sdk\cef"
set "WRAPPER=thirdparty\libcef_dll_wrapper.lib"
if not exist "%WRAPPER%" (
    echo [ERROR] %WRAPPER% missing. Run: build.bat wrapper
    exit /b 1
)
if not exist portable mkdir portable
if not exist portable\obj mkdir portable\obj
taskkill /f /im Vincenzo.exe /im quicksearch.exe /im qshelper.exe >nul 2>nul

set "CFLAGS=/nologo /utf-8 /std:c++20 /O2 /MT /DNDEBUG /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN /DNOMINMAX /GR- /D_HAS_EXCEPTIONS=0 /wd4244 /wd4267 /wd4838 /I %CEF%"
set "LIBS=%WRAPPER% %CEF%\Release\libcef.lib gdiplus.lib shlwapi.lib psapi.lib user32.lib gdi32.lib shell32.lib ole32.lib comctl32.lib ws2_32.lib rpcrt4.lib crypt32.lib wintrust.lib winhttp.lib bcrypt.lib delayimp.lib"

cl %CFLAGS% src\subproc.cpp /Fe:portable\qshelper.exe /Fo:portable\obj\ /link %LIBS% /DELAYLOAD:libcef.dll /SUBSYSTEM:WINDOWS /PDBALTPATH:quicksearch.pdb || exit /b 1
cl %CFLAGS% src\main.cpp /Fe:portable\quicksearch.exe /Fo:portable\obj\ /link %LIBS% /DELAYLOAD:libcef.dll /SUBSYSTEM:WINDOWS /STACK:0x800000 /PDBALTPATH:quicksearch.pdb || exit /b 1
cl /nologo /O2 /MT /DNDEBUG /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN /DNOMINMAX /EHsc /LD src\affhook.cpp /Fe:portable\AffHook.dll /Fo:portable\obj\affhook.obj /link user32.lib kernel32.lib ole32.lib /PDBALTPATH:quicksearch.pdb || exit /b 1
where csc >nul 2>nul && csc /nologo /target:library /optimize /out:portable\AffManaged.dll src\affmanaged.cs

copy /y %CEF%\Release\libcef.dll portable\ >nul
copy /y %CEF%\Release\chrome_elf.dll portable\ >nul
copy /y %CEF%\Release\v8_context_snapshot.bin portable\ >nul
copy /y %CEF%\Resources\icudtl.dat portable\ >nul
copy /y %CEF%\Resources\chrome_100_percent.pak portable\ >nul
copy /y %CEF%\Resources\chrome_200_percent.pak portable\ >nul
copy /y %CEF%\Resources\resources.pak portable\ >nul
xcopy /y /s /i %CEF%\Resources\locales portable\locales >nul

call :build_panel_msvc || exit /b 1
echo Built all binaries in portable\
if /I "%CMD%"=="build" exit /b 0
goto :eof

:build_panel
call :build_panel_only || exit /b 1
exit /b 0

:build_panel_only
if not exist portable mkdir portable
if not exist portable\obj mkdir portable\obj
taskkill /f /im Vincenzo.exe >nul 2>nul
call :setup_msvc >nul 2>nul
if not errorlevel 1 (
    call :build_panel_msvc || exit /b 1
    echo Built with MSVC: portable\Vincenzo.exe
    goto :eof
)
set "MINGW_BIN="
where x86_64-w64-mingw32-clang++ >nul 2>nul && for /f "delims=" %%I in ('where x86_64-w64-mingw32-clang++') do set "MINGW_BIN=%%~dpI"
if "%MINGW_BIN%"=="" (
    for /d %%D in ("%LOCALAPPDATA%\Microsoft\WinGet\Packages\MartinStorsjo.LLVM-MinGW.UCRT*") do (
        for /d %%S in ("%%D\llvm-mingw-*") do if exist "%%S\bin\x86_64-w64-mingw32-clang++.exe" set "MINGW_BIN=%%S\bin\"
    )
)
if "%MINGW_BIN%"=="" (
    echo [ERROR] Neither MSVC nor LLVM-MinGW found.
    exit /b 1
)
"%MINGW_BIN%x86_64-w64-mingw32-windres.exe" src\control_panel.rc -O coff -o portable\obj\control_panel.res || exit /b 1
"%MINGW_BIN%x86_64-w64-mingw32-clang++.exe" -std=c++20 -O2 -DUNICODE -D_UNICODE -DWIN32_LEAN_AND_MEAN -DNOMINMAX -municode -mwindows -static src\control_panel.cpp portable\obj\control_panel.res -o portable\Vincenzo.exe -luser32 -lgdi32 -lgdiplus -lole32 -lcomctl32 -lshlwapi -ladvapi32 -lshell32 || exit /b 1
echo Built with LLVM-MinGW: portable\Vincenzo.exe
goto :eof

:build_panel_msvc
rc /nologo /fo portable\obj\control_panel.res src\control_panel.rc || exit /b 1
cl /nologo /utf-8 /std:c++20 /O2 /MT /DNDEBUG /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN /DNOMINMAX /EHsc src\control_panel.cpp portable\obj\control_panel.res /Fe:portable\Vincenzo.exe /Fo:portable\obj\ /link user32.lib gdi32.lib gdiplus.lib ole32.lib comctl32.lib shlwapi.lib advapi32.lib shell32.lib /SUBSYSTEM:WINDOWS /PDBALTPATH:quicksearch.pdb || exit /b 1
goto :eof

:build_wrapper
call :setup_msvc || exit /b 1
if not exist thirdparty mkdir thirdparty
cmake -S sdk\cef -B sdk\cef\build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCEF_RUNTIME_LIBRARY_FLAG=/MT -DUSE_SANDBOX=OFF || exit /b 1
cmake --build sdk\cef\build --target libcef_dll_wrapper || exit /b 1
copy /y sdk\cef\build\libcef_dll_wrapper\libcef_dll_wrapper.lib thirdparty\ >nul
echo Built: thirdparty\libcef_dll_wrapper.lib
exit /b 0

:do_zip
if "%SKIP_BUILD%"=="0" (call :build_all || exit /b 1)
call :package_zip || exit /b 1
exit /b 0

:do_installer
if "%SKIP_BUILD%"=="0" (call :build_all || exit /b 1)
call :package_installer || exit /b 1
exit /b 0

:do_all
if "%SKIP_BUILD%"=="0" (call :build_all || exit /b 1)
call :package_zip || exit /b 1
call :package_installer || exit /b 1
exit /b 0

:package_zip
if exist portable_dist rmdir /s /q portable_dist
mkdir portable_dist
for %%F in (Vincenzo.exe quicksearch.exe qshelper.exe AffHook.dll libcef.dll chrome_elf.dll v8_context_snapshot.bin icudtl.dat chrome_100_percent.pak chrome_200_percent.pak resources.pak) do (
    copy /y portable\%%F portable_dist\ >nul || exit /b 1
)
if exist portable\AffManaged.dll copy /y portable\AffManaged.dll portable_dist\ >nul
if exist portable\supabase_config.json copy /y portable\supabase_config.json portable_dist\ >nul
xcopy /y /s /i /q portable\locales portable_dist\locales >nul
if exist vincenzo-portable.zip del /f /q vincenzo-portable.zip
powershell -NoProfile -Command "$ProgressPreference='SilentlyContinue'; Compress-Archive -Path 'portable_dist\*' -DestinationPath 'vincenzo-portable.zip' -Force" || (rmdir /s /q portable_dist & exit /b 1)
rmdir /s /q portable_dist
echo Created: %cd%\vincenzo-portable.zip
goto :eof

:package_installer
set "ISCC="
where iscc >nul 2>nul && set "ISCC=iscc"
if "%ISCC%"=="" if exist "C:\Program Files (x86)\Inno Setup 6\ISCC.exe" set "ISCC=C:\Program Files (x86)\Inno Setup 6\ISCC.exe"
if "%ISCC%"=="" if exist "C:\Program Files\Inno Setup 6\ISCC.exe" set "ISCC=C:\Program Files\Inno Setup 6\ISCC.exe"
if "%ISCC%"=="" (
    echo [ERROR] Inno Setup 6 ^(ISCC.exe^) not found. Install with: winget install JRSoftware.InnoSetup
    exit /b 1
)
"%ISCC%" /DMyAppVersion="%APP_VER%" installer.iss || exit /b 1
echo Created: %cd%\Vincenzo-Setup.exe ^(v%APP_VER%^)
goto :eof

:setup_msvc
set "VCVARS="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" (
    for /f "usebackq delims=" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
        if exist "%%I\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%%I\VC\Auxiliary\Build\vcvars64.bat"
    )
)
if "%VCVARS%"=="" set "VCVARS=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" (
    echo [ERROR] MSVC vcvars64.bat not found. Use "build.bat panel" for Control Panel only, or "--skip-build" for packaging.
    exit /b 1
)
call "%VCVARS%" >nul
goto :eof
