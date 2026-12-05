import cv2, numpy as np, time
cap=cv2.VideoCapture("demo.mp4"); ok,prev=cap.read(); ok,cur=cap.read()
def prep(img,s=4):
    g=cv2.cvtColor(img,cv2.COLOR_BGR2GRAY)
    return cv2.resize(g,(img.shape[1]//s,img.shape[0]//s),interpolation=cv2.INTER_AREA).astype(np.float32)
w4,h4=640//4,480//4
win=cv2.createHanningWindow((w4,h4),cv2.CV_32F)
s1=prep(prev); s2=prep(cur)
t=time.perf_counter()
(dx,dy),resp=cv2.phaseCorrelate(s1*win,s2*win)
dt=(time.perf_counter()-t)*1e3
print(f"1/4 res: dx={dx:+.3f} dy={dy:+.3f} resp={resp:.3f} -> full px ({dx*4:+.2f},{dy*4:+.2f}) {dt:.2f} ms")
# pr?cision du sous-?chantillonnage : comparaison r?sidu
def warp(p,dx,dy):
    return cv2.warpAffine(p,np.float32([[1,0,dx],[0,1,dy]]),(p.shape[1],p.shape[0]),
                          flags=cv2.INTER_LINEAR,borderMode=cv2.BORDER_REPLICATE)
for name,mv in [("full-ref",(-6.99,0.95)),("coarse",(dx*4,dy*4)),("quart-pel",(round(dx*16)/4, round(dy*16)/4))]:
    p=warp(prev,*mv)
    print(f"  {name} mv=({mv[0]:+.2f},{mv[1]:+.2f}) residu {np.abs(p.astype(np.int16)-cur.astype(np.int16)).mean():.3f}")
print("  sans MC residu", np.abs(prev.astype(np.int16)-cur.astype(np.int16)).mean())
