import cv2, numpy as np, sys, importlib.util
spec=importlib.util.spec_from_file_location("pl","player.py"); pl=importlib.util.module_from_spec(spec); spec.loader.exec_module(pl)
cap=cv2.VideoCapture("demo.mp4"); prev=None; c=pl.Codec(640,480)
for i in range(6):
    ok,f=cap.read()
    if i==0: prev=f; continue
    g1=cv2.cvtColor(prev,cv2.COLOR_BGR2GRAY).astype(np.float32)
    g2=cv2.cvtColor(f,cv2.COLOR_BGR2GRAY).astype(np.float32)
    (dx,dy),resp=cv2.phaseCorrelate(g1,g2)
    mv=c._mv(prev,f)
    p0=cv2.warpAffine(prev,np.float32([[1,0,mv[0]/4],[0,1,mv[1]/4]]),(640,480),
                      flags=cv2.INTER_LINEAR,borderMode=cv2.BORDER_REPLICATE)
    r=np.abs(p0.astype(np.int16)-f.astype(np.int16)).mean()
    r0=np.abs(prev.astype(np.int16)-f.astype(np.int16)).mean()
    print(f"frame {i}: phase=({dx:+.2f},{dy:+.2f}) resp={resp:.3f} mv4={mv} resid_mc={r:.2f} resid_nomc={r0:.2f} mvpx=({mv[0]/4:.2f},{mv[1]/4:.2f})")
    prev=f
