"""Compare raw f32 audio for tests L3/L4 (docs/LINUX_PORT.md section 6).

Leading and trailing silent frames are trimmed first: the engine dumps from
an app's first audible 480-frame block, which starts at a different place on
each system.

  l3_compare.py same <got.f32> <got_ch> <want.f32> <want_ch> [map]
      exit 0 when equal byte for byte. map: for each channel of got, the
      channel of want it must hold, or "-" for silence (default: same).
  l3_compare.py find <got.f32> <got_ch> <dir>
      print the <dir>/*.in.f32 (Windows OPENTHX_DUMP inputs) equal to got.
  l3_compare.py lead <dump.f32> <ch>
      print the number of silent frames before the first sound.
  l3_compare.py mix <recorded.f32> <thx_out.f32> [gain]
      the headphones' recording holds the THX output as the engine mixes it
      (0 + x * gain), contiguous: exit 0 when equal.
"""
import array
import glob
import os
import struct
import sys


def frames(path, ch):
    a = array.array("I")
    with open(path, "rb") as f:
        a.frombytes(f.read())
    n = len(a) // ch
    rows = [tuple(a[i * ch:(i + 1) * ch]) for i in range(n)]
    silent = tuple([0] * ch)
    lo, hi = 0, n
    while lo < hi and rows[lo] == silent:
        lo += 1
    while hi > lo and rows[hi - 1] == silent:
        hi -= 1
    return rows[lo:hi]


def remap(rows, chmap):
    return [tuple(0 if m is None else r[m] for m in chmap) for r in rows]


def first_diff(a, b):
    for i, (x, y) in enumerate(zip(a, b)):
        if x != y:
            return i
    return min(len(a), len(b))


def f32(u):
    return struct.unpack("<f", struct.pack("<I", u))[0]


def main():
    mode = sys.argv[1]
    if mode == "same":
        got_ch, want_ch = int(sys.argv[3]), int(sys.argv[5])
        chmap = [None if m == "-" else int(m) for m in sys.argv[6].split(",")] if len(sys.argv) > 6 else list(range(got_ch))
        got = frames(sys.argv[2], got_ch)
        want = remap(frames(sys.argv[4], want_ch), chmap)
        # Trimming the source after the remap: channels mapped away may hold the edges.
        silent = tuple([0] * got_ch)
        while want and want[0] == silent:
            want.pop(0)
        while want and want[-1] == silent:
            want.pop()
        if got == want:
            print(f"equal ({len(got)} frames)")
            return 0
        i = first_diff(got, want)
        diff = [k for k, (x, y) in enumerate(zip(got, want)) if x != y]
        print(f"{len(diff)} frames differ, frames {i} to {diff[-1] if diff else '-'} of {len(got)}/{len(want)}: "
              f"{[f32(v) for v in got[i]] if i < len(got) else '-'} vs {[f32(v) for v in want[i]] if i < len(want) else '-'}")
        return 1
    if mode == "find":
        ch = int(sys.argv[3])
        got = frames(sys.argv[2], ch)
        hits = []
        for p in sorted(glob.glob(os.path.join(sys.argv[4], "*.in.f32"))):
            out = p[:-len(".in.f32")] + ".out.f32"
            wch = os.path.getsize(p) * 2 // os.path.getsize(out) if os.path.exists(out) else ch
            if wch == ch and frames(p, ch) == got:
                hits.append(os.path.basename(p))
        print(" ".join(hits) if hits else "no match")
        return 0 if hits else 1
    if mode == "lead":
        ch = int(sys.argv[3])
        a = array.array("I")
        with open(sys.argv[2], "rb") as f:
            a.frombytes(f.read())
        k = next((i for i, v in enumerate(a) if v), len(a))
        print(k // ch)
        return 0
    if mode == "mix":
        gain = float(sys.argv[4]) if len(sys.argv) > 4 else 1.0
        rec = frames(sys.argv[2], 2)
        g = struct.unpack("<f", struct.pack("<f", gain))[0]
        want = []
        for r in frames(sys.argv[3], 2):
            # float32 arithmetic of the mixer: 0 + x * g, then the volume of the sink (g == 1 here)
            want.append(tuple(struct.unpack("<I", struct.pack("<f", 0.0 + struct.unpack("<f", struct.pack("<f", f32(v) * g))[0]))[0]
                              for v in r))
        if rec == want:
            print(f"equal ({len(rec)} frames)")
            return 0
        diff = [i for i, (x, y) in enumerate(zip(rec, want)) if x != y]
        lengths = "" if len(rec) == len(want) else f", lengths {len(rec)}/{len(want)}"
        print(f"{len(diff)} frames differ, frames {diff[0] if diff else '-'} to {diff[-1] if diff else '-'}{lengths}")
        return 1
    return 2


if __name__ == "__main__":
    sys.exit(main())
