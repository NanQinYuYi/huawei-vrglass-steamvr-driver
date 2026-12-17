import struct
p = r"C:\Program Files\HwVRGlassLite\steamVRDriver\huaweiVR\bin\win64\driver_huaweiVR_real.dll"
data = open(p,'rb').read()
base = 0x180000000
for name, rva in [("SlamInit",0x72b5b),("Hw6DofPoseUpdate",0x72e2f),("GetHwSlamClientApi",0x72cf7),("VR6DOF.dll",0x72c8a),("vr6DOFStatus",0x732a8)]:
    pat = struct.pack('<Q', base + rva)
    offs = []
    i = 0
    while True:
        i = data.find(pat, i)
        if i < 0: break
        offs.append(i)
        i += 1
    print(name, hex(base+rva), [hex(o) for o in offs[:8]])