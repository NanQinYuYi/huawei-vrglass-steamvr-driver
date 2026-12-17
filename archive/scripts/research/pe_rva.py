import struct, sys
p = r"C:\Program Files\HwVRGlassLite\steamVRDriver\huaweiVR\bin\win64\driver_huaweiVR_real.dll"
data = open(p,'rb').read()
pe = struct.unpack_from('<I', data, 0x3c)[0]
nsec = struct.unpack_from('<H', data, pe+6)[0]
opt = struct.unpack_from('<H', data, pe+20)[0]
secs = []
off = pe+24+opt
for i in range(nsec):
    name, vsize, va, rsize, roff = struct.unpack_from('<8sIIII', data, off)
    off += 40
    secs.append((name.rstrip(b'\0').decode(), va, vsize, roff, rsize))
    print(name.rstrip(b'\0').decode(), hex(va), hex(vsize), hex(roff), hex(rsize))
for s in [b"GetHwSlamClient", b"SlamInit", b"Hw6DofPoseUpdate", b"HwSlamApi", b"GetHwSlamClientApi", b"VR6DOF.dll", b"vr6DOFStatus"]:
    i = data.find(s)
    if i < 0: print(s, "not found"); continue
    rva = None
    for n,va,vs,ro,rs in secs:
        if ro <= i < ro+rs: rva = va + (i-ro)
    print(s.decode(), "fileoff", hex(i), "rva", hex(rva) if rva else None)