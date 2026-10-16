"""Test L4 (docs/LINUX_PORT.md section 6): the headphones' recording of a
live Linux run against the Windows offline render of the same signal.

  l4_compare.py <recorded.f32> <render.f32> <thx_in.f32> <thx_ch> <source.f32> <source_ch> <play_tick> <rec_tick>

recorded: test_pw record of the stand-in headphones (stereo). render: the
Windows test_offline.exe output for the source (captures/reference/l4/out).
thx_in: the engine's OPENTHX_DUMP input of the app (to check that THX got
the source on its block grid, as test_offline gives it). play_tick and
rec_tick: the graph ticks test_pw printed for the first frame of the file
and of the recording.

Leading silent frames are trimmed from the recording and the render; the
recording must then hold the render (as the engine mixes one app at volume
1: 0 + x * 1) frame for frame for the render's whole length. The recording
goes on with THX's tail, which the offline render does not have.

Prints the result and the latency from the app's buffer to the headphones'
recording, in frames and ms; exit 0 when equal.
"""
import array
import struct
import sys


def load(path, ch):
    a = array.array("I")
    with open(path, "rb") as f:
        a.frombytes(f.read())
    return [tuple(a[i * ch:(i + 1) * ch]) for i in range(len(a) // ch)]


def first_sound(rows):
    silent = tuple([0] * len(rows[0])) if rows else ()
    return next((i for i, r in enumerate(rows) if r != silent), len(rows))


def mixed(u):  # the engine's mix of one app at volume 1: 0 + x * 1 (-0.0 becomes +0.0)
    x = struct.unpack("<f", struct.pack("<I", u))[0]
    return struct.unpack("<I", struct.pack("<f", 0.0 + x * 1.0))[0]


def main():
    rec_path, ref_path, thx_path = sys.argv[1], sys.argv[2], sys.argv[3]
    thx_ch, src_ch = int(sys.argv[4]), int(sys.argv[6])
    play_tick, rec_tick = int(sys.argv[7]), int(sys.argv[8])
    rec, ref = load(rec_path, 2), load(ref_path, 2)
    thx, src = load(thx_path, thx_ch), load(sys.argv[5], src_ch)

    # THX's input must start on the block grid exactly where the source does
    # (offset 0 within the source's first block), else the render is not comparable.
    lead_thx, lead_src = first_sound(thx), first_sound(src)
    aligned = lead_thx == lead_src % 480
    r0, j0 = first_sound(rec), first_sound(ref)
    want = [tuple(mixed(v) for v in r) for r in ref[j0:]]
    got = rec[r0:r0 + len(want)]
    equal = aligned and got == want
    # rec[r0] is render frame j0, the output of THX input frame j0, which is
    # source frame j0 - lead_thx + lead_src, played at play_tick + that.
    latency = (rec_tick + r0) - (play_tick + j0 - lead_thx + lead_src)
    detail = f"{len(want)} frames" if equal else (
        f"THX input starts at {lead_thx}, the source at {lead_src}" if not aligned else
        f"{sum(1 for x, y in zip(got, want) if x != y)} of {len(want)} frames differ"
        f"{'' if len(got) == len(want) else f', recording short by {len(want) - len(got)}'}")
    print(f"{'equal' if equal else 'differs'} ({detail}), latency {latency} frames = {latency / 48:.2f} ms")
    return 0 if equal else 1


if __name__ == "__main__":
    sys.exit(main())
