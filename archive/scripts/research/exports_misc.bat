@echo off
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul
dumpbin /exports "E:\project\hwvrglass\.research\HwPCVRAssistant_extracted\app\steamVRDriver\huaweiVR\bin\win64\ControllerStatus.dll" > "E:\project\hwvrglass\.research\exports_ControllerStatus.txt"
dumpbin /exports "E:\project\hwvrglass\.research\HwPCVRAssistant_extracted\app\steamVRDriver\huaweiVR\bin\win64\HiORBLib.dll" > "E:\project\hwvrglass\.research\exports_HiORBLib.txt"
dumpbin /exports "E:\project\hwvrglass\.research\HwPCVRAssistant_extracted\app\steamVRDriver\huaweiVR\bin\win64\HandlerDLL.dll" > "E:\project\hwvrglass\.research\exports_HandlerDLL.txt"
dumpbin /exports "E:\project\hwvrglass\.research\HwPCVRAssistant_extracted\app\steamVRDriver\huaweiVR\bin\win64\arvr_slam.dll" > "E:\project\hwvrglass\.research\exports_arvr_slam.txt"
echo done