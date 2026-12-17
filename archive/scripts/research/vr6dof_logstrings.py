import re
p = r"C:\Program Files\HwVRGlassLite\steamVRDriver\huaweiVR\bin\win64\VR6DOF.dll"
data = open(p,'rb').read()
ss = re.findall(rb'[ -~]{6,}', data)
seen=set()
for s in ss:
    t = s.decode('ascii','ignore')
    if re.search(r'\.log|Log|log|AppData|Documents|%s|C:\\|Program|Config|config|\.xml|\.ini|TEMP|Local', t) and t not in seen:
        seen.add(t)
        print(t[:140])