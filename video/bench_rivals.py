import os, subprocess, time, sys

FF = r"C:\Users\Yuri\ffmpeg\ffmpeg-8.1.2-essentials_build\bin\ffmpeg.exe"
W, H, FPS = 640, 480, 30
CLIPS = ["demo_raw", "screen_raw", "graphics_raw"]


def run(cmd):
    t = time.perf_counter()
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return time.perf_counter() - t


print(f"{'clip':12s} {'codec':10s} {'taille':>10s} {'ratio':>7s} {'enc':>8s} {'dec':>8s}")
for c in CLIPS:
    raw = c + ".rgb"
    n = os.path.getsize(raw) / (W * H * 3)
    src = ["-f", "rawvideo", "-pix_fmt", "rgb24", "-s", f"{W}x{H}", "-r", str(FPS), "-i", raw]
    for name, args, ext in (
        ("x264rgb qp0", ["-c:v", "libx264rgb", "-qp", "0", "-preset", "veryfast"], "mkv"),
        ("ffv1", ["-c:v", "ffv1", "-level", "3"], "mkv"),
        ("utvideo", ["-c:v", "utvideo"], "mkv"),
    ):
        out = f"_cmp_{c}.{ext}"
        te = run([FF, "-y", "-loglevel", "error"] + src + args + [out])
        size = os.path.getsize(out)
        dec = "--"
        try:
            td = run([FF, "-y", "-loglevel", "error", "-i", out, "-f", "null", "-"])
            dec = f"{td:.2f}s"
        except Exception:
            pass
        print(f"{c:12s} {name:10s} {size/1e6:9.2f}M {100*size/(n*W*H*3):6.2f}% "
              f"{te:7.2f}s {dec:>8s}")
        os.remove(out)
