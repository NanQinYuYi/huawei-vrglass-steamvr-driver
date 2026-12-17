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
        if va <= rva < va+max(vs,rs):
            return ro + (rva - va)
    return None
obj = 0x1319d0
o = rva2off(obj)
vt = struct.unpack_from('<Q', data, o)[0]
print("object @", hex(obj), "vtable VA", hex(vt), "-> rva", hex(vt & 0xffffffff))
vo = rva2off(vt & 0xffffffff)
for i in range(24):
    fn = struct.unpack_from('<Q', data, vo + i*8)[0]
    print(f"  vtable[{i:x}] = {hex(fn)}")