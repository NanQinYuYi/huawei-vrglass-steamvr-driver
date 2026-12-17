import re
files = ["VR6DOF.dll","arvr_slam.dll","HandlerDLL.dll","ControllerStatus.dll","Hmd.dll","driver_huaweiVR_real.dll"]
base = r"C:\Program Files\HwVRGlassLite\steamVRDriver\huaweiVR\bin\win64"
for fn in files:
    try: data = open(base+"\\"+fn,'rb').read()
    except: continue
    ss = re.findall(rb'[ -~]{4,}', data)
    hits = []
    for s in ss:
        t = s.decode('ascii','ignore')
        if re.search(r'Global\\|Local\\|\\\\\.\\pipe|SharedMemory|ShareMemory|SlamMap|AVVr|AVEx|mmap|CreateFileMapping|MapViewOfFile|OpenFileMapping|Mutex|Semaphore', t) and t not in hits:
            hits.append(t)
    print("=== "+fn+": "+str(len(hits)))
    for h in hits[:18]:
        print("   "+h[:150])