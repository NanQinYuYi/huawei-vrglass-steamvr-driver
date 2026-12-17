import struct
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
    secs.append((va, vsize, roff, rsize))
def rva2off(rva):
    for va,vs,ro,rs in secs:
        if va <= rva < va+max(vs,rs): return ro + (rva-va)
    return None
for rva in [0x72c50,0x72c68,0x72c8a,0x72c98,0x72cb0,0x72cd8,0x72ce8,0x72cf7,0x72d18,0x72d30,0x72d50]:
    o = rva2off(rva)
    if o is None: print(hex(rva),"?"); continue
    s = data[o:o+120].split(b'\0')[0]
    print(hex(rva), s[:110])