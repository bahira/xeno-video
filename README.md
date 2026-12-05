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

Encoding `data/screen.mp4` with the current codec (90 frames, 640x480,
`player.py --video ../data/screen.mp4 --frames 90 --no-window`) is bit-exact on
every frame, at **9.17% of raw** and 22 fps here -- not the 3.60% / 45 fps of the
README (that figure is for the original screen capture, not this mp4).

The committed demo pair is **inconsistent**: `data/screen.xv` is 2,986,871 B =
3.60% of the 90 raw frames (so it matches the README ratio), but
`verify_demo.py data/screen.xv data/screen.mp4` reports **90/90 frames
different**. The stream decodes fine; its source is simply not the committed
mp4. Also, the stream uses frame type 4 (87 of 90), while the header comment in
`xeno_video.c` documents only types 0-3.

## License

MIT.
