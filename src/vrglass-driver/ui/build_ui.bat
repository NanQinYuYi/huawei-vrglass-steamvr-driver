@echo off
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul
cd /d "%~dp0"
cl /nologo /utf-8 /O2 /MT /EHsc /DUNICODE /D_UNICODE vrglass_ui.cpp /Fe:vrglass-ui.exe /link /SUBSYSTEM:WINDOWS
