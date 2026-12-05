import cv2, numpy as np, os, sys, time
import importlib.util
spec = importlib.util.spec_from_file_location("pl", os.path.join(os.path.dirname(os.path.abspath(__file__)), "player.py"))
pl = importlib.util.module_from_spec(spec); spec.loader.exec_module(pl)


def frames(path, n=0):
    if path.endswith(".rgb"):
        b = open(path, "rb").read()
        raise SystemExit("utilise un .mp4/.avi")
    cap = cv2.VideoCapture(path)
    while True:
        ok, f = cap.read()
        if not ok:
            break
        yield f
        n -= 1
        if n == 0:
            break


def bench(path, keyint=30, warm=5):
    cap = cv2.VideoCapture(path)
    w = int(cap.get(cv2.CAP_PROP_FRAME_WIDTH)); h = int(cap.get(cv2.CAP_PROP_FRAME_HEIGHT))
    cap.release()
    c = pl.Codec(w, h)
    prev = out = None
    tot = enc = dec = 0.0
    bad = n = 0
    types = {}
    bufs = [np.empty((h, w, 3), np.uint8), np.empty((h, w, 3), np.uint8)]
    for f in frames(path):
        i = n
        n += 1
        ref = None if (i % keyint == 0) else prev
        t0 = time.perf_counter()
        p = c.encode(f, ref)
        t1 = time.perf_counter()
        o = bufs[i & 1]
        c.decode(p, ref, o)
        t2 = time.perf_counter()
        if not np.array_equal(f, o):
            bad += 1
        tot += len(p)
        types[int(p[0])] = types.get(int(p[0]), 0) + 1
        if i >= warm:
            enc += t1 - t0; dec += t2 - t1
        prev = o
    m = max(1, n - warm)
    fps_e, fps_d = 1000 / (1000 * enc / m), 1000 / (1000 * dec / m) if dec else 0
    mb = w * h * 3 / 1048576.0
    print(f"{os.path.basename(path):22s} {w}x{h} {n:3d} tr | {100*tot/(n*w*h*3):6.2f}% "
          f"({tot/1e6:6.2f} Mo) | enc {1000*enc/m:5.1f} ms ({m and mb/(enc/m):5.0f} MiB/s) "
          f"| dec {1000*dec/m:5.1f} ms ({m and mb/(dec/m):5.0f} MiB/s) | "
          f"types {types} | {'EXACT' if bad == 0 else str(bad)+' ERREURS'}")
    return tot, n


if __name__ == "__main__":
    for p in sys.argv[1:]:
        bench(p)
