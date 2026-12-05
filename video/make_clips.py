import cv2, numpy as np, os, subprocess

HERE = os.path.dirname(os.path.abspath(__file__))
W, H, N = 640, 480, 90
ff = r"C:\Users\Yuri\ffmpeg\ffmpeg-8.1.2-essentials_build\bin\ffmpeg.exe"
img = cv2.resize(cv2.imread(r"C:\Windows\Web\Wallpaper\Theme1\img13.jpg"), (1280, 960))


def demopan(i):
    t = i / N * 2 * np.pi
    x = int((1280 - W) / 2 + 180 * np.sin(t))
    y = int((960 - H) / 2 + 120 * np.cos(t * 1.3))
    x = max(0, min(1280 - W, x)); y = max(0, min(960 - H, y))
    f = img[y:y + H, x:x + W].copy()
    cv2.putText(f, f"XENO-VID demo  frame {i}", (16, H - 16),
                cv2.FONT_HERSHEY_SIMPLEX, 0.7, (255, 255, 255), 2)
    return f


def screen(i):
    f = cv2.resize(img, (W, H)).copy()
    x = 40 + int(120 * np.sin(i * 0.06)); y = 60 + int(60 * np.cos(i * 0.09))
    cv2.rectangle(f, (x, y), (x + 330, y + 230), (250, 250, 250), -1)
    cv2.rectangle(f, (x, y), (x + 330, y + 230), (90, 90, 90), 2)
    cv2.rectangle(f, (x, y), (x + 330, y + 28), (60, 120, 200), -1)
    cv2.putText(f, "xeno_vid.py - editeur", (x + 10, y + 20), cv2.FONT_HERSHEY_SIMPLEX, 0.5,
                (255, 255, 255), 1)
    for k in range(8):
        cv2.putText(f, f"ligne {k}: valeur = {(k*37+i) % 101}", (x + 14, y + 60 + 22 * k),
                    cv2.FONT_HERSHEY_SIMPLEX, 0.45, (40, 40, 40), 1)
    cv2.circle(f, (560, 120 + int(80 * np.sin(i * 0.1))), 26, (60, 180, 240), -1)
    return f


for name, gen in (("demo_raw", demopan), ("screen_raw", screen)):
    raw = os.path.join(HERE, name + ".rgb")
    with open(raw, "wb") as fh:
        for i in range(N):
            fh.write(gen(i).tobytes())
    out = os.path.join(HERE, name.replace("_raw", "_ll") + ".mkv")
    subprocess.run([ff, "-y", "-loglevel", "error", "-f", "rawvideo", "-pix_fmt", "rgb24",
                    "-s", f"{W}x{H}", "-r", "30", "-i", raw, "-c:v", "ffv1", out], check=True)
    print(out, os.path.getsize(out))
