@echo off
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if errorlevel 1 exit /b 1
cd /d "E:\project\hwvrglass\src\vrglass-driver\driver"
cl /nologo /O2 /MT /EHsc /LD /D_CRT_SECURE_NO_WARNINGS /I .. /Fe:bin\win64\driver_vrglass.dll src\vrglass_driver.cpp user32.lib gdi32.lib
exit /b %errorlevel%