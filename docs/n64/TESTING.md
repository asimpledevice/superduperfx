# Testing: ares and the checks

How to get the emulator, build the N64 host, and run each check: host-side
differential tests, state hashes and timing in ares. For the reasoning
behind particular checks, see the design documents. This page is the how-to.

This page is for `main` (updated 2026-12-31). The default build runs the
game's code on the compact interpreter; `COMPACT=0` is its reference. Tier 1,
the JIT, the coverage explorer and their tests are on the branch `tier1-jit-ref`. The HLE draft
(`HLEDRAFT=1`) is only on the `hle-draft` branch, kept for reference.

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
  against the console (`ARES_TIMING.md`). An ares built with this patch from
  before 2026-12-30 leaves out part of the instruction-cache misses: apply the
  present one and rebuild.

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

**"Illegal instruction" when ares starts.** ares is compiled for the exact
CPU it is built on (`-march=native`), so it can stop working when a cloud
session moves to another machine (2026-12-26). Build it portable instead:

```bash
cmake -S ares -B ares/build-portable -G Ninja -DARES_CORES=n64 -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=/opt/sdl3 -DARES_BUILD_LOCAL=OFF -DCMAKE_C_FLAGS=-march=x86-64-v3 -DCMAKE_CXX_FLAGS=-march=x86-64-v3
```

```bash
cmake --build ares/build-portable -j4
```

Then set `ARES=.../ares/build-portable/rundir/bin/ares`. The emulated times
do not depend on it: 240 frames were equal to the microsecond.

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
make -j4 ROM=/path/to/game.sfc
```

The three test games are built from the ROM alone: no game configuration
and no generated code supplied. Every other
option and its default is listed with a comment in `n64/Makefile`, and by kind in
[`BUILD_OPTIONS.md`](BUILD_OPTIONS.md).

| Option | Meaning |
|---|---|
| `COMPACT=0` | the reference: every 65816 instruction by `interp816.c` |
| `SPCDRV=0` | the SPC700 an instruction at a time in place of the sound driver's interpreter, the reference (`CODE_SIZE.md`, section 4). Compare Pitfall with `FESKIP=0`. The interpreter's tests: `SPC_DRIVER_HLE.md`; every opcode against a second SPC700 kept for the tests (`spc700_ref.c`): `tools/n64/spc_hle/test/run_one_test.sh` |
| `SPCPLAIN=2` | check mode: each plain store of the sound driver is checked, wrong ones counted (`[spcplain]`; `DSP_FRONT_END.md`) |
| `EXTRA_CFLAGS=...` | defines for measurement and checks (below) |

Defines used through `EXTRA_CFLAGS`:

| Define | Effect |
|---|---|
| `-DN64_STATE_HASH -DN64_STATE_HASH_PERIOD=1` | hash WRAM, sound RAM and audio output every frame (`[state]` lines) |
| `-DN64_STATE_HASH_BUT=0x53` | (with it) leave one address of sound RAM out of its hash: where `FESKIP=1` may differ in Pitfall |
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
ARES=/path/to/ares n64/profile/build_run.sh game.sfc OUTDIR "" "-DN64_STATE_HASH -DN64_STATE_HASH_PERIOD=1" 81 40
```

It writes `OUTDIR/build.log`, `game.z64`, `game.map` and the ares logs.

## 3. Checks in ares

**State: does a change keep the game exactly the same?** Build the
reference and the change with `-DN64_STATE_HASH -DN64_STATE_HASH_PERIOD=1`,
run both, then:

```bash
n64/profile/state_cmp.py REF_OUTDIR NEW_OUTDIR
```

This compares, for every frame both runs reached: WRAM, sound RAM, audio
output and the sample count (`state`); video memory, sprites, colours and the
data ports (`ppumem`); and every write to the PPU with the line it was made on
(`journal`, since 2027-01-02: what the picture is drawn from, and the only one
that shows a write on a wrong line; `-DSNESRECOMP_PLANT=61` is such an error). Hashing every frame slows the run down, so these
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
`[tcat]` lines in `isviewer.log`. They start at frame 360. `opcodes`, at
the line's end, is the game's own 65816 code, and `[tcat2]` has the lean
loop and wait replay: both are categories too, and without them the line
does not add up. Run long enough
for both builds to reach the same windows.

**Native profile host.** `n64/profile/build.sh` builds the N64 host's
runtime for Linux. `n64/profile/check_hashes.sh ROM REF [FRAMES]` compares
its frame hashes with a saved reference. It is fast, but it is not the N64.

## 4. Host-side differential tests

These run on the development machine with `gcc`. Each compares new code
with the LLE reference interpreter (`runner/src/snes/interp816.c`). Each
has planted errors (`PLANT`): a check counts only if its plant fails.

**The compact interpreter** (the default, CODE_SIZE.md section 4):
`tools/n64/compact/run.sh ROM [N] [SEED]` compares it with interp816
on a game's own code (found by a walk from the ROM's vectors; a quarter of the tests
start at any ROM byte), in a MIPS emulator (needs qemu-user-static); `plants.sh ROM` must report every planted error on at least one of the three games (none shows them all; 8,000 runs each are enough, in about four minutes for the three side by side)
as caught.

**Both CPUs in one loop** (sound uploads, CODE_SIZE.md section 4): `tools/n64/pair/run.sh [N] [SEED]` compares
`apu_pair.inc` with the plain way on made-up uploads and code (no ROM needed); `plants.sh [N]` must report every planted
error as caught (give it 9,000: fewer miss some).

**The torture ROM** (in ares): `n64/tools/cpu_torture.sh [SEED] [SECONDS]` makes a
ROM of random 65816 programs (`cpu_torture.py`; no game data) and compares work RAM
between `COMPACT=0` and the default build. `TORTURE_IO=1` adds registers, DMA and
interrupts, `TORTURE_IND=1` indirect jumps, `PLANT=n` an error it must catch.

**Planted errors on the N64.** Build with `-DSNESRECOMP_PLANT=n` and
compare state with `state_cmp.py`. The run must differ from the
reference. If it does not, the check proves nothing.
