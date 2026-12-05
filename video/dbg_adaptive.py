import cv2, numpy as np, ctypes, os, sys
lib = ctypes.CDLL(os.path.abspath("xeno_video.dll")); u8 = ctypes.POINTER(ctypes.c_ubyte)
lib.xv_compress_plane.argtypes = [u8, ctypes.c_int, ctypes.c_int, u8, ctypes.c_int]
lib.xv_compress_plane.restype = ctypes.c_int
lib.xv_encode_frame.argtypes = [u8, ctypes.c_int, ctypes.c_int, u8, u8, ctypes.c_int]
lib.xv_encode_frame.restype = ctypes.c_int

def frames(path, W, H, n=40):
    if path.endswith(".rgb"):
        f = open(path, "rb"); raw = W * H * 3
        for _ in range(n):
            b = f.read(raw)
            if len(b) < raw: break
            yield np.frombuffer(b, np.uint8).reshape(H, W, 3).copy()
    else:
        cap = cv2.VideoCapture(path)
        for _ in range(n):
            ok, f = cap.read()
            if not ok: break
            yield f

def run(path, W, H, n=40):
    win = cv2.createHanningWindow((W // 4, H // 4), cv2.CV_32F)
    sm = lambda im: cv2.resize(cv2.cvtColor(im, cv2.COLOR_BGR2GRAY), (W // 4, H // 4),
                               interpolation=cv2.INTER_AREA).astype(np.float32)
    raw = W * H * 3
    buf = np.empty(raw + 8192, np.uint8); dst = buf[9:]
    tot = dict(intra=0, P=0, Pmc=0); nf = 0; prev = None
    for cur in frames(path, W, H, n):
        if prev is None:
            prev = cur; continue
        nf += 1
        tot["intra"] += lib.xv_compress_plane(cur.ctypes.data_as(u8), W, H, dst.ctypes.data_as(u8), len(dst))
        d = (cur - prev) + 128
        tot["P"] += lib.xv_compress_plane(d.ctypes.data_as(u8), W, H, dst.ctypes.data_as(u8), len(dst))
        (dx, dy), resp = cv2.phaseCorrelate(sm(prev) * win, sm(cur) * win)
        dx, dy = (dx * 4, dy * 4) if resp >= 0.2 else (0.0, 0.0)
        p = cv2.warpAffine(prev, np.float32([[1, 0, dx], [0, 1, dy]]), (W, H),
                           flags=cv2.INTER_LINEAR, borderMode=cv2.BORDER_REPLICATE)
        d = (cur - p) + 128
        tot["Pmc"] += lib.xv_compress_plane(d.ctypes.data_as(u8), W, H, dst.ctypes.data_as(u8), len(dst))
        prev = cur
    print(f"{os.path.basename(path):14s} {nf:3d} P-frames | intra {100*tot['intra']/(nf*raw):5.2f}%  "
          f"P {100*tot['P']/(nf*raw):5.2f}%  P+MC {100*tot['Pmc']/(nf*raw):5.2f}%")

run("clip1.rgb", 640, 480, 40)
run("demo.mp4", 640, 480, 40)
run("noise.rgb", 320, 240, 20)
run("odd.rgb", 641, 481, 20)
