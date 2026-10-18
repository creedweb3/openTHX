"""C2 (docs/MACOS_PORT.md section 5): a recording of the macOS engine's output
against the Windows offline render of the same signal.

  c2_compare.py <recorded.f32> <render.f32>

Both stereo interleaved float32. The recording's first sound is found, then
the offset (within 2 s) at which the render's first 4800 non-silent frames
match it bit for bit; from there the whole render must match. Prints the
result; exit 0 when equal.
"""
import array
import sys


def load(path):
    a = array.array("I")
    with open(path, "rb") as f:
        a.frombytes(f.read())
    for i, v in enumerate(a):  # -0.0 is +0.0 after the engine's mix (0 + x * 1), as l4_compare.py
        if v == 0x80000000:
            a[i] = 0
    return a


def first_sound(a):
    return next((i for i, v in enumerate(a) if v), len(a)) // 2 * 2


rec, ren = load(sys.argv[1]), load(sys.argv[2])
r0, n0 = first_sound(rec), first_sound(ren)
if n0 >= len(ren):
    print("the render is silent")
    sys.exit(1)
# Align on a probe 1 s into the render (the first blocks may suffer the
# start-up), then compare everything from the render's first sound.
at = n0 + 2 * 48000
probe = ren[at:at + 9600]
found = None
for off in range(max(0, r0 - 2 * 96000), min(len(rec) - len(probe), r0 + 4 * 96000), 2):
    if rec[off:off + len(probe)] == probe:
        found = off - (at - n0)
        break
if found is None or found < 0:
    print(f"no match: recording's first sound at frame {r0 // 2}, render's at {n0 // 2}")
    sys.exit(1)
tail = ren[n0:]
got = rec[found:found + len(tail)]
frames = len(tail) // 2
if len(got) < len(tail):
    print(f"recording too short: {len(got) // 2} of {frames} frames")
    sys.exit(1)
bad = [i // 2 for i in range(0, len(tail), 2) if got[i] != tail[i] or got[i + 1] != tail[i + 1]]
if not bad:
    print(f"equal ({frames} frames), offset {found // 2 - r0 // 2:+d} frames from the first sound")
    sys.exit(0)
runs = []
start = prev = bad[0]
for f in bad[1:]:
    if f != prev + 1:
        runs.append((start, prev))
        start = f
    prev = f
runs.append((start, prev))
# After the first mismatch: is the rest shifted (frames lost or added) or
# changed in value? Look for the render 0.5 s past the mismatch at offsets
# within 1 s; also say how big the differences are there.
at2 = bad[0] * 2 + 48000
shift = None
if at2 + 9600 < len(tail):
    probe2 = tail[at2:at2 + 9600]
    for d in range(-96000, 96000, 2):
        off = found + at2 + d
        if 0 <= off and off + len(probe2) <= len(rec) and rec[off:off + len(probe2)] == probe2:
            shift = d // 2
            break
import struct
def f(u): return struct.unpack("<f", struct.pack("<I", u))[0]
i = bad[0] * 2
peek = ", ".join(f"{f(got[j]):+.6f}/{f(tail[j]):+.6f}" for j in range(i, min(i + 8, len(tail)), 2))
print(f"differs ({len(bad)} of {frames} frames differ; first at {bad[0]}, {len(runs)} runs: " +
      ", ".join(f"{a}-{b}" for a, b in runs[:6]) + (" ..." if len(runs) > 6 else "") + "; " +
      (f"the rest is shifted by {shift:+d} frames" if shift is not None else "no shifted match within 1 s") +
      f"; recorded/render at the first mismatch: {peek})")
sys.exit(1)
