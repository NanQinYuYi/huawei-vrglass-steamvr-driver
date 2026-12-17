@echo off
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
dumpbin /disasm "E:\project\hwvrglass\.research\HwPCVRAssistant_extracted\app\steamVRDriver\huaweiVR\bin\win64\driver_huaweiVR.dll" > "E:\project\hwvrglass\.research\official_hid_disasm.txt"
echo done %errorlevel%
