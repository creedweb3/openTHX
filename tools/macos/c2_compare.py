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
    return a


def first_sound(a):
    return next((i for i, v in enumerate(a) if v), len(a)) // 2 * 2


rec, ren = load(sys.argv[1]), load(sys.argv[2])
r0, n0 = first_sound(rec), first_sound(ren)
if n0 >= len(ren):
    print("the render is silent")
    sys.exit(1)
probe = ren[n0:n0 + 9600]
found = None
for off in range(max(0, r0 - 2 * 96000), min(len(rec) - len(probe), r0 + 2 * 96000), 2):
    if rec[off:off + len(probe)] == probe:
        found = off
        break
if found is None:
    print(f"no match: recording's first sound at frame {r0 // 2}, render's at {n0 // 2}")
    sys.exit(1)
tail = ren[n0:]
got = rec[found:found + len(tail)]
same = sum(1 for i in range(0, min(len(got), len(tail)), 2) if got[i] == tail[i] and got[i + 1] == tail[i + 1])
frames = len(tail) // 2
if len(got) < len(tail):
    print(f"recording too short: {len(got) // 2} of {frames} frames")
    sys.exit(1)
if same == frames:
    print(f"equal ({frames} frames), offset {found // 2 - r0 // 2:+d} frames from the first sound")
    sys.exit(0)
print(f"differs ({frames - same} of {frames} frames differ)")
sys.exit(1)
