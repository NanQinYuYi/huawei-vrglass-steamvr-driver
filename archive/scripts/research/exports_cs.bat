@echo off
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul
dumpbin /exports "E:\project\hwvrglass\.research\HwPCVRAssistant_extracted\app\steamVRDriver\huaweiVR\bin\win64\ControllerStatus.dll" > "E:\project\hwvrglass\.research\exports_cs.txt"
echo done
