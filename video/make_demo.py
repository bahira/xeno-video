import cv2, numpy as np, os
HERE = os.path.dirname(os.path.abspath(__file__))
src = r"C:\Windows\Web\Wallpaper\Theme1\img13.jpg"
img = cv2.imread(src)
if img is None:
    # fallback: synthetic textured scene
    img = np.zeros((960, 1280, 3), np.uint8)
    for y in range(960):
        img[y, :] = (40 + y // 8, 60 + y // 12, 90 + y // 20)
    for i in range(60):
        cv2.circle(img, (int(100 + i * 19) % 1280, int(200 + 300 * np.sin(i))), 30 + i,
                   (80 + i * 3, 160, 200 - i * 2), -1)
img = cv2.resize(img, (1280, 960))
w, h, fps, n = 640, 480, 30, 150
vw = cv2.VideoWriter(os.path.join(HERE, "demo.mp4"), cv2.VideoWriter_fourcc(*"mp4v"), fps, (w, h))
if not vw.isOpened():
    vw = cv2.VideoWriter(os.path.join(HERE, "demo.avi"), cv2.VideoWriter_fourcc(*"MJPG"), fps, (w, h))
for i in range(n):
    t = i / n * 2 * np.pi
    x = int((1280 - w) / 2 + 180 * np.sin(t))
    y = int((960 - h) / 2 + 120 * np.cos(t * 1.3))
    x = max(0, min(1280 - w, x)); y = max(0, min(960 - h, y))
    f = img[y:y + h, x:x + w].copy()
    cv2.putText(f, f"XENO-VID demo  frame {i}", (16, h - 16),
                cv2.FONT_HERSHEY_SIMPLEX, 0.7, (255, 255, 255), 2)
    vw.write(f)
vw.release()
print("demo written:", [f for f in os.listdir(HERE) if f.startswith("demo.")],
      [os.path.getsize(os.path.join(HERE, f)) for f in os.listdir(HERE) if f.startswith("demo.")])
