@echo off
rem Build with MSVC: run from "x64 Native Tools Command Prompt for VS"
cd /d "%~dp0src"
rc /nologo clipper.rc
cl /nologo /std:c++17 /O2 /EHsc /MT /DUNICODE /D_UNICODE main.cpp clipper.res /Fe:..\Clipper.exe /link /SUBSYSTEM:WINDOWS d3d11.lib dxgi.lib ole32.lib uuid.lib comctl32.lib shell32.lib user32.lib gdi32.lib avrt.lib winmm.lib comdlg32.lib advapi32.lib mfuuid.lib wmcodecdspuuid.lib
del /q *.obj 2>nul
