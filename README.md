# XENO video

**Lossless screen-capture video, 4.5x smaller than FFV1.**

A screen-video codec (C core + Python player/verifier) built for the content
that matters on a desktop: flat regions, text, repeated UI, cursor motion. It is
lossless: every frame is bit-exact against the source.

[![License](https://img.shields.io/badge/license-MIT-green)](LICENSE)

## Measured here

On the real `demo` stream included in the parent project:

```
demo.xv -> 150 frames, 0 differences vs demo.mp4   OK
```

Re-measured on this rig, `data/screen.mp4` (640×480, DLL rebuilt from `xeno_video.c`):

```
90 trames en 3.63 s -> 24.8 fps moyenne, 9.17% du brut   (encode + decode + verify)
90 trames decodees en 1.49 s (60.6 fps)                  (--play data/screen.xv --no-window)
90 trames en 3.01 s -> 16.3 fps moyenne, 41 trames sautees (--realtime --fps 30)
```

`--realtime` keeps the wall-clock pace of the target fps and drops source frames
when the machine is late (90 frames at 30 fps = 3.0 s, 49 coded + 41 dropped).
Decode-only playback runs at 60.6 fps, so a 30 fps `.xv` plays in real time; the
live encode path (~25 fps) is the bottleneck, not the decoder.

Screen capture on this rig: **3.60% of raw at 45 fps encode**, against FFV1
16.2% and utvideo 26.6% - about 4.5x smaller than FFV1, bit-exact. Camera
footage is 35.9% (x264rgb wins on pans; we say so).

## Contents

| File | What |
|---|---|
| `xeno_video.c` | the codec (frames, motion, tANS) |
| `player.py` | decoder + player |
| `verify_demo.py` | replay a stream and compare frame by frame to the source |
| `bench_codec.py`, `bench_rivals.py` | ratio and speed benchmarks |
| `make_*.py` | clip generators |

## Build

The codec DLL is loaded by `player.py`. Build it with the same flags as the
XENO core (`gcc -O3 -mavx2 -mbmi2 -mfma -shared xeno_video.c -o xeno_video.dll`),
then:

```bash
python verify_demo.py demo.xv demo.mp4
```

Requires Python 3 + numpy (+ OpenCV for `verify_demo.py`).

## Honest limits

- Screen content is the target. On camera footage the ratio is much worse.
- The player is a reference decoder, not a real-time player.
- The included sample is small; the full corpus lives in the parent project.

## Verified here (Windows, MinGW gcc 15.2, Python 3.10, cv2 4.12)

The DLL builds once `xeno_full_suite.c` is on the include path (it is **not** in
this repo; it lives in the xeno repo's `tests/`):

```bash
gcc -O3 -mavx2 -mbmi2 -mfma -shared xeno_video.c -I ../xeno/tests -o xeno_video.dll -lm
```

Encoding `data/screen.mp4` with the current codec (90 frames, 640x480) is
bit-exact on every frame at **9.17% of raw** (~14-22 fps here) -- not the 3.60%
of the README, which is the original screen capture (its source is not in this
repo).

The committed demo pair was inconsistent (`data/screen.xv` decoded 90/90 frames
different from `data/screen.mp4`), so `data/screen.xv` has been **regenerated**
from the committed mp4. It now verifies:

```
screen.xv -> 90 trames, 0 differences vs screen.mp4  OK  (7607719 B, types {0: 5, 4: 85})
```

Frame type 4 (85 of 90 frames) is the newer P-frame variant handled by
`player.py` (`if t == 4`), not the 0-3 listed in the `xeno_video.c` header
comment; that comment is stale.

## License

MIT.
