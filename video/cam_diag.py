import cv2, numpy as np
for name,be in [("DSHOW",cv2.CAP_DSHOW),("MSMF",cv2.CAP_MSMF),("ANY",cv2.CAP_ANY)]:
    for w,h in [(640,480),(1280,720)]:
        c=cv2.VideoCapture(0,be)
        if not c.isOpened():
            print(f"{name} {w}x{h}: OPEN FAIL"); c.release(); continue
        c.set(cv2.CAP_PROP_FRAME_WIDTH,w); c.set(cv2.CAP_PROP_FRAME_HEIGHT,h)
        ok=None; stats=[]
        for i in range(8):
            r,f=c.read()
            if not r: continue
            ok=f.shape
            stats.append((float(f.mean()),float(f.std()),int(f.max())))
        c.release()
        print(f"{name} {w}x{h}: shape={ok} samples={stats[:4]}")
