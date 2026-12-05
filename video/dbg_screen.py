import cv2, numpy as np, ctypes, os
lib=ctypes.CDLL(os.path.abspath("xeno_video.dll")); u8=ctypes.POINTER(ctypes.c_ubyte)
for f,args in (("xv_compress_plane",[u8,ctypes.c_int,ctypes.c_int,u8,ctypes.c_int]),
               ("xv_tans_plane",[u8,ctypes.c_int,u8,ctypes.c_int])):
    getattr(lib,f).argtypes=args; getattr(lib,f).restype=ctypes.c_int
W,H=640,480; n=W*H*3
img=cv2.imread(r"C:\Windows\Web\Wallpaper\Theme1\img13.jpg"); img=cv2.resize(img,(W,H))
win=cv2.createHanningWindow((W//4,H//4),cv2.CV_32F)
sm=lambda im: cv2.resize(cv2.cvtColor(im,cv2.COLOR_BGR2GRAY),(W//4,H//4),interpolation=cv2.INTER_AREA).astype(np.float32)
buf=np.empty(n+8192,np.uint8); dst=buf[9:]
tot=dict(intra=0,P=0,Pmc=0); prev=None; k=0
for i in range(40):
    f=img.copy()
    cv2.rectangle(f,(50+i*9,300),(250+i*9,400),(200,180,60),-1)      # objet mobile
    cv2.putText(f,f"frame {i}",(30,60),cv2.FONT_HERSHEY_SIMPLEX,1,(255,255,255),2)
    if prev is None: prev=f; continue
    k+=1
    tot["intra"]+=lib.xv_compress_plane(f.ctypes.data_as(u8),W,H,dst.ctypes.data_as(u8),len(dst))
    d=(f-prev)+128
    tot["P"]+=lib.xv_compress_plane(d.ctypes.data_as(u8),W,H,dst.ctypes.data_as(u8),len(dst))
    (dx,dy),r=cv2.phaseCorrelate(sm(prev)*win,sm(f)*win)
    dx,dy=(dx*4,dy*4) if r>=0.2 else (0,0)
    p=cv2.warpAffine(prev,np.float32([[1,0,dx],[0,1,dy]]),(W,H),flags=cv2.INTER_LINEAR,borderMode=cv2.BORDER_REPLICATE)
    d2=(f-p)+128
    tot["Pmc"]+=lib.xv_compress_plane(d2.ctypes.data_as(u8),W,H,dst.ctypes.data_as(u8),len(dst))
    prev=f
print(f"bureau statique + objet mobile, {k} trames")
for kk,v in tot.items(): print(f"  {kk:5s}: {100*v/(k*n):5.2f} %")
