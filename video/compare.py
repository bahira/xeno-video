import os, zlib, bz2, lzma
out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "corpus")
tot = {"raw":0,"zlib":0,"bz2":0,"lzma":0}
print(f"{'file':20s} {'raw':>7s} {'zlib-9':>8s} {'bz2-9':>8s} {'lzma':>8s}")
for f in ["telemetry.bin","trajectory.f32","logs.json","argparse.py","stdlib_text.txt","dna.txt","image.rgb"]:
    b = open(os.path.join(out,f),"rb").read()
    z = len(zlib.compress(b,9)); bz = len(bz2.compress(b,9)); xz = len(lzma.compress(b, preset=9|lzma.PRESET_EXTREME))
    tot["raw"]+=len(b); tot["zlib"]+=z; tot["bz2"]+=bz; tot["lzma"]+=xz
    print(f"{f:20s} {len(b):7d} {z:8d} {bz:8d} {xz:8d}")
print(f"{'TOTAL':20s} {tot['raw']:7d} {tot['zlib']:8d} {tot['bz2']:8d} {tot['lzma']:8d}")
for k in ("zlib","bz2","lzma"):
    print(f"  {k:5s}: {100*tot[k]/tot['raw']:.2f}%")
