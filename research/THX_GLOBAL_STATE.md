# Cross-instance state in RZTHXHPAPO.dll

Analysed 2026-10-15 with REA + Ghidra 12.1.4 and scratch test programs.
Target: `C:\Windows\System32\RZTHXHPAPO.dll`, SHA-256 `64eebc3c...0ea86c`.
Addresses are virtual addresses at the image base `0x180000000`.

## Summary

The state is the **C runtime `rand()` state of the calling thread**. It is not
a DLL global, not a heap cache and not the FPU control word.

- The DLL links the CRT statically. Its `rand()` (`0x18036848c`) keeps its
  LCG state in the per-thread CRT data: `_getptd()->_rand_state` at offset
  `+0x28`. `_getptd()` is `0x18037a9c8`. A new thread starts at seed 1.
- The only caller of `rand()` is a Fisher-Yates-style shuffle (`0x180224390`).
  The constructor of the reverb/late-field node `DSPinhead` (`0x180222bb0`)
  uses it through `0x180224cd0`. That function assigns 16 and 32 reflection
  directions in a random order. Each `DSPinhead` draws 48 `rand()` values
  (16 + 32).
- `DSPinhead` objects are built on the thread that calls
  `LockForProcess` (renderer creation and first settings) and on the thread
  that calls `APOProcess` (settings updates). The parameter worker thread
  does not build them.
- So every THX instance advances the `rand()` state of its calling threads.
  The next instance created on the same thread gets other reflection
  permutations. Its output differs by about -37 dB when the virtualizer and
  room are on.
- There is a second, smaller effect. The first renderer in the process also
  builds a process-wide engine singleton (`DAT_180701bc0`). The singleton
  builds one `DSPinhead` and draws 48 `rand()` values. Later instances do not
  repeat this.

Fix: give each instance its own `rand()` state. Swap it into
`_getptd()->_rand_state` around `LockForProcess` and every `APOProcess`. Start
at seed 1 for the instance that creates the engine singleton. Start at
`LCG^48(1)` for every later instance. The scratch test reproduces the
first-instance output bit for bit. This holds after a destroyed instance,
for two instances interleaved on one thread, and from a deliberately
scrambled thread state. See "Recipe" below.

## Reproduction and what it is not

Scratch harness `probe.cpp` links `engine/thx_apo.cpp` unchanged. All runs
use `captures/grid/in8_0.f32`, 8 channels, spatial/device/comm blobs.
"diff" is the number of differing float samples out of 1,632,000.

| Run | vs out_a (fresh single instance) |
|---|---|
| `test_offline` repeated | bit-identical |
| `OPENTHX_SECOND=1` (out_b) | diff 1,630,987, -37.30 dB, from frame 0 |
| same with **device.pb** as stream settings (virtualizer off) | bit-identical |
| first instance fed 0.0, 0.1 or 0.5 | all equal to out_b (input-independent) |
| first instance created + Initialize only (no `start`) | bit-identical |
| first instance `start()` but 0 extra blocks | equal to out_b |
| 2nd / 3rd / 5th instance after 1 / 2 / 4 destroyed ones | each one different (-37.4, -38.4, -36.0 dB) |
| `test_multi.exe` spatial,spatial | instance 1 == out_a, **instance 2 == out_b** |

The last row contradicts the earlier note that concurrent instances were
unaffected. `test_multi` starts the instances one after another on the main
thread, so instance 2 is affected exactly like the sequential case.

Ruled out:

- **Uninitialised heap.** Hooking the DLL's `HeapAlloc`/`HeapReAlloc`
  imports to zero (`HEAP_ZERO_MEMORY`) or fill (0x3C, 0x55) every allocation
  changes nothing. A fresh run stays equal to out_a and the second-instance
  run stays equal to out_b.
- **MXCSR.** THX leaves FTZ/DAZ set on the calling thread (`0x1FA0` to
  `0x9FF1`). Resetting it before the second instance, or setting
  FTZ/DAZ before a fresh instance, does not change the output.
- **Settings-diff state.** The THX logs of the first and the second instance
  are identical line for line. Both log "count = 1" and the same "detected
  ... change" sequence.
- **.data globals.** A snapshot diff of all writable sections before and
  after the first instance shows about 100 changed qwords. These are
  one-time protobuf default instances (`0x180700f38..`), the engine
  singleton, its mutex and the CRT tables. Restoring the non-CRT groups does
  not restore out_a. Restoring the protobuf table crashes.

## The code

`rand()` at `0x18036848c` is the MSVC CRT `rand` on per-thread data:

```c
uint FUN_18036848c(void) {                       // rand()
  longlong ptd = FUN_18037a9c8();                // _getptd(): FLS slot, calloc 0x3c8 on first use
  uint s = *(int *)(ptd + 0x28) * 0x343fd + 0x269ec3;
  *(uint *)(ptd + 0x28) = s;
  return s >> 0x10 & 0x7fff;
}
```

Bytes at `0x18036848c`: `48 83 EC 28 E8 33 25 01 00 69 48 28 FD 43 03 00`.
The `E8` displacement resolves to `_getptd` at `0x18037a9c8`. A search for
`FD 43 03 00` / `C3 9E 26 00` across all code sections finds only this one
copy. There is no Mersenne Twister constant (`0x6C078965`) and no
`0x41C64E6D`. `rand` has exactly one caller:

```c
void FUN_180224390(void *this, int n, int *perm) {   // shuffle
  for (i = 0; i < n; i++) perm[i] = i;
  for (i = 0; i < n; i++) { r = rand(); swap(perm[r % n], perm[i]); }
}
```

It is called twice, with n = 16 and n = 32, by `FUN_180224cd0`. That
function spreads 16 (then 32) directions over azimuth/elevation rings and
writes them into the node's tables at `+0x68/+0x88` (16) and `+0xc8/+0xe8`
(32) in the shuffled order. Its only caller is the `DSPinhead` constructor
`FUN_180222bb0` (vtable `DSPinhead::vftable`). That constructor also fills
fixed delay tables (`0xa8, 0x151, ...` and `0x54, 0xa8, ...`).

Call sites that build a `DSPinhead`, from return-address traces of every
48-call group (main thread, which made all the calls):

| Group | Stack (innermost to outermost) | When |
|---|---|---|
| engine singleton | ... `0x180215a4d` ... `0x1801bc766` (`FUN_1801bc5f0` "Initializing engine ...", "Default") ... `0x1801bc9ff` (`FUN_1801bc910`, creates `DAT_180701bc0` once) ... `0x18018937c` (`DysonicsHeadphoneRenderer` ctor) ... `0x180180453` | first renderer in the process only |
| renderer | ... `0x180215a4d` ... `0x18018959a` ... `0x18018946a` ... `0x1801827c6` (`FUN_180182760`, "Headphone renderer, create SUCCESS") ... `0x180180453` (`FUN_18017fef0` = **LockForProcess**) | every instance, 1 node |
| initial settings | ... `0x180212404` ... `0x180193e68` ... `0x1801827db` (`FUN_1801833e0` after renderer creation) ... `0x180180453` (LockForProcess) | every instance, 8 nodes |
| settings update | ... `0x180212404` ... `0x1801c12d7` ... `0x1801909d5` ... `0x1803b6e12` (`FUN_1803b6b80`, RT_CODE, **APOProcess**) | each applied settings change, 8 nodes |

`rand()` call counts measured by hooking `0x18036848c` with a faithful
re-implementation (the outputs stayed bit-identical to the unhooked DLL):
864 for the first instance (18 x 48) and 816 for every later one (17 x 48).
With spatial settings, `ThxApo::start()` yields 1 + 8 nodes in
LockForProcess and 8 more in APOProcess when the app blob arrives as an
update.

Other process-wide counters exist but do not affect the output:

- `DAT_1807011e0` is the renderer count in the log line. It goes up on
  create and down on destroy.
- `DAT_1807011e4` counts renderer creations up to 6. After that it sets a
  flag at renderer `+0x18a`.
- `DAT_180701228` is a renderer construction counter.

A 9th instance with the fix applied is still bit-identical to out_a, so none
of these change the audio.

## Experiments that pin it down

All use `probe.cpp`, which replaces `rand` at `0x18036848c` with a 14-byte
`jmp` to an equivalent LCG. The state is either thread-local, like the
CRT's, or reset on demand.

| Experiment | Result |
|---|---|
| hooked rand, per-thread state, fresh run | == out_a (hook is faithful) |
| hooked rand, per-thread state, second-instance run | == out_b |
| reset state to 1 before 2nd instance | differs from out_a (-37.79 dB); 2nd, 4th, any later instance now identical to each other |
| first instance run on its own `std::thread` (main thread's CRT state untouched) | same -37.79 dB result: only the singleton offset is left |
| reset state to `LCG^48(1)` before 2nd instance | **bit-identical to out_a** |
| same after 8 earlier instances (20 blocks each) | **bit-identical to out_a** |

## Recipe for engine/thx_apo.cpp (proposed, not applied)

Every call into the DLL that can build a `DSPinhead` runs on the caller's
thread: `LockForProcess` (inside `ThxApo::start`) and `APOProcess` (inside
`ThxApo::process` and the warm-up blocks in `start`). Wrap each of these
calls with a swap of the DLL's per-thread `rand()` state:

```cpp
// in namespace { ... }
BYTE *(*thx_getptd)();          // RZTHXHPAPO's static-CRT _getptd()
void **thx_engine_singleton;     // DAT_180701bc0, built by the first renderer

// After LoadLibraryW in ThxApo::load (once): find _getptd through the call in
// rand() so a different DLL build is rejected instead of corrupted.
BYTE *r = (BYTE *)g_mod + 0x36848c;
static const BYTE sig[] = {0x48, 0x83, 0xEC, 0x28, 0xE8};
static const BYTE tail[] = {0x69, 0x48, 0x28, 0xFD, 0x43, 0x03, 0x00};
if (!memcmp(r, sig, 5) && !memcmp(r + 9, tail, 7)) {
    thx_getptd = (BYTE *(*)())(r + 9 + *(INT32 *)(r + 5));   // = base + 0x37a9c8
    thx_engine_singleton = (void **)((BYTE *)g_mod + 0x701bc0);
}

// struct ThxApo::Impl: add
unsigned rand_state = 1;

// helper
template <class F> void with_rand_state(unsigned &state, F f) {
    if (!thx_getptd) { f(); return; }
    unsigned *slot = (unsigned *)(thx_getptd() + 0x28);   // _rand_state
    unsigned saved = *slot;
    *slot = state;
    f();
    state = *slot;
    *slot = saved;
}

// ThxApo::start, before LockForProcess:
//   the first renderer in the process draws 48 values for the engine
//   singleton before its own; later instances start where it stood then.
unsigned s = 1;
if (thx_engine_singleton && *thx_engine_singleton)
    for (int i = 0; i < 48; i++) s = s * 0x343fd + 0x269ec3;
m.rand_state = s;
// and wrap:  with_rand_state(m.rand_state, [&] { hr = m.cfg->LockForProcess(1, ins, 1, outs); });

// ThxApo::process: wrap the APOProcess call
with_rand_state(m.rand_state, [&] { m.rt->APOProcess(1, ips, 1, ops); });
```

Notes:

- `start()` already holds `g_create`, so the singleton check and creation
  cannot race between instances.
- `_getptd()` is cheap: one FLS read. The swap is per call, so instances
  that share the engine's audio thread keep separate sequences.
- `LCG^48(1)` = 48 steps of `s = s*0x343fd + 0x269ec3` from 1. The 48 is the
  one singleton `DSPinhead` (16 + 32 shuffle draws). It holds for this DLL
  build.
- Validation: scratch `fix.cpp` applies exactly this wrapper outside
  `thx_apo.cpp`. All three outputs are bit-identical to out_a:
  - an instance after a destroyed one, with the thread's DLL `rand` state
    first set to `0xDEADBEEF`;
  - two instances interleaved block by block on one thread (both outputs).
- Do not call our own `srand`. The engine's CRT is not the DLL's CRT, and
  `srand` there has no effect on THX.

## Does this explain THX's run-to-run variation in audiodg? (inference)

Very likely, but not measured inside audiodg. No audiodg experiment was run,
by rule.

- In audiodg the APO's `LockForProcess` and `APOProcess` run on audiodg's
  long-lived threads. Every THX stream start draws 816 or more values from
  the `rand()` state of the thread that locks it. An applied settings update
  draws 384 (8 x 48) from the processing thread. This was observed for the
  device-to-app blob update. Which fields trigger a rebuild was not
  checked. The first
  THX renderer since audiodg started draws 48 more.
- So the reflection permutations a stream gets depend on how many THX
  streams and settings changes audiodg handled before, on those threads.
  Repeated captures of the same signal then differ, just like a second
  instance here.
- The magnitude matches. FINDINGS reports that two real-THX captures null to
  -38.4 dB. Here, permutation changes give -36.0 to -38.4 dB with spatial
  settings.
- It also matches the cases without variation. With the virtualizer off
  (device blob, "Stereo" apps) the permutations do not affect the output.
  FINDINGS reports real THX and openTHX bit-identical in that mode.
- Consequence: real THX with room/virtualizer on is not reproducible
  sample-exact from outside. Its per-stream state is a hidden function of
  audiodg's history. openTHX with the recipe always produces the "first
  stream in a fresh audiodg" variant. That is one valid member of the set of
  outputs real THX can produce. A bit-exact A/B against real THX in spatial
  mode would need the same thread state. In principle that is the first
  spatial stream right after audiodg restarts, if the same thread both locks
  and processes it. That is unverified, because which audiodg threads call
  LockForProcess and APOProcess has not been checked.
