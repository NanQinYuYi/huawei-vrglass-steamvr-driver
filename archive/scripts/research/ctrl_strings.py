import re
for fn in ("VR6DOF.dll","arvr_slam.dll","driver_huaweiVR_real.dll"):
    p = r"C:\Program Files\HwVRGlassLite\steamVRDriver\huaweiVR\bin\win64" + "\\" + fn
    data = open(p,'rb').read()
    ss = re.findall(rb'[ -~]{5,}', data)
    hits = []
    for s in ss:
        t = s.decode('ascii','ignore')
        if re.search(r'Controller|Handle|Pose|Six|6Dof|Slam', t) and t not in hits:
            hits.append(t)
    print("=== " + fn + " (" + str(len(hits)) + ")")
    for h in hits[:60]:
        print("  " + h[:140])