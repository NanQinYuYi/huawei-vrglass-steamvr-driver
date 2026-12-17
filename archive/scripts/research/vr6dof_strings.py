import struct
p = r"C:\Program Files\HwVRGlassLite\steamVRDriver\huaweiVR\bin\win64\VR6DOF.dll"
data = open(p,'rb').read()
pe = struct.unpack_from('<I', data, 0x3c)[0]
nsec = struct.unpack_from('<H', data, pe+6)[0]
opt = struct.unpack_from('<H', data, pe+20)[0]
secs = []
off = pe+24+opt
for i in range(nsec):
    name, vsize, va, rsize, roff = struct.unpack_from('<8sIIII', data, off)
    off += 40
    secs.append((va, vsize, roff, rsize))
def rva2off(rva):
    for va,vs,ro,rs in secs:
        if va <= rva < va+max(vs,rs): return ro + (rva-va)
    return None
for rva in [0x7D1D8,0x7D1F0,0x7D1F8,0x7D210,0x7D240,0x7D258,0x7D268,0x7D280,0x7D2A8,0x77734,0x7D2F0,0x7D300]:
    o = rva2off(rva)
    if o is None: print(hex(rva),"?"); continue
    s = data[o:o+160].split(b'\0')[0]
    print(hex(rva), s[:150])