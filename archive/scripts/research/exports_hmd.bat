@echo off
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul
dumpbin /exports "E:\project\hwvrglass\src\vrglass-driver\driver\bin\win64\Hmd.dll" > "E:\project\hwvrglass\.research\exports_hmd.txt"
echo done
