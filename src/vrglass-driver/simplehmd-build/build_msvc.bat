@echo off
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if errorlevel 1 exit /b 1
cd /d "E:\project\hwvrglass\src\vrglass-driver\simplehmd-build"
cl /nologo /O2 /MT /EHsc /LD /D_CRT_SECURE_NO_WARNINGS /I .. /I . /Fe:bin\win64\driver_simplehmd.dll driverlog.cpp device_provider.cpp hmd_device_driver.cpp hmd_driver_factory.cpp user32.lib
exit /b %errorlevel%