import cv2, numpy as np
cap=cv2.VideoCapture("demo.mp4"); fr=[]
for i in range(4):
    ok,f=cap.read(); fr.append(f)
print("frames", len(fr), fr[0].shape, "same as next?", [np.array_equal(fr[i],fr[i+1]) for i in range(3)])
A=cv2.cvtColor(fr[0],cv2.COLOR_BGR2GRAY).astype(np.int16)
B=cv2.cvtColor(fr[1],cv2.COLOR_BGR2GRAY).astype(np.int16)
best=(1e18,0,0)
for dy in range(-12,13):
    for dx in range(-12,13):
        a=A[max(0,dy):480+min(0,dy), max(0,dx):640+min(0,dx)]
        b=B[max(0,-dy):480+min(0,-dy) if dy<0 else 480-dy, max(0,-dx):640-dx]
        a=A[20:460,20:620]; 
        bb=B[20+dy:460+dy,20+dx:620+dx]
        s=np.abs(a-bb).mean()
        if s<best[0]: best=(s,dx,dy)
print(f"meilleur SAD: cout={best[0]:.2f} dx={best[1]} dy={best[2]}")
print("SAD sans MC:", np.abs(A[20:460,20:620]-B[20:460,20:620]).mean())
print("SAD MC(dx=7):", np.abs(A[20:460,20:620]-B[27:467,27:627]).mean())
