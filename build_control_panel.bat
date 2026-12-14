@echo off
REM Builds portable\Vincenzo.exe using MSVC if available, otherwise LLVM-MinGW.
setlocal
cd /d "%~dp0"
if not exist portable mkdir portable
if not exist portable\obj mkdir portable\obj

taskkill /f /im Vincenzo.exe >nul 2>nul

set "VCVARS="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" (
    for /f "usebackq delims=" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
        if exist "%%I\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%%I\VC\Auxiliary\Build\vcvars64.bat"
    )
)
if not "%VCVARS%"=="" (
    call "%VCVARS%" >nul
    rc /nologo /fo portable\obj\control_panel.res src\control_panel.rc || exit /b 1
    cl /nologo /utf-8 /std:c++20 /O2 /MT /DNDEBUG /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN /DNOMINMAX /EHsc src\control_panel.cpp portable\obj\control_panel.res /Fe:portable\Vincenzo.exe /Fo:portable\obj\ /link user32.lib gdi32.lib gdiplus.lib ole32.lib comctl32.lib shlwapi.lib advapi32.lib shell32.lib /SUBSYSTEM:WINDOWS || exit /b 1
    echo Built with MSVC: portable\Vincenzo.exe
    exit /b 0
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
endlocal
