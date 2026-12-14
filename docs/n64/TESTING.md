# Testing: ares and the checks

How to get the emulator, build the N64 host, and run each check: host-side
differential tests, state hashes and timing in ares. For the reasoning
behind particular checks, see the design documents. This page is the how-to.

The same page is on `main` and `hle-draft`. The HLE draft (`HLEDRAFT`),
Tier 1 (`TIER1`, `T1COV`), the coverage explorer (`tools/n64/coverage`) and
the lifter and Tier 1 tests (`tools/n64/lift`, `tools/n64/t1`) exist only on
`hle-draft` and branches made from it; on `main`, leave those flags out of
the examples. Everything else applies to both.

**What never goes in the repository** (PolyForm Noncommercial; see
AGENTS.md):
- ROMs;
- anything made from them: coverage outputs (`cov.bin`, `facts.bin`,
  `sites.txt`, `classes.bin`, `ent.bin`), generated C (`t1_game.c`), traces,
  dumps, disassembly;
- game screenshots.

Keep these in a scratch directory. The ROMs used so far are SMW, JM2 and
Pitfall (LoROM). You supply them.

## 1. Toolchain and ares

The cloud environment's setup script installs everything:
- the libdragon toolchain in `/opt/libdragon`;
- libdragon itself, pinned to `39d0d609…`;
- SDL3 in `/opt/sdl3`;
- ares v148 in `../ares` next to the repository, built for N64 only.

Two changes are made to that ares:
- IS-Viewer output (libdragon `debugf`) is mirrored to stderr, which is how
  logs reach us;
- `n64/profile/ares-console-timing.patch` is applied: a CPU clock calibrated
  against the console (`ARES_TIMING.md`).

Check rather than assume: `ares_run.sh` writes `timing: console` or
`timing: stock ares` to `OUTDIR/timing.txt`. (A session of 2026-12-13 had an
ares with the IS-Viewer change but without the timing patch.)

To do the same by hand:

```bash
git clone --depth 1 -b v148 https://github.com/ares-emulator/ares ares
```

```bash
sed -i 's|^auto Cartridge::ISViewer::messageChar(char c) -> void {$|&\n  fputc(c, stderr);|' ares/ares/n64/cartridge/isviewer.cpp
```

```bash
git -C ares apply "$PWD/superduperfx/n64/profile/ares-console-timing.patch"
```

```bash
cmake -S ares -B ares/build -G Ninja -DARES_CORES=n64 -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=/opt/sdl3
```

```bash
cmake --build ares/build -j4
```

Headless runs need `xvfb`, `x11-utils` and `imagemagick`. ares draws the
RDP with Vulkan, so `mesa-vulkan-drivers` (lavapipe) is needed as well.

**Cache profilers (optional).** Build a second ares from the same v148
checkout with the profiler patches added on top of the timing patch:
- `n64/profile/ares-icache-profiler.patch`;
- `n64/profile/ares-dcache-profiler.patch`.

Each patch's header says what to add by hand (one line in the IS-Viewer
handler) and which environment variables turn it on (`ARES_ICPROF`,
`ARES_DCPROF`, …).

(Checked 2026-12-13: only the instruction-cache patch has such a header.
The data-cache patch has none; it makes its IS-Viewer changes itself,
including the stderr line the `sed` above adds, so it does not apply after
that `sed`. On a clean v148 checkout this order applies: the data-cache
patch, then the timing patch, then the instruction-cache patch, then its
`icprof::message(c);` line by hand. `ARES_DCPROF` is read in the patch's
`dcprof.hpp`.)

**Running a ROM.**

```bash
ARES=/path/to/ares XDISP=81 n64/profile/ares_run.sh game.z64 OUTDIR 40
```

- It starts Xvfb on display `:XDISP` and runs ares for the given seconds
  (a list such as `"10 30 60"` takes a screenshot at each time).
- It writes `stdout.log` and `isviewer.log` (the game's log).
- Give each run that is going at the same time its own `XDISP`.
- Console timing is on by default. `ARES_STOCK_TIMING=1` gives ares's own
  clock.
- Audio output is off (`Audio/Driver=None`). With audio on, ares can hang
  at start-up trying to connect to PulseAudio.

**Determinism.** With console timing, the same image gives the same numbers
for the same frames on every run. But a run lasts a fixed wall time, so
how many frames it reaches depends on how busy the machine is. Compare
only frames that both runs reached. The number of frames reached is not a
speed measure. Three runs at once has worked; with six at once, some
failed to start.

## 2. Building the N64 host

From `n64/`, with `N64_INST=/opt/libdragon` and `/opt/libdragon/bin` on
`PATH`:

```bash
make -j4 ROM=/path/to/game.sfc HLEDRAFT=1 ROMPAGING=1
```

The three test games are built from the ROM alone: no game configuration
and no generated code. Their 65816 code runs through the interpreter and
the JIT. A build with recompiled code (`GEN_DIR`, `GEN_INC`, and
`CODECACHE=1` for SMW) needs the game's analysis config, which is kept with
the game's port and not in this repository (SMW's came from
SuperMarioWorldRecomp; `BRINGUP_NOTES.md`, "Measurement 1"). Every other
option and its default is listed with a comment in `n64/Makefile`.

| Option | Meaning |
|---|---|
| `HLEDRAFT=1` | the HLE draft (`HLE_DRAFT.md`) |
| `ROMPAGING=1` | the ROM in 8 KB pages; the default since 2026-12-14 (`ROMPAGING=0`: the ROM whole in RAM, which only SMW's fits) |
| `TIER1=1 T1COV=DIR` | Tier 1 from the coverage files in DIR (`TIER1_C.md`) |
| `T1OPT=0xff` | Tier 1 passes (bits, `t1opt.h`) |
| `T1KEEP=990` | Tier 1 functions written, in thousandths of the region entries |
| `EXTRA_CFLAGS=...` | defines for measurement and checks (below) |

Defines used through `EXTRA_CFLAGS`:

| Define | Effect |
|---|---|
| `-DN64_STATE_HASH -DN64_STATE_HASH_PERIOD=1` | hash WRAM, sound RAM and audio output every frame (`[state]` lines) |
| `-DN64_T1_REPORT` | Tier 1 runs, instructions, refusals and misses per 60 frames, and runs by how they left and by length (`[tier1]`) |
| `-DN64_TIME_CATS` | time per frame by category: 65816 code, sound CPU, I/O, … (`[tcat]`, from frame 360) |
| `-DSNESRECOMP_PLANT=n` | build a deliberate error, which a check must then catch |

Every build checks that pinned code is at its planned address
(`profile/check_placement.py`). A warning there means the code layout moved,
and timings against an earlier build may measure layout rather than the
change. On `hle-draft`, three functions are already reported misplaced in
every `HLEDRAFT=1` build (`cart_read`, `bridge_bus_read_word.part.0`,
`jit_translate`; the default build has none, checked 2026-12-13). That is a
known, stale baseline.

**`n64/profile/build_run.sh`** builds in a temporary copy of the tree, so
several builds can run at once (`BUILD_DIR=` cannot be used for that: it
breaks the RSP objects). It then runs the result in ares:

```bash
ARES=/path/to/ares n64/profile/build_run.sh game.sfc OUTDIR "HLEDRAFT=1 ROMPAGING=1 TIER1=1 T1COV=DIR" "-DN64_STATE_HASH -DN64_STATE_HASH_PERIOD=1" 81 40
```

It writes `OUTDIR/build.log`, `game.z64`, `game.map` and the ares logs.

## 3. Checks in ares

**State: does a change keep the game exactly the same?** Build the
reference and the change with `-DN64_STATE_HASH -DN64_STATE_HASH_PERIOD=1`,
run both, then:

```bash
n64/profile/state_cmp.py REF_OUTDIR NEW_OUTDIR
```

This compares WRAM, sound RAM, audio output and the sample count for every
frame both runs reached. Hashing every frame slows the run down, so these
runs say nothing about speed.

**Speed.** Build without hashes and run both for the same time (60 s was
used), then:

```bash
n64/profile/window_cmp.py REF/stdout.log NEW/stdout.log 180
```

This compares the average run time per frame (65816 and sound CPU) and the
whole frame (run + PPU + present) for each 60-frame window, plus a summary
after frame 180. Report windows that got slower: per AGENTS.md, a slower
game or window is not offset by gains elsewhere.

**Layout.** Did a change move code to different cache positions?

```bash
n64/profile/map_colour.py REF/game.map NEW/game.map
```

This counts the common symbols at the same 16 KB position.

**Where the time goes.** Build with `-DN64_TIME_CATS` and read the
`[tcat]` lines in `isviewer.log`. They start at frame 360. Run long enough
for both builds to reach the same windows.

**Native profile host.** `n64/profile/build.sh` builds the N64 host's
runtime for Linux. `n64/profile/check_hashes.sh ROM REF [FRAMES]` compares
its frame hashes with a saved reference. It is fast, but it is not the N64.

## 4. Host-side differential tests

These run on the development machine with `gcc`. Each compares new code
with the LLE reference interpreter (`runner/src/snes/interp816.c`). Each
has planted errors (`PLANT`): a check counts only if its plant fails.

**Coverage explorer** (`tools/n64/coverage`, `build.sh`). It runs a ROM
headless and writes the coverage files that Tier 1 and the tests read:

```bash
tools/n64/coverage/cov game.sfc OUTDIR 900
```

It also records what the sound CPU ran, for lifting the sound driver
(2026-12-13; the format is at "SPC700 recording" in `cov.c`):
- `spc_cov.bin`: each SPC700 instruction that ran, as a place and its bytes,
  with run counts, whether it was entered by a transfer, and whether it ran
  in clean state (before any exploration action changed the game's state);
- `spc_sites.txt`: the targets seen at each `JMP [!a+X]`;
- `spc_image_N.bin`: sound RAM when the boot ROM jumped to uploaded code,
  and at the end of each plain run. `summary.txt` lists them, marks the
  settled image, and lists the most-run instructions (the driver's wait).

The explorer runs the runner's S-DSP (`dsp.c`) beside the SPC700, with
its output off: a driver can read `ENDX`, `ENVX` and `OUTX`, which only
the DSP changes, and the echo writes sound RAM. `spc_check` checks one
plain run against the full sound emulation (`apu.c`): it replays the
run's port writes and compares each instruction run, the run counts and
the sound RAM at the end.

```bash
SPCPW=DIR/pw.txt tools/n64/coverage/cov game.sfc DIR 0 2 7200
tools/n64/coverage/spc_check DIR      # exit 0: the same
```

2026-12-13, 7200 frames with the menu presser: the same on the three
games (29 to 32 million instructions each). Before the explorer had the
S-DSP, Pitfall failed this check: its driver reads `ENDX` each tick, and
the explorer never saw a voice end. The check shares `spc.c` and `dsp.c`
with the explorer: it covers the explorer's own ports, timers and
stepping, not those two files.

**The sound driver as C, from the explorer's record**
(`tools/n64/spc_hle/auto.py`, 2026-12-13). `auto.py COVDIR NAME OUT.json`
writes the description `spc2c.py` takes with no per-game knowledge (the
main loop, its wait, the jump tables), and `check.sh` with `IMAGE=` runs
the C made from it against the SPC700 on the explorer run's port writes:

```bash
IMG=$(tools/n64/spc_hle/auto.py DIR auto_game DIR/auto.json)
IMAGE=$IMG tools/n64/spc_hle/check.sh game.sfc DIR/auto.json auto_game DIR/pw.txt DIR/w
```

(`DIR/summary.txt` must name the settled image: after a one-job run,
append the "settled image" line of its output.) Results are in
[SPC_DRIVER_HLE.md](SPC_DRIVER_HLE.md), "Descriptions made automatically".

`run_all.sh BUDGET OUTROOT ROM...` runs several ROMs. The current coverage
was made with a 900 s budget. `cov ROM OUTDIR 0 MODE FRAMES` does one plain
run from reset (with `T1TRACE`, a trace for `cache_sim`).

**Lifter** (`tools/n64/lift`, `build.sh`):

```bash
tools/n64/lift/lift_test [TESTS] [SEED] [PLANT] [DENSE] [CTL]
```

Random programs, lifted and run by the IR evaluator, against interp816.

**Tier 1** (`tools/n64/t1/build.sh [OUTDIR]` builds all of these):
- `o_test [TESTS] [SEED] [OPT] [PLANT]`: the IR passes against the
  unoptimized IR.
- `c_test [TESTS] [SEED] [PLANT] [BUDGET]`: C written by the emitter
  against the IR evaluator and interp816.
- `p_test [TESTS] [SEED] [INSNS] [BUDGET]`: a game's whole Tier 1 program
  against interp816.
- `cache_sim`: replays a trace against a simulated code cache.

o_test and c_test take random programs. With `T1_ROM` and `T1_COV` they
take a game's code instead; p_test always needs them. The test programs
compile C with `gcc` into a shared object, using:
- `T1_INC=tools/n64/t1` (headers; needed);
- `T1_TMP=DIR` (scratch; default `/tmp`).

The suite used for Tier 1, per game:

```bash
T1_INC=tools/n64/t1 T1_TMP=/tmp/t1 T1_ROM=game.sfc T1_COV=DIR/cov.bin T1_FACTS=DIR/facts.bin T1_SITES=DIR/sites.txt T1_OPT=0xff p_test 200 3 3000
```

- Repeat it with `T1_OPT=0` and with `T1_NOTIME=1`.
- Plants: `T1_PLANT=91`…`102`, each of which must fail. `t1c.h` and
  `t1opt.h` list them; `TIER1_C.md` records which game catches which.
- Then `c_test 800 21` and `lift_test`.

**Planted errors on the N64.** Build with `-DSNESRECOMP_PLANT=n` and
compare state with `state_cmp.py`. The run must differ from the
reference. If it does not, the check proves nothing.
