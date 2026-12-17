import re
for fn in ["driver_huaweiVR_real.dll"]:
    p = r"C:\Program Files\HwVRGlassLite\steamVRDriver\huaweiVR\bin\win64\\"+fn
    data = open(p,'rb').read()
    ss = re.findall(rb'[ -~]{4,}', data)
    hits = []
    for s in ss:
        t = s.decode('ascii','ignore')
        if re.search(r'/input/|/output/|/pose/|trackpad|joystick|thumbstick|application_menu|system|trigger|grip|button_|a\b|b\b|x\b|y\b', t) and ('/input/' in t or '/output/' in t or '/pose/' in t or 'trackpad' in t.lower() or 'thumbstick' in t.lower() or 'joystick' in t.lower()):
            if t not in hits: hits.append(t)
    print("===", fn, len(hits))
    for h in hits[:60]: print("   "+h[:160])