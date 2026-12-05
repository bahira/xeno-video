import cv2, numpy as np, time
cap=cv2.VideoCapture("demo.mp4"); ok,prev=cap.read(); ok,cur=cap.read()
g1=cv2.cvtColor(prev,cv2.COLOR_BGR2GRAY).astype(np.float32)
g2=cv2.cvtColor(cur,cv2.COLOR_BGR2GRAY).astype(np.float32)
h,w=g1.shape
win=cv2.createHanningWindow((w,h),cv2.CV_32F)
for name,a,b in [("brut",g1,g2),("hann",g1*win,g2*win)]:
    t=time.perf_counter(); (dx,dy),resp=cv2.phaseCorrelate(a,b); dt=(time.perf_counter()-t)*1e3
    print(f"{name}: dx={dx:+.2f} dy={dy:+.2f} resp={resp:.3f} {dt:.2f} ms")
c=int(0.12*w), int(0.12*h)
for name,a,b in [("crop",g1[c:h-c,c:w-c],g2[c:h-c,c:w-c])]:
    t=time.perf_counter(); (dx,dy),resp=cv2.phaseCorrelate(a,b); dt=(time.perf_counter()-t)*1e3
    print(f"{name}: dx={dx:+.2f} dy={dy:+.2f} resp={resp:.3f} {dt:.2f} ms")
# multi-?chelle SAD vectoris? : sous-?chantillon /4, recherche ?5 (=?20 px)
def sad_mv(g1,g2,s=4,r=6):
    A=cv2.resize(g1,(w//s,h//s),interpolation=cv2.INTER_AREA).astype(np.float32)
    B=cv2.resize(g2,(w//s,h//s),interpolation=cv2.INTER_AREA).astype(np.float32)
    best=(1e9,0,0)
    for dy in range(-r,r+1):
        for dx in range(-r,r+1):
            a=A[max(0,dy):A.shape[0]+min(0,dy), max(0,dx):A.shape[1]+min(0,dx)]
            b=B[max(0,-dy):B.shape[0]-max(0,dy), max(0,-dx):B.shape[1]-max(0,dx)]
            cst=float(np.abs(a-b).mean())
            if cst<best[0]: best=(cst,dx*s,dy*s)
    return best
t=time.perf_counter(); print("sad/4:", sad_mv(g1,g2), f"{(time.perf_counter()-t)*1e3:.2f} ms")
