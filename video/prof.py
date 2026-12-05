import time, numpy as np, cv2, importlib.util, os
spec=importlib.util.spec_from_file_location("pl","player.py"); pl=importlib.util.module_from_spec(spec); spec.loader.exec_module(pl)
cap=cv2.VideoCapture("demo_ll.mkv"); ok,prev=cap.read(); c=pl.Codec(640,480)
t=dict(intra=0,eq=0,d0=0,est=0,total=0); n=0
while n<15:
    ok,f=cap.read()
    if not ok: break
    prev=f; ok2,g=cap.read()
    if not ok2: break
    t0=time.perf_counter()
    intra=c._intra(g); t1=time.perf_counter()
    eq=np.array_equal(g,prev); t2=time.perf_counter()
    d0=(g-prev)+128; t3=time.perf_counter()
    e=c._est(d0); t4=time.perf_counter()
    t["intra"]+=t1-t0; t["eq"]+=t2-t1; t["d0"]+=t3-t2; t["est"]+=t4-t3
    n+=1; prev=g
for k in ("intra","eq","d0","est"): print(f"  {k:6s} {1000*t[k]/n:6.2f} ms")
print(f"  total  {1000*sum(t.values())/n:6.2f} ms  ({n} paires)")
