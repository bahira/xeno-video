import cv2, numpy as np, ctypes, struct, os
lib=ctypes.CDLL(os.path.join(os.path.dirname(os.path.abspath(__file__)),"xeno_video.dll")); u8=ctypes.POINTER(ctypes.c_ubyte)
lib.xv_decode_frame.argtypes=[u8,ctypes.c_int,ctypes.c_int,ctypes.c_int,u8,u8]
d=open("clip1.xv","rb").read()
magic,w,h,fps,key,nf=struct.unpack_from("<4sIIIII",d,0)
cap=cv2.VideoCapture("clip1.mp4"); prev=None; off=24; i=0; bad=0
outs=[np.empty((h,w,3),np.uint8),np.empty((h,w,3),np.uint8)]
while off+5<=len(d) and i<nf:
    t,ln=struct.unpack_from("<BI",d,off); off+=5
    p=np.frombuffer(d,dtype=np.uint8,count=ln,offset=off); off+=ln
    ok,src=cap.read()
    if not ok: break
    out=outs[i&1]
    assert lib.xv_decode_frame(p.ctypes.data_as(u8),ln,w,h,
        prev.ctypes.data_as(u8) if prev is not None else None,out.ctypes.data_as(u8))==0
    if not np.array_equal(src,out): bad+=1
    prev=out; i+=1
print(f"conteneur .xv: {i} trames decodees, {bad} differences vs source mp4 -> {'OK' if bad==0 else 'FAIL'}")
# camera static?
c=cv2.VideoCapture(0,cv2.CAP_DSHOW)
gs=[]
for k in range(5):
    r,f=c.read()
    if r: gs.append((float(f.mean()),float(f.std()),f.copy()))
c.release()
print("webcam:", [(round(a,1),round(b,1)) for a,b,_ in gs])
if len(gs)>1:
    print("variation entre trames:", float(np.abs(gs[-1][2].astype(int)-gs[0][2].astype(int)).mean()))
