import ctypes, ctypes.wintypes as wt, os, subprocess, sys, time
from PIL import ImageGrab
import cv2, numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
u32 = ctypes.windll.user32
u32.SetProcessDPIAware()

SRC = sys.argv[1] if len(sys.argv) > 1 else "demo.mp4"
p = subprocess.Popen([sys.executable, "player.py", "--video", SRC, "--loop"], cwd=HERE,
                     stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
hwnd = None
for _ in range(60):
    hwnd = u32.FindWindowW(None, "XENO-VID")
    if hwnd:
        break
    time.sleep(0.2)
if not hwnd:
    p.terminate(); raise SystemExit("fenetre introuvable")
u32.SetForegroundWindow(hwnd)
time.sleep(3)

rc = wt.RECT(); u32.GetClientRect(hwnd, ctypes.byref(rc))
pt = wt.POINT(0, 0); u32.ClientToScreen(hwnd, ctypes.byref(pt))
cw, ch = rc.right, rc.bottom

# Un seul grab peut tomber pendant un blit (dechirure).  On en prend plusieurs et
# on garde le meilleur : la paire de panneaux la plus proche.
best = None
for _ in range(8):
    a = cv2.cvtColor(np.array(ImageGrab.grab(bbox=(pt.x, pt.y, pt.x + cw, pt.y + ch))),
                     cv2.COLOR_RGB2BGR)
    m = float(np.abs(a[:, :cw // 3].astype(np.int16) - a[:, cw // 3:2 * (cw // 3)].astype(np.int16)).mean())
    if best is None or m < best[0]:
        best = (m, a)
    if m == 0.0:
        break
    time.sleep(0.35)
p.terminate()
try:
    p.wait(timeout=5)
except subprocess.TimeoutExpired:
    p.kill()

a = best[1]
cv2.imwrite(os.path.join(HERE, "window.png"), a)
print(f"client {cw}x{ch}  ratio {cw/ch:.3f}  (canvas 3:1 + 84px de bandeau)")
w3 = cw // 3
A, B, D = a[:, :w3], a[:, w3:2 * w3], a[:, 2 * w3:3 * w3]
body = slice(0, int(ch * 0.85))
print("ORIGINAL == DECODE a l'ecran:", np.array_equal(A[body], B[body]))
print("diff: max", int(D[body].max()), " mean", round(float(D[body].mean()), 3))
print("std panneaux:", [round(float(x[body].mean()), 1) for x in (A, B, D)])
# alignement : le panel B peut etre decale d'un pixel (largeur 3*w non divisible)
for s in (-1, 0, 1):
    if s < 0:
        x = float(np.abs(A[body][:, :s].astype(np.int16) - B[body][:, -s:].astype(np.int16)).mean())
    elif s > 0:
        x = float(np.abs(A[body][:, s:].astype(np.int16) - B[body][:, :-s].astype(np.int16)).mean())
    else:
        x = best[0]
    print(f"  decalage {s:+d}px : diff moyenne {x:.2f}/255")
