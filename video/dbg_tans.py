import cv2, numpy as np, ctypes, os
lib=ctypes.CDLL(os.path.abspath("xeno_video.dll")); u8=ctypes.POINTER(ctypes.c_ubyte)
lib.xv_tans_plane.argtypes=[u8,ctypes.c_int,u8,ctypes.c_int]; lib.xv_tans_plane.restype=ctypes.c_int
lib.xv_compress_plane.argtypes=[u8,ctypes.c_int,ctypes.c_int,u8,ctypes.c_int]; lib.xv_compress_plane.restype=ctypes.c_int
W,H=640,480; n=W*H*3
win=cv2.createHanningWindow((W//4,H//4),cv2.CV_32F)
sm=lambda im: cv2.resize(cv2.cvtColor(im,cv2.COLOR_BGR2GRAY),(W//4,H//4),interpolation=cv2.INTER_AREA).astype(np.float32)
buf=np.empty(n+8192,np.uint8); dst=buf[9:]
def run(path,N=40):
    cap=cv2.VideoCapture(path); ok,prev=cap.read(); tot=dict(intra=0,tnomc=0,tmc=0,m3mc=0); k=0
    while k<N-1:
        ok,cur=cap.read()
        if not ok: break
        k+=1
        tot["intra"]+=lib.xv_compress_plane(cur.ctypes.data_as(u8),W,H,dst.ctypes.data_as(u8),len(dst))
        d=((cur-prev)+128).reshape(-1)
        tot["tnomc"]+=lib.xv_tans_plane(d.ctypes.data_as(u8),n,dst.ctypes.data_as(u8),len(dst))
        (dx,dy),r=cv2.phaseCorrelate(sm(prev)*win,sm(cur)*win)
        dx,dy=(dx*4,dy*4) if r>=0.2 else (0,0)
        p=cv2.warpAffine(prev,np.float32([[1,0,dx],[0,1,dy]]),(W,H),flags=cv2.INTER_LINEAR,borderMode=cv2.BORDER_REPLICATE)
        d2=((cur-p)+128)
        tot["tmc"]+=lib.xv_tans_plane(d2.reshape(-1).ctypes.data_as(u8),n,dst.ctypes.data_as(u8),len(dst))
        tot["m3mc"]+=lib.xv_compress_plane(d2.ctypes.data_as(u8),W,H,dst.ctypes.data_as(u8),len(dst))
        prev=cur
    print(f"{os.path.basename(path):10s} {k} P | intra {100*tot['intra']/(k*n):5.2f}%  tANS(delta) {100*tot['tnomc']/(k*n):5.2f}%  "
          f"tANS+MC {100*tot['tmc']/(k*n):5.2f}%  MED+MC {100*tot['m3mc']/(k*n):5.2f}%")
run("demo.mp4")
