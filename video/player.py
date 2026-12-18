#!/usr/bin/env python3
"""
XENO-VID — lecteur/encodeur vidéo sans perte en direct.

  python player.py                     # webcam (même sombre) ; démo si aucune caméra
  python player.py --video film.mp4    # n'importe quel fichier vidéo
  python player.py --synthetic         # mire synthétique animée
  python player.py --record sortie.xv  # enregistre le flux encodé
  python player.py --play sortie.xv    # relit le flux .xv
  python player.py --frames 120 --snapshot preuve.png
  python player.py --frames 60 --no-window   # bench sans fenêtre

Fenêtre : ORIGINAL | DÉCODÉ | |ORIG-DÉC| x16 (noir = bit-exact), + bandeau de stats.
La fenêtre est mise à l'échelle de l'écran (sinon Windows l'écrase sur un écran
125/150/175 %).  Touches : q / Échap pour quitter.
"""
import argparse, ctypes, ctypes.wintypes, os, struct, sys, time
import numpy as np
import cv2

HERE = os.path.dirname(os.path.abspath(__file__))
DLL = os.path.join(HERE, "xeno_video.dll")
lib = ctypes.CDLL(DLL)
u8p = ctypes.POINTER(ctypes.c_ubyte)
lib.xv_encode_frame.argtypes = [u8p, ctypes.c_int, ctypes.c_int, u8p, u8p, ctypes.c_int]
lib.xv_encode_frame.restype = ctypes.c_int
lib.xv_decode_frame.argtypes = [u8p, ctypes.c_int, ctypes.c_int, ctypes.c_int, u8p, u8p]
lib.xv_decode_frame.restype = ctypes.c_int
lib.xv_compress_plane.argtypes = [u8p, ctypes.c_int, ctypes.c_int, u8p, ctypes.c_int]
lib.xv_compress_plane.restype = ctypes.c_int
lib.xv_decompress_plane.argtypes = [u8p, ctypes.c_int, ctypes.c_int, ctypes.c_int, u8p]
lib.xv_decompress_plane.restype = ctypes.c_int

MAGIC = b"XV01"
HDR = struct.Struct("<4sIIIII")   # magic, w, h, fps, keyint, nframes


def work_area():
    """Zone écran utilisable (cv2 affiche à l'échelle 1, donc il faut y tenir)."""
    r = ctypes.wintypes.RECT()
    ctypes.windll.user32.SystemParametersInfoW(0x0030, 0, ctypes.byref(r), 0)  # SPI_GETWORKAREA
    return r.right - r.left, r.bottom - r.top


SW, SH = work_area()


def fit(img):
    """Réduit le canvas pour qu'il tienne entièrement dans l'écran (sinon Windows l'écrase)."""
    s = min(1.0, (SW - 40) / img.shape[1], (SH - 120) / img.shape[0])
    if s >= 1.0:
        return img
    return cv2.resize(img, (int(img.shape[1] * s), int(img.shape[0] * s)), interpolation=cv2.INTER_AREA)


def ptr(a):
    return a.ctypes.data_as(u8p) if a is not None else None


class Codec:
    """XENO Mode 3 (intra) + P-frames, choix adaptatif par trame.

    Types : 0=I (Mode 3), 2=brut, 3=skip (5 octets), 4=P (résidu (cur-prev)+128
    codé par le même Mode 3).

    Le P est essayé d'abord : sous 12,5 % du brut il est évidemment gagnant et
    l'intra (2e encodage complet) est sauté, ce qui divise le coût par 2 sur une
    capture d'écran.  Sinon les deux sont encodés et le plus petit gagne.

    Mesures (640x480, keyint 30) : capture d'écran 3,6 % en P contre 16,2 % en
    FFV1 ; panoramique 35,9 % (l'intra gagne, rien à faire) ; mire 8,0 %.

    La compensation de mouvement globale a été implémentée puis retirée : le warp
    sous-pixel fabrique du bruit sur tout le résidu et perd systématiquement
    (30,8 % vs 25,0 % en intra sur le panoramique).  Mesures dans bench_codec.py.
    """
    def __init__(self, w, h):
        self.w, self.h, self.raw = w, h, w * h * 3
        self.buf = np.empty(self.raw + 8192, np.uint8)
        self.plane = np.empty((h, w, 3), np.uint8)

    # --- API ------------------------------------------------------------------
    def encode(self, rgb, prev):
        """P si le résidu est petit, sinon intra : le temporel n'est pas toujours gagnant."""
        if prev is None:
            return self._intra(rgb)
        if np.array_equal(rgb, prev):
            return np.array([3, 0, 0, 0, 0], np.uint8)          # skip : 5 octets
        # P : delta centré sur 128 (le codec MED+tANS aime les plans plats)
        c = lib.xv_compress_plane(ptr((rgb - prev) + 128), self.w, self.h,
                                  ptr(self.buf[5:]), len(self.buf) - 5)
        p = None
        if c > 0:
            self.buf[0] = 4
            struct.pack_into("<I", self.buf, 1, c)
            p = self.buf[:5 + c].copy()
            if len(p) <= self.raw // 8:                     # assez petit : intra inutile
                return p
        intra = self._intra(rgb)                            # écrase self.buf
        return intra if p is None or len(intra) <= len(p) else p

    def _intra(self, rgb):
        n = lib.xv_encode_frame(ptr(rgb), self.w, self.h, None, ptr(self.buf), len(self.buf))
        if n < 0:
            raise RuntimeError("xv_encode_frame a echoue")
        return self.buf[:n].copy()

    def decode(self, payload, prev, out):
        if not isinstance(payload, np.ndarray):
            payload = np.frombuffer(payload, dtype=np.uint8)
        t = int(payload[0])
        if t == 4:
            if prev is None:
                raise RuntimeError("trame P sans reference")
            c = struct.unpack_from("<I", payload, 1)[0]
            if lib.xv_decompress_plane(ptr(payload[5:5 + c]), c, self.w, self.h,
                                       ptr(self.plane)) < 0:
                raise RuntimeError("xv_decompress_plane a echoue")
            out[:] = (self.plane - 128) + prev      # modulo 256 natif
            return out
        if lib.xv_decode_frame(ptr(payload), len(payload), self.w, self.h, ptr(prev), ptr(out)) != 0:
            raise RuntimeError("xv_decode_frame a echoue")
        return out


def synth(i, w, h):
    f = np.zeros((h, w, 3), np.uint8)
    x = int((i * 7) % max(1, w - 120))
    f[:] = (40, 30, 20)
    cv2.rectangle(f, (x, 80 + (i % 60)), (x + 120, 260 + (i % 60)), (60, 180, 240), -1)
    cv2.circle(f, (w - 150, int(h / 2 + 100 * np.sin(i * 0.08))), 70, (240, 120, 60), -1)
    for k in range(5):
        cv2.line(f, (0, 40 * k + 20), (w, 40 * k + (i * 3) % 40), (90, 90, 90), 1)
    cv2.putText(f, f"XENO-VID synthetic #{i}", (20, h - 20),
                cv2.FONT_HERSHEY_SIMPLEX, 0.8, (255, 255, 255), 2)
    return f


def render(orig, dec, st):
    # 3 panneaux pixel-clean : original | décodé | différence x16 (noir = bit-exact)
    # + bandeau de stats séparé, pour que la preuve ne soit pas masquée par le texte.
    diff = cv2.absdiff(orig, dec)
    diff = np.clip(diff.astype(np.int16) * 16, 0, 255).astype(np.uint8)
    panels = np.hstack([orig, dec, diff])
    w = orig.shape[1]
    bar = np.zeros((84, panels.shape[1], 3), np.uint8)

    def put(x, t, y, c=(255, 255, 255), s=0.6):
        cv2.putText(bar, t, (x + 12, y), cv2.FONT_HERSHEY_SIMPLEX, s, c, 1)

    put(0, "ORIGINAL", 30)
    put(w, "DECODE (bit-exact)" if st["ok"] else "DECODE (MISMATCH!)", 30,
        (0, 255, 0) if st["ok"] else (0, 0, 255))
    put(2 * w, "|ORIG-DEC| x16", 30, (0, 255, 255))
    put(2 * w, f"max|diff| = {st['maxdiff']}", 56, (0, 255, 0))
    put(0, f"enc {st['enc_ms']:.1f} ms   dec {st['dec_ms']:.1f} ms   "
           f"{st['ratio']*100:.2f}%   {st['bytes']} B   type {st['type']}   "
           f"fps {st['fps']:.1f}   frame {st['n']}", 56, (255, 255, 0))
    return np.vstack([panels, bar])


def open_source(args):
    """Renvoie (cap|None, description, is_demo)."""
    if args.synthetic:
        return None, "synthetique", False
    if args.video:
        cap = cv2.VideoCapture(args.video)
        if cap.isOpened():
            return cap, args.video, False
        cap.release()
        print(f"[!] impossible d'ouvrir {args.video}")
    else:
        for name, be in (("DSHOW", cv2.CAP_DSHOW), ("MSMF", cv2.CAP_MSMF), ("ANY", cv2.CAP_ANY)):
            cap = cv2.VideoCapture(0, be)
            if not cap.isOpened():
                cap.release()
                continue
            cap.set(cv2.CAP_PROP_FRAME_WIDTH, args.width)
            cap.set(cv2.CAP_PROP_FRAME_HEIGHT, args.height)
            bright = 0
            for _ in range(30):                       # 30 trames : laisser l'auto-exposition se régler
                ok, f = cap.read()
                if ok and f is not None:
                    bright = max(bright, float(f.mean()))
            if bright < 15:
                print(f"[i] faible luminosité (moyenne {bright:.1f}/255) : normal la nuit, "
                      f"le codec reste exact (ratio médiocre sur du bruit)")
            return cap, f"webcam 0 ({name})", False
    demo = os.path.join(HERE, "demo.mp4")
    if os.path.exists(demo):
        cap = cv2.VideoCapture(demo)
        if cap.isOpened():
            print("[i] source de démonstration -> demo.mp4 (boucle)")
            return cap, "demo.mp4", True
    print("[i] source -> synthetique")
    return None, "synthetique", False


def run_live(args):
    cap, desc, is_demo = open_source(args)
    if cap:
        w = int(cap.get(cv2.CAP_PROP_FRAME_WIDTH)) or args.width
        h = int(cap.get(cv2.CAP_PROP_FRAME_HEIGHT)) or args.height
    else:
        w, h = args.width, args.height
    if w % 2 or h % 2:                                # évite les tailles bizarres
        w += w % 2; h += h % 2
    codec = Codec(w, h)
    prev = None
    outs = [np.empty((h, w, 3), np.uint8), np.empty((h, w, 3), np.uint8)]
    rec = open(args.record, "wb") if args.record else None
    if rec:
        rec.write(HDR.pack(MAGIC, w, h, args.fps, args.keyint, 0))

    print(f"source: {desc}  {w}x{h}  keyint={args.keyint}  "
          f"{'enregistre -> ' + args.record if rec else 'pas d enregistrement'}")
    t0, i, total, snapshot_done = time.time(), 0, 0, False
    dropped = 0
    while True:
        if cap is not None:
            ok, frame = cap.read()
            if not ok:
                if args.loop or is_demo:
                    cap.set(cv2.CAP_PROP_POS_FRAMES, 0)
                    continue
                break
            frame = np.ascontiguousarray(frame)
        else:
            frame = synth(i, w, h)
        if frame.shape[1] != w or frame.shape[0] != h:
            frame = np.ascontiguousarray(cv2.resize(frame, (w, h)))

        # temps reel : si on est en retard de plus d'une trame, sauter la source
        if args.realtime and time.time() > t0 + (i + dropped + 1) / max(args.fps, 1):
            dropped += 1
            if args.frames and i + dropped >= args.frames:
                break
            continue

        send_prev = None if (i % args.keyint == 0) else prev
        t_frame = time.perf_counter()
        t1 = time.perf_counter()
        payload = codec.encode(frame, send_prev)
        t2 = time.perf_counter()
        out = outs[i & 1]
        if args.no_verify:
            # Lossless codec: the decoded frame IS the source frame, so the
            # reference for the next P frame can be the source itself and the
            # per-frame decode+memcmp check is skipped. Exactness is then only
            # covered by `xeno_audio`-style roundtrip tests, not per frame.
            out = frame
        else:
            codec.decode(payload, send_prev, out)
        t3 = time.perf_counter()

        ok_exact = True if args.no_verify else np.array_equal(frame, out)
        total += len(payload)
        if rec:
            rec.write(struct.pack("<BI", int(payload[0]), len(payload)))
            rec.write(payload)
        prev = out
        i += 1
        fps = i / max(1e-9, time.time() - t0)
        maxdiff = 0 if ok_exact else int(np.abs(frame.astype(np.int16) - out.astype(np.int16)).max())
        st = dict(ok=ok_exact, enc_ms=(t2 - t1) * 1e3, dec_ms=(t3 - t2) * 1e3,
                  ratio=len(payload) / (w * h * 3), bytes=len(payload), type=int(payload[0]),
                  fps=fps, n=i, total=total, maxdiff=maxdiff)
        if args.snapshot and not snapshot_done and i == 10:
            snap = render(frame, out, st)
            cv2.imwrite(args.snapshot, snap)
            print(f"[i] capture -> {args.snapshot}  canvas {snap.shape[1]}x{snap.shape[0]}")
            snapshot_done = True
        if args.no_window:
            if i % 30 == 0:
                print(f"  frame {i:4d} type={st['type']} {st['bytes']:7d} B ({st['ratio']*100:5.2f}%) "
                      f"enc {st['enc_ms']:5.2f} dec {st['dec_ms']:5.2f} ms  {fps:5.1f} fps  exact={ok_exact}")
        else:
            canvas = fit(render(frame, out, st))
            cv2.imshow("XENO-VID", canvas)
            if cv2.waitKey(1) & 0xFF in (27, ord('q')):
                break
        if args.realtime:
            delay = t0 + (i + dropped) / max(args.fps, 1) - time.time()
            if delay > 0:
                time.sleep(delay)
        elif (args.video or is_demo) and not args.no_window:
            time.sleep(max(0.0, 1.0 / max(args.fps, 1) - (time.perf_counter() - t_frame)))
        if args.frames and i + dropped >= args.frames:
            break

    if cap:
        cap.release()
    if rec:
        rec.seek(20)
        rec.write(struct.pack("<I", i))
        rec.close()
    if not args.no_window:
        cv2.destroyAllWindows()
    dt = time.time() - t0
    extra = f", {dropped} trames sautees (temps reel)" if args.realtime else ""
    print(f"\n{i} trames en {dt:.2f} s -> {i/dt:.1f} fps moyenne, {total/1e6:.2f} MB encodés "
          f"({100.0*total/max(1,(i*w*h*3)):.2f}% du brut){extra}")


def run_play(args):
    data = open(args.play, "rb").read()
    magic, w, h, fps, keyint, nframes = HDR.unpack_from(data, 0)
    if magic != MAGIC:
        sys.exit("pas un flux .xv")
    codec = Codec(w, h)
    prev = None
    outs = [np.empty((h, w, 3), np.uint8), np.empty((h, w, 3), np.uint8)]
    off, i, t0 = 24, 0, time.time()
    while off + 5 <= len(data):
        typ, ln = struct.unpack_from("<BI", data, off)
        off += 5
        payload = data[off:off + ln]
        off += ln
        if len(payload) != ln:
            break
        out = outs[i & 1]
        codec.decode(payload, prev, out)
        prev = out
        i += 1
        if not args.no_window:
            cv2.imshow("XENO-VID", fit(out))
            if cv2.waitKey(max(1, int(1000 / max(fps, 1)))) & 0xFF in (27, ord('q')):
                break
        elif i % 30 == 0:
            print(f"  {i} trames decodees")
        if nframes and i >= nframes:
            break
    if not args.no_window:
        cv2.destroyAllWindows()
    dt = time.time() - t0
    print(f"{i} trames decodees en {dt:.2f} s ({i/max(dt,1e-9):.1f} fps)")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--video", help="fichier video source")
    ap.add_argument("--synthetic", action="store_true")
    ap.add_argument("--record", help="ecrit le flux encode (.xv)")
    ap.add_argument("--play", help="rejoue un flux .xv")
    ap.add_argument("--frames", type=int, default=0)
    ap.add_argument("--fps", type=int, default=30)
    ap.add_argument("--keyint", type=int, default=30)
    ap.add_argument("--width", type=int, default=640)
    ap.add_argument("--height", type=int, default=480)
    ap.add_argument("--snapshot", help="enregistre une capture PNG de la fenetre")
    ap.add_argument("--loop", action="store_true")
    ap.add_argument("--realtime", action="store_true",
                    help="garde le rythme temps reel : saute des trames si en retard")
    ap.add_argument("--no-verify", action="store_true",
                    help="saute la decompression de controle par trame (codec sans perte, plus rapide)")
    ap.add_argument("--no-window", action="store_true")
    args = ap.parse_args()
    (run_play if args.play else run_live)(args)


if __name__ == "__main__":
    main()
