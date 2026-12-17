@echo off
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul
dumpbin /disasm "E:\project\hwvrglass\src\vrglass-driver\driver\bin\win64\VR6DOF.dll" > "E:\project\hwvrglass\.research\vr6dof_disasm.txt"
echo done
