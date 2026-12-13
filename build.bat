@echo off
rem Build with MSVC: run from "x64 Native Tools Command Prompt for VS"
cd /d "%~dp0src"
rc /nologo clipper.rc
cl /nologo /std:c++17 /O2 /EHsc /MT /DUNICODE /D_UNICODE main.cpp clipper.res /Fe:..\ClipperEngine.exe /link /SUBSYSTEM:WINDOWS d3d11.lib dxgi.lib ole32.lib uuid.lib comctl32.lib shell32.lib user32.lib gdi32.lib avrt.lib winmm.lib comdlg32.lib advapi32.lib mfuuid.lib wmcodecdspuuid.lib runtimeobject.lib
if errorlevel 1 exit /b 1
del /q *.obj 2>nul
rem The app (needs Go 1.24+): the engine goes inside it
if not exist ..\app\engine mkdir ..\app\engine
copy /y ..\ClipperEngine.exe ..\app\engine\ClipperEngine.exe >nul || exit /b 1
cd /d "%~dp0app"
go run ./cmd/pack || exit /b 1
go build -trimpath -ldflags "-s -w -H windowsgui" -o ..\Clipper.exe .
