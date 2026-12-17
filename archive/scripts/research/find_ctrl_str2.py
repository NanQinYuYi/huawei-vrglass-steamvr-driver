import struct,re
p = r"C:\Program Files\HwVRGlassLite\steamVRDriver\huaweiVR\bin\win64\VR6DOF.dll"
data = open(p,'rb').read()
pe = struct.unpack_from('<I', data, 0x3c)[0]
nsec = struct.unpack_from('<H', data, pe+6)[0]; opt = struct.unpack_from('<H', data, pe+20)[0]
secs=[]; off=pe+24+opt
for i in range(nsec):
    name, vsize, va, rsize, roff = struct.unpack_from('<8sIIII', data, off); off+=40
    secs.append((va,vsize,roff,rsize))
def rva2off(rva):
    for va,vs,ro,rs in secs:
        if va<=rva<va+max(vs,rs): return ro+rva-va
for s in [b'ControllerEnable', b'ControllerIMU', b'slamTimetoGetController', b'ControllerPredictedTime', b'VrSlam::GetValue', b'GetSlamPosture error, no mAlgInstance', b'ControllerStatus.dll']:
    i = data.find(s)
    rva=None
    for va,vs,ro,rs in secs:
        if ro<=i<ro+rs: rva=va+i-ro
    print(s.decode(), hex(rva) if rva else None)