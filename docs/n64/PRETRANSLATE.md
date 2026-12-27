# Translating during recompilation: a plan

2026-12-01. Owner direction: plan a pre-translation stage in the
recompilation process. Companion: [CPU_REDESIGN.md](CPU_REDESIGN.md).
Nothing here is built.

**Closed, 2026-12-27.** The recompiler this plan builds on (`recompiler-rs`,
`recompiler/v2`, the cfg files, `CODECACHE`) was removed; the last commit
that has it is `983fdf7`. Tier 1 ([TIER1_C.md](TIER1_C.md)) does the
plan's work from the ROM alone, for plain LoROM games. The text below is
kept for its measurements and describes the tree as it was.

**Deferred by owner direction, 2026-12-01.** P0 below was run and answered:
translated code already runs Super Mario World at the compiled-C build's
speed in steady state, so this plan can wait; work goes to the console
translator (CPU_REDESIGN.md). What a pack would still buy is the seconds
that make many blocks at about 1.9 ms each. An input worth remembering if
this is picked up: code/data logs from standard debugging emulators
(bsnes-plus usage maps, BizHawk's Code/Data Logger) carry the instruction
starts and register widths the cfg files are written by hand to give.

Status (2026-12-13): still deferred; none of P1-P5 is built. The console
translator (`JIT816=1`) is the default build since 2026-12-04, with a
384 KB buffer and the multiplicative hash (both defaults since
2026-12-01). A different host-side route, lifting 65816 code to an IR and
emitting C at recompile time (Tier 1, `TIER1=1`), was later built on the
`hle-draft` branch; see docs/n64/TIER1_C.md there.

## 1. What exists

Two ways a game's 65816 code becomes N64 code today.

**Ahead of time, through C (Super Mario World).**
`recompiler-rs` analyses the ROM from roots (vectors, host exports,
coverage profiles, the game's cfg files) to a fixed point over nodes
`(pc, M, X)` and writes a manifest; `recompiler/v2` emits one C function a
routine and width variant; GCC compiles each body `-Os` into a module of
its own; `pack_code_cache.py` packs them into `rom:/cc.pack`; the console
loads a module on first call (one DMA, relocations, 0.73 ms on average)
and evicts by least recent use inside a 1.5 MB budget.

- Super Mario World: 3,432 routines compiled, 4,836 left to the
  interpreter, 7.16 MB of modules.
- 19.6 MIPS words a guest instruction as built, 12 to 17 executed; a third
  of the calls it makes are cycle accounting.
- Working set a frame: 344 KB median, 676 KB at worst in real play.
- Modules evict each other in the instruction cache about 6,300 times a
  frame; compiled C is 17.8 ms of Super Mario World's CPU phase, and the
  per-access helpers it calls (`cpu_read8`, `cpu_write8`, the block-entry
  charge, the watchdog and deadline tests) are another 15% of samples.

**On the console (Joe & Mac 2, Pitfall).** `jit816.inc` translates a block
on its second visit: up to 32 instructions, about 21 words each, into a
192 KB buffer. Those games have only seed cfg files (52 and 364 routines),
so nearly everything they run is translated on the console.

So the two paths produce code of about the same size, by different
generators, with different run-time conventions, and the redesign in
CPU_REDESIGN.md only reaches one of them.

## 2. What pre-translation is, and is not

**Is:** a third back end for the recompiler. From the same manifest it
emits blocks in the run-time translator's own format, on the host, into a
pack the console loads into the translator's block cache. One execution
model for every game: chained blocks, one timeline, the interpreter as the
fallback, the console translator for whatever the host did not cover.

**Is not, by itself, smaller code.** The translator's 21 words an
instruction is no better than GCC's 19.6. The gains have to come from:

1. **One convention.** Chaining, block-level time and translate-time
   register accesses (CPU_REDESIGN steps 1 to 3) apply to pre-translated
   blocks unchanged. Compiled C cannot be chained into: every call into a
   C body is an exit to C and a frame.
2. **Layout.** Modules land wherever the allocator puts them. A pack is
   laid out by us: hot paths contiguous across routine boundaries, in the
   order a profile says they run, at chosen cache positions.
3. **What the host knows that the console does not.** Whole routines
   instead of 32-instruction pieces; which flags are dead across blocks;
   widths and (often) the direct page as constants; which loops are waits;
   every link target that is in the manifest.
4. **No translation at run time** for covered code: no second-visit rule,
   no making a block at five times the cost of interpreting it once.

If the redesign's density step does not bring words per instruction down,
pre-translation moves the working-set problem and does not solve it. That
is the main risk of this plan and the reason step P0 comes first.

## 3. One code generator, two places

The console translator's emitter is plain C that writes MIPS words into a
buffer; the only position-dependent word in a block is its table address.
The plan is to compile that same emitter for the host and drive it from
the manifest. Not a second generator in Python or Rust.

- The torture test already proves the emitter against the interpreter;
  host-emitted blocks are the same bytes, so the proof carries over.
- A check build on the console can translate a key itself and compare the
  words with the pack's (`PRETRANS_CHECK`): any difference is a bug in the
  host driver, found on the first frame.
- Improvements to the emitter (density, lazy flags) reach both.

What the host driver adds on top is inputs the console does not have:
block boundaries from the analysis, liveness, known links.

## 4. Steps

### P0. Is it worth it? Run Super Mario World with no compiled C

Build Super Mario World as the other two are built (`ROMPAGING=1`,
`JIT816=1`, no `CODECACHE`), so everything it runs is translated on the
console. Measure frame time, translated instructions, buffer use,
collections, and the same miss profile.

- If it is close to the compiled-C build already, pre-translation is
  mainly about layout and start-up cost, and the redesign's steps decide
  the rest.
- If it is far worse, find out why (buffer too small for 344 KB a frame is
  the likely first answer) before designing a pack around it.

This is one build and one run. *Stop if:* translated code cannot hold
Super Mario World's working set in any buffer we can afford; then the
question becomes density first, and this plan waits for CPU_REDESIGN step
6.

### P1. The emitter on the host

- Build `jit816.inc`'s translate path as a host tool (the profile host in
  `n64/profile` already builds the whole runtime natively).
- Input: ROM, manifest nodes. Output: for each node, the block's words,
  its instruction table and its key.
- Keys: the run-time key is `pc`, the M and X widths, and whether the
  direct page's low byte is zero. Emit the variants the manifest and the
  coverage profiles say occur; the console translator covers the rest.

*Proved by:* word-for-word equality with blocks dumped from a console run
of the same ROM, for every key the run made.

### P2. The pack and the loader

- Format: an index sorted by key (as the routine table is today), then
  clusters of blocks. A cluster is position-independent inside (relative
  links), with one fix-up for the table address.
- Loading a block at a time costs a DMA each (0.73 ms a module today), so
  the unit of loading is a cluster of a few KB chosen so that blocks that
  run together arrive together.
- The block cache gains a "from the pack" source beside "made here";
  collection treats both alike; a pack block evicted is reloaded, not
  re-translated.
- Budget: within today's `CODECACHE_BYTES`. Dedicated memory-budget work
  is deferred by owner direction; this step must not make memory worse and
  does not try to make it better.

*Proved by:* state hashes against the console-translated build of the
same game; `PRETRANS_CHECK` clean.

### P3. Layout from a profile

- The host profile build replays recorded input (the Super Mario World
  movie is already used this way) and logs block entries.
- From that: traces (blocks in the order they follow each other), clusters
  (traces that occur in the same frames), and a hot set kept resident.
- Cache positions: the pack's hot set is laid out against the engine's
  pinned functions with the same tools that place those
  (`icache_trg.py`, `icsim`), so generated code and engine code are placed
  by one model instead of two.
- Keep a held-out input, as the engine layout rule does: a layout trained
  on one movie and measured on another.

*Measured by:* misses a frame in run-time code and evictions between it
and the engine; frame time on the held-out input.

### P4. What only the host can do

Each is separate, optional, and checked against the plain host-emitted
block by hashes:

- **Routine-sized blocks:** boundaries from the control-flow graph, not
  from a 32-instruction limit or an 8 KB page.
- **Dead flags across blocks:** the analysis knows what the successors
  read. (This is the long-deferred dead-flag item, done once for both
  kinds of game.)
- **Links resolved in the pack:** a direct jump or call to a block in the
  same cluster is a branch from the start, no patching.
- **Waits recognised statically:** the shapes of CPU_REDESIGN step 5,
  marked in the manifest, so the console need not detect them.
- **Register accesses by class:** the HARDWARE_MAP table as data, shared
  with the console translator.

### P5. Retire compiled C where the pack wins

Per game, when the pack build is exact and not slower: make it the
default and leave `CODECACHE=1` as an option. Compiled C stays in the tree
while any game is better with it. Host exports (routines the host calls by
name) need an entry path that does not assume a C function; list them in
P0.

### P0 so far (2026-12-01): not yet, and three separate reasons

Seed build of Super Mario World (`auto_vectors`, `tier_down_stubs`,
`ROMPAGING=1`, `JIT816=1`; the recompiler still finds 358 routines from
the vectors, about Pitfall's 364), DMABULK=1, ares, frames 900-1560:

| | total | CPU phase |
|---|---|---|
| compiled C, `CODECACHE=1` | 46.2 ms | 36.5 |
| seed build, 192 KB translation buffer | 112.8 ms | 102.4 |
| seed build, 768 KB (`-DSNESRECOMP_JIT_CODE_KB=768`) | 126.7 ms | 116.3 |

(The two seed builds are within each other's noise: single seconds range
from 52 to 203 ms.)

1. **The 192 KB buffer thrashes**: 135 collections over the run and still
   climbing, about 4,000 instructions a frame interpreted by the lean loop
   because nothing is made for 100,000 steps after a collection that frees
   little. At 768 KB: 13 collections, almost nothing interpreted, the lean
   loop 52 -> 12.5 ms a frame. Understood; the frame time did not follow.
2. **Making a block costs about 1.9 ms** (`[jit816-make]`, added to
   `N64_JIT_REPORT`): 6,308 blocks in 2,280 frames, 11.8 s, 5.2 ms a frame
   on average and 22-30 ms a frame in the seconds that make 700 of them.
   The attract demo never stops reaching new code (about 53,000
   instructions translated by the end). This is the cost a pack removes.
3. **Running the blocks is slow**: about 74 ms a frame in translated
   blocks for some 20,000 instructions, about 3.7 us an instruction, over
   ten times Joe & Mac 2's. Cause not found yet (a sampling profile of
   this build is the next step). Until it is, the pack has nothing to
   stand on for this game.

### P0, the answer (2026-12-01, later): yes, once the lookup is fixed

A sampling profile of the seed build: `jit_find` 57.7% of the CPU phase's
samples. The entry table holds one entry a translated instruction, hashed
so that consecutive instructions take consecutive slots, with linear
probing; this game fills it, and a lookup that misses walks the run. Reason
3 above was this, not the blocks. `SNESRECOMP_JIT_HASH_MUL=1` (a
multiplicative hash) and `SNESRECOMP_JIT_ENTRIES` (commit 37288fc):

| Super Mario World, frames 900-1560 | total | CPU phase |
|---|---|---|
| compiled C, `CODECACHE=1` | 46.2 ms | 36.5 |
| seed, old hash, 192 KB, 4,096 entries | 112.8 | 102.4 |
| seed, new hash, 192 KB, 4,096 entries | 84.4 | 74.1 |
| seed, new hash, 384 KB, 8,192 entries | 58.1 | 47.9 |
| seed, new hash, 768 KB, 16,384 entries | **47.7** | 37.6 |

(768 KB with 32,768 entries hung before the first frame; about 1 MB more
static memory than the default, not looked into.)

So the console translator as it is, with room and a working lookup, runs
Super Mario World at the compiled-C build's speed, before chaining or any
other redesign step. What is left between them is the seconds that make
many blocks (single seconds of 106 and 124 ms against 40-50 around them):
the 1.9 ms a block that a pack removes. The pack plan stands, and its
case is now start-up and bursts, with the steady state already level.

Not checked: that this build is exact against the interpreter for this
game (the torture test covers the translator, not this run), and the same
hash on Joe & Mac 2 and Pitfall, which decides the default. (The hash
became the default the same day, commit 64ca1e6.)

## 5. What the cfg files become

Unchanged as inputs. The manifest's node states map across:

| Analysis says | Compiled-C path | Pack path |
|---|---|---|
| eligible and emitted | a C function, a module | blocks in the pack |
| interpreter only (`force_lle`, unresolved) | interpreter | console translator on second visit, interpreter otherwise |
| recovered jump table | a C `switch` | a lookup in generated code to pack blocks |
| RAM routine under a hash guard | compiled, guarded | stays guarded; RAM code is not translated today |

A game with only seed cfg files (Joe & Mac 2, Pitfall) gains coverage the
cheap way: the console translator already knows what ran. A coverage
capture of translated keys, fed back as roots, is the pack's input for
those games without anyone writing cfg lines.

## 6. Order against the redesign

P0 now: it is cheap and it tells us how far apart the two paths are.
P1 and P2 after CPU_REDESIGN step 1, so the pack is designed for chained
blocks from the start. P3 with or after step 6 (they share the layout
model). P4 piece by piece. P5 last.

## 7. Open questions

- **Variants.** Width variants are known; the direct-page bit is a
  run-time fact. How many keys per routine a real game uses decides pack
  size. P0 counts them.
- **Decimal mode, emulation mode, code in RAM** are refused or interpreted
  by the translator today and stay so.
- **Host exports and bounces.** The frame driver calls routines by name
  and compiled bodies return through C. The pack path needs these as
  entries into the dispatcher; the list is small but each is a contract.
- **Start-up.** A pack removes translation hitches; it adds cluster loads.
  Pitfall's first minute and Super Mario World's first frames are the
  cases to time.
- **Everything measured so far is ares.** The pack's layout gains depend
  on miss counts we have not measured on hardware.
