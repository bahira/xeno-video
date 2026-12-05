import cv2, numpy as np, ctypes, os, time
lib=ctypes.CDLL(os.path.abspath("xeno_video.dll")); u8=ctypes.POINTER(ctypes.c_ubyte)
lib.xv_compress_plane.argtypes=[u8,ctypes.c_int,ctypes.c_int,u8,ctypes.c_int]; lib.xv_compress_plane.restype=ctypes.c_int
W,H=640,480; raw=W*H*3
win=cv2.createHanningWindow((W//4,H//4),cv2.CV_32F)
def small(im): return cv2.resize(cv2.cvtColor(im,cv2.COLOR_BGR2GRAY),(W//4,H//4),interpolation=cv2.INTER_AREA).astype(np.float32)
def mv(p,c):
    (dx,dy),r=cv2.phaseCorrelate(small(p)*win,small(c)*win)
    if r<0.2: return 0.0,0.0
    return dx*4, dy*4
def warp(p,dx,dy,flag):
    return cv2.warpAffine(p,np.float32([[1,0,dx],[0,1,dy]]),(W,H),flags=flag,borderMode=cv2.BORDER_REPLICATE)
buf=np.empty(raw+8192,np.uint8); dst=buf[9:]
cap=cv2.VideoCapture("demo.mp4"); ok,prev=cap.read()
modes={"linear":cv2.INTER_LINEAR,"cubic":cv2.INTER_CUBIC,"lanczos":cv2.INTER_LANCZOS4}
tot={k:0 for k in ["intra","nomc"]+list(modes)}; n=0; t={k:0.0 for k in modes}
while n<20:
    ok,cur=cap.read()
    if not ok: break
    n+=1
    # intra
    tot["intra"]+=lib.xv_compress_plane(ctypes.cast(cur.ctypes.data_as(u8),u8),W,H,
        ctypes.cast(dst.ctypes.data_as(u8),u8),len(dst))
    # no MC
    d=(cur-prev)+128
    tot["nomc"]+=lib.xv_compress_plane(d.ctypes.data_as(u8),W,H,dst.ctypes.data_as(u8),len(dst))
    dx,dy=mv(prev,cur)
    for k,fl in modes.items():
        p=warp(prev,dx,dy,fl); d=(cur-p)+128
        tot[k]+=lib.xv_compress_plane(d.ctypes.data_as(u8),W,H,dst.ctypes.data_as(u8),len(dst))
    prev=cur
print(f"{n} trames P, mv moy derni?re paire ({dx:+.2f},{dy:+.2f}) px")
for k,v in tot.items(): print(f"  {k:8s}: {100*v/(n*raw):5.2f} %")
