"""Rejoue un flux .xv et le compare image par image a la source d'origine.

  python verify_demo.py [flux.xv] [source.mp4]

Par defaut : demo.xv vs demo.mp4.  Utilise le decodeur de player.py (pas de
duplication de la logique des trames P).
"""
import cv2, numpy as np, struct, os, sys
from player import Codec, HDR

xv = sys.argv[1] if len(sys.argv) > 1 else "demo.xv"
src = sys.argv[2] if len(sys.argv) > 2 else "demo.mp4"

d = open(xv, "rb").read()
magic, w, h, fps, keyint, nf = HDR.unpack_from(d, 0)
assert magic == b"XV01", "pas un flux .xv"
cap = cv2.VideoCapture(src)
c = Codec(w, h)
prev = None
outs = [np.empty((h, w, 3), np.uint8), np.empty((h, w, 3), np.uint8)]
off, i, bad = 24, 0, 0
types = {}
while off + 5 <= len(d) and (not nf or i < nf):
    t, ln = struct.unpack_from("<BI", d, off)
    off += 5
    payload = d[off:off + ln]
    off += ln
    ok, ref = cap.read()
    if not ok:
        break
    out = outs[i & 1]
    c.decode(payload, prev, out)
    types[t] = types.get(t, 0) + 1
    if not np.array_equal(ref, out):
        bad += 1
    prev = out
    i += 1
print(f"{xv} -> {i} trames, {bad} differences vs {src}  "
      f"{'OK' if bad == 0 and i == nf else 'FAIL'}  ({os.path.getsize(xv)} B, types {types})")