import cv2, numpy as np, time, sys
def mv_match(prev, cur, rad=24):
    h,w = cur.shape[:2]
    tx0, ty0 = w//4, h//4
    tpl = cur[ty0:ty0+h//2, tx0:tx0+w//2]
    x0=max(0,tx0-rad); y0=max(0,ty0-rad)
    roi = prev[y0:ty0+h//2+rad, x0:tx0+w//2+rad]
    res=cv2.matchTemplate(roi,tpl,cv2.TM_SQDIFF)
    _,_,loc,_=cv2.minMaxLoc(res)
    dx=loc[0]-(tx0-x0); dy=loc[1]-(ty0-y0)
    # raffinement parabolique
    fx=fy=0.0
    x,y=loc
    r=res
    if 0<x<r.shape[1]-1:
        a,b,c=r[y,x-1],r[y,x],r[y,x+1]; d=(a-c); den=(a-2*b+c)
        fx=0.5*d/den if den!=0 else 0.0
    if 0<y<r.shape[0]-1:
        a,b,c=r[y-1,x],r[y,x],r[y+1,x]; d=(a-c); den=(a-2*b+c)
        fy=0.5*d/den if den!=0 else 0.0
    fx=float(np.clip(fx,-1,1)); fy=float(np.clip(fy,-1,1))
    return dx+fx, dy+fy

def warp(p,dx,dy):
    return cv2.warpAffine(p,np.float32([[1,0,dx],[0,1,dy]]),(p.shape[1],p.shape[0]),
                          flags=cv2.INTER_LINEAR,borderMode=cv2.BORDER_REPLICATE)

for name in ("demo.mp4",):
    cap=cv2.VideoCapture(name); ok,prev=cap.read(); n=0
    t_mv=t_w=0.0; r_mc=[]; r_no=[]
    while True:
        ok,cur=cap.read()
        if not ok: break
        t0=time.perf_counter(); dx,dy=mv_match(prev,cur); t1=time.perf_counter()
        p=warp(prev,dx,dy); t2=time.perf_counter()
        t_mv+=t1-t0; t_w+=t2-t1
        r_mc.append(np.abs(p.astype(np.int16)-cur.astype(np.int16)).mean())
        r_no.append(np.abs(prev.astype(np.int16)-cur.astype(np.int16)).mean())
        prev=cur; n+=1
        if n==8: print("  mv:", [round(v,2) for v in mv_match(prev,cur)])
    print(f"{name}: {n} paires  mv {1000*t_mv/n:.2f} ms  warp {1000*t_w/n:.2f} ms")
    print(f"  residu MC {np.mean(r_mc):.2f}  sans MC {np.mean(r_no):.2f}  gain x{np.mean(r_no)/np.mean(r_mc):.2f}")
