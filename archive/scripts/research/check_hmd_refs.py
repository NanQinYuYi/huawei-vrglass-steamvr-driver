import re
base = r"C:\Program Files\HwVRGlassLite\steamVRDriver\huaweiVR\bin\win64"
for fn in ["driver_huaweiVR_real.dll","HwPCVRAssistant.exe"]:
    p = base + "\\" + fn if fn.endswith('.dll') else r"C:\Users\Administrator\AppData\Local\Programs\Python\Python313\python.exe"
    if fn.endswith('.exe'):
        p = r"E:\project\hwvrglass\.research\HwPCVRAssistant_extracted\app\HwPCVRAssistant.exe"
        data = open(p,'rb').read()
        ss = re.findall(rb'[ -~]{4,}', data)
        hits = [s.decode('ascii','ignore') for s in ss if re.search(rb'Hmd\.dll|Hmd$|getRawPose|getHWVR', s)]
        print("===", fn, hits[:20])
        continue
    data = open(p,'rb').read()
    ss = re.findall(rb'[ -~]{4,}', data)
    hits = [s.decode('ascii','ignore') for s in ss if re.search(rb'Hmd\.dll|Hmd$|getRawPose|getHWVR|HwSlamApi|SlamInit|Hw6Dof', s)]
    print("===", fn, hits[:25])