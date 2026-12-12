# What the CPU does for audio and video (HLE draft)

A map to come back to when the work gets lost in detail. It lists every
audio and video job the VR4300 does in the HLE draft (`HLEDRAFT=1`), the
nearest N64 hardware for it, and whether it has to stay on the CPU.

Figures: ares, attract mode, profiling builds, microseconds a frame, at
5a29896 (2026-12-09). Item figures are Super Mario World. Not measured on
hardware. Update the figures and the "state" column as items move.

## The whole frame

| Step | Super Mario World | JM2 | Pitfall |
|---|---|---|---|
| Game run (65816 + SPC700 + device I/O) | ~26,500 | ~16,700 | ~27,700 |
| Green's stage | ~5,050 | ~3,400 | ~3,500 |
| Present | ~4,300 | ~5,000 | ~3,200 |

A 60 fps frame is 16,700. The game run alone exceeds it and is not split
into 65816, SPC700 and I/O in these builds: that split is an open
measurement. Moving all audio and video off the CPU does not reach 60 fps
by itself.

## Direction (owner, 2026-12-09)

Graphics and audio processing belong on the RCP (RSP, RDP, AI, VI). Doing
any of it on the CPU is the exception. Milestone: every entry of "Video:
leaves the CPU" below is off the CPU. Only then is it worth asking again
why there is no speed benefit. V12 (the fallback rows) is "CPU for now",
not for good.

### How the milestone is built: the RSP plans the frame

A new RSP overlay, the planner, gets one command a frame from Green. It
reads the frame description and writes a list of RSP queue commands into
RDRAM: the same scissors, fills, modes, palette loads, background and
sprite commands that `draw_rdp_band` issues from the CPU today. Green
queues that list behind the planner with the queue's own call command
(an `rspq` block whose contents the RSP wrote), so the queue then runs
what the RSP planned. Fixed mode sequences are ordinary blocks recorded
once at start, which the list calls.

A frame with anything the planner cannot do (a fallback row of V12) is
issued by the CPU as before, whole: the exception.

Stages, each checked by picture hashes against the software picture and
a planted error before the next starts:

| Stage | Moves | The CPU still hands over |
|---|---|---|
| S1 | V7, V8 and the rest of command issuing (the whole "RDP commands" figure, ~2,650) | The per-band line records (spans, order, layers, palettes) |
| S2 | V4, V11, and with them V2 | The sprite verdict per band |
| S3 | V5, V6 | Nothing but the frame description |

S3 needs an answer for a line whose sprites the RDP cannot order (the
verdict fails): the planner cannot fall back to CPU sprite planes in the
same frame. Open until S3.

## Video: stays on the CPU

| # | Job | Time | Why it stays | What can still shrink |
|---|---|---|---|---|
| V1 | Hand-over (`close_frame`): walk the field, replay the write journal and HDMA, record bands, copy changed VRAM and the sprite table | ~2,500 | The journal and HDMA read game state and bus memory | The VRAM copy (a pointer swap instead); why SMW costs 2.5 ms and the others under 1 ms is not known |
| V3 | Sprite-limit flags, once a band (`ppu_closedSpriteFlags`) | ~330 | The game can read them ($213E): game state | Small already |
| V13 | Frame buffer get, mode setup, RDP sync, show | ~325 + waits | libdragon calls to the VI and RDP | The waiting is not work |
| V12 | Fallback rows: mode 7, mosaic, offset-per-tile, 8-bit layers, two-screen colour math, sprite planes | 0 in these runs | CPU pixel loops today | Stays for now. Later candidates: mode 7 as RDP triangles or RSP sampling; colour math on the RDP blender |

## Video: leaves the CPU

Target: Green queues one command a frame and the RSP walks the bands of
the frame description itself.

| # | Job | Time | Goes to | State |
|---|---|---|---|---|
| V2 | Load each band's registers and palette into the Ppu object for the builder (`ppu_closedBand`) | ~620 | Nowhere: it only feeds the CPU builder | Goes when V4-V8 go |
| V4 | The line built in full per band: window spans, layer list, palette choice (`n64_ppu_build_line`) | ~380 | RSP; RDP scissor for windows | On the CPU |
| V5 | Sprite table decode and line masks (`obj_lines_build`, `obj_strips_build`) | ~330 | RSP | Strips: RSP with `OBJRSP=1` (opt-in). Masks: CPU |
| V6 | Sprite verdict: can the RDP draw a line's sprites (`obj_mask_scene`) | ~280 | RSP | On the CPU. Depends on V12: the verdict picks the CPU sprite-plane fallback, so either the RSP reports it back or that fallback moves too |
| V7 | Background commands, one per layer, band and 32 rows (`scene_draw_bg`) | ~1,040 | RSP + RDP textured rectangles | Rectangles: RSP. Issuing: CPU |
| V8 | Sprite commands and records (`scene_draw_obj`) | ~330 | RSP + RDP | As V7 |
| V11 | Colour-math, fixed-colour and clipped palettes (`n64_ppu_scene_tlut`) | in V4 | RSP; RDP blender for true blending | On the CPU |

About 3,000 a frame in total.

## Video: already off the CPU

| # | Job | Where |
|---|---|---|
| V9 | Tile conversion, SNES bitplanes to N64 texels | RSP (`rsp_tile`) |
| V10 | Plain palettes with brightness | RSP (`TileCmd_Tlut`) |

## Audio

| # | Job | Time | Nearest N64 hardware | Must it be on the CPU? |
|---|---|---|---|---|
| A1 | SPC700 program (the game's sound driver), translated, run for the frame's share | in the game run, not split | None: a general program | Yes. The RSP has 4 KB of data memory, the driver needs 64 KB. It can go to the second thread, not off the CPU |
| A2 | Port exchange between the 65816 and the SPC700 | in the game run | None | Yes: game logic |
| A3 | S-DSP: sample decode, envelopes, pitch, mixing, echo | not measured | RSP vector unit | No. An RSP overlay exists (`n64/rspdsp`); how the draft queues it (the frame order's step 4) is not reviewed |
| A4 | Audio pump: finished samples to the audio interface | ~930 | AI (DAC fed by DMA from RDRAM) | Mostly no. Why it costs 930 is not looked at |

## The game run: what emulation remains (2026-12-09)

PC samples (`PROFILE=1`, 1 ms timer, game-run phase only), HLE draft at
66cfa61, ares, 120 frames each: SMW frames 400-520, JM2 400-520, Pitfall
1000-1120 (its loading scene, 100 ms a frame, is earlier). Shares of the
samples, scaled to the profiling build's run time (SMW 30.0, JM2 16.0,
Pitfall 21.8 ms a frame). `val/split.py` in the session scratchpad did the
grouping by function name; regroup if names change.

| # | Part | SMW | JM2 | Pitfall | What it is | Emulation? |
|---|---|---|---|---|---|---|
| G1 | 65816 game code, translated | 6.2 | 3.0 | 4.2 | The game's own instructions | The work itself, but each instruction still computes all flags, keeps A/X/Y in FPU registers, handles 8/16-bit modes, counts steps and writes for the wait detector |
| G2 | Between translated blocks: lean loop, block lookup (`jit_find`), event checks | 7.3 | 1.5 | 3.6 | Blocks are short (forward only, one page, end at every backward branch, call, return); each end comes back here | Yes: pure runtime overhead |
| G3 | 65816 interpreter | 2.2 | 0.5 | 1.2 | Instructions not translated: interrupt handlers (the draft interprets them), code after calls and returns, indirect jumps | Yes |
| G4 | Bus: SNES memory map and register functions, DMA | 4.0 | 1.5 | 2.7 | Every access outside plain RAM and ROM is a C call through the SNES map; DMA runs byte by byte | Partly: the register writes are the game's commands, the map lookup and byte-by-byte DMA are emulation |
| G5 | Beam and clock | 0.4 | 0.2 | 0.3 | Device time by rule | Mostly gone already |
| G6 | 65816-SPC700 port exchange | 0.3 | 0.8 | 1.2 | Each port access runs the SPC700 until it answers | Yes: the mechanism of the draft's sound order |
| G7 | SPC700 game code, translated | 2.5 | 3.7 | 3.0 | The sound driver's instructions | The work itself, but run instruction by instruction in emulated form (18 MIPS words an SPC instruction) |
| G8 | SPC700 interpreter and runtime | 2.3 | 2.0 | 1.9 | Untranslated SPC code, timers, the translator's helpers | Yes |
| G9 | S-DSP work on the CPU (`dsp_fe_run`, envelopes, voices) | 3.0 | 1.4 | 1.2 | The front end that tracks voices for the RSP S-DSP | Audio processing: belongs on the RCP |
| | memcpy, memset, cache operations | 0.9 | 0.6 | 0.6 | | |
| | Other | 1.0 | 0.7 | 1.9 | Pitfall: the translator making new blocks (1.6%) | |

What can go entirely (2026-12-09):

- **G2: almost all.** Linked blocks and loops inside blocks go straight
  from translated code to translated code. What stays: a short inline
  lookup for indirect jumps (jump tables, `JMP (a,X)`, computed returns),
  and one check at loop heads for the frame end and the game's waits.
- **G3: all of it for code in ROM.** It runs only for code the translator
  does not take (interrupt handlers in the draft, code after calls and
  returns, some addressing forms). Code run from RAM and self-modifying
  code need translating on the fly instead. The interpreter stays as the
  build-time reference (HLE policy), not on the running path.
- **G8: shrinks, does not go.** Interpreted SPC700 instructions (1-2% of
  the run) go; the run loop, linking and validity checks (2-3%) mostly go;
  the driver's accesses to the S-DSP and ports (1-2%) are its real
  commands and stay; timers and the S-DSP timing points (2-3%) partly. G8
  goes entirely only if the driver stops running as SPC700 code (a C
  driver per sound driver: title-specific, an owner decision).

Emulation that is not the game's own work (G2, G3, G4's map part, G6,
G8, G9): about 19 ms of SMW's 30, 8 of JM2's 16, 12 of Pitfall's 22.

## Plan for G1-G3 (owner: tackle G1 through G3, 2026-12-09)

Where things stand: the 65816 translator (`runner/src/snes/jit816.inc`)
makes short blocks (forward only, one 8 KB page, ending at every backward
branch, call, return and indirect jump). Every block end returns to the
lean loop (`bridge_lean_run`), which settles events, runs the wait
detector, finds the next block (`jit_find`) and interprets what has no
block. That design came from keeping the exact build's clock; the draft
removed the clock but kept the shape. Earlier notes on the same levers:
`docs/n64/TODO.md`, "65816 JIT" items 2, 3, 6, 7 and "The loop between
blocks".

**Stage A: G2, blocks run into each other.**
- A1. Linking: a block's exit to a fixed ROM target jumps straight to that
  target's block when it exists (a patchable stub, as the SPC translator's
  `dbt_link`); the collector unlinks what it moves or drops.
- A2. Loops: a backward branch links like any other exit. The wait
  detector moves to the loop head: a loop is classed when translated (does
  it only read and compare, or does it store?) and only a waiting loop
  goes back to C; the others carry a lap countdown so the frame can still
  end.
- A3. Calls and returns: JSR/JSL link to the callee; RTS/RTL and indirect
  jumps use a small inline cache of (address, widths) to block, falling
  back to C on a miss.
- A4. What C does after every bus function in a block
  (`bridge_jit_event_update`, the clock hand-over) is cut to what the
  draft still needs.

**Stage B: G3, nothing interpreted in steady state.**
- B1. Count what is still interpreted per game (`N64_JIT_EXITS`,
  `[lean-interp-op]`) and why.
- B2. Interrupt handlers run translated; the handler time the draft needs
  comes from the instruction count translated code already keeps.
- B3. The opcodes left (JSR (a,X), JMP (a), JMP (a,X), JML [a], BRL, PER,
  PEI, PEA, MVN/MVP, RTI), code after calls and returns, and an
  instruction across a page boundary; translate on the first visit if
  measuring says so.
- B4. Code run from RAM, only if a game runs some every frame: translated,
  with the block dropped when its RAM is written (as the SPC translator
  does for sound RAM).

**Stage C: G1, the game's own instructions leaner.**
- C1. Drop the per-instruction bookkeeping the draft no longer needs once
  waits are classed at loop heads (step count, write count).
- C2. Flags computed only where something can read them before they are
  overwritten (inside a block, and at its exits).
- C3. A, X, Y and P in ordinary registers across linked blocks, written
  back only at C calls and exits to C.
- C4. Measure MIPS words a guest instruction and instruction-cache misses
  after each step (the cache is a third of the time in the old profiles).

**How each step is checked.**
- The differential torture ROM (`n64/tools/jit816_torture.sh`,
  translator against interpreter) on several seeds.
- Per-frame game RAM, sound RAM and S-DSP hashes on the three games equal
  to the draft before the step. Where a step changes when the game parks
  (A2), frame alignment against the draft instead, and say so.
- A planted error per step that the checks must catch.
- Game-run time over matching frame windows, and the PC-sample split
  (G1-G3 rows) again after each stage.
- The interpreter stays as the build-time reference (`JIT816=0`, HLE
  policy). Each stage opt-in until checked and measured, then default.

## Stage A results so far (2026-12-10)

What was already there: A1 and A2 exist in a first form and have been on by
default since 2026-12-01 (`JITCHAIN`, `JITBACK`): a block's forward exit,
and a backward one under the lean loop's progress rule, looks the next block
up in a 256-slot table and jumps to it. No patched links; the table lookup
is in the exit code.

What was not: calls, jumps and returns never reached that code -- every
JSR, JSL, JMP, JML, RTS and RTL went back to the lean loop.

| Step | What | Checks | Run time a frame (matching windows) |
|---|---|---|---|
| A3 `JITXFER` | calls, jumps, returns leave through the chaining code, with the lean loop's forward rule | torture seeds 1-3 and 4 with I/O pass; SMW 484, JM2 935, Pitfall 732 frames equal (game RAM, sound RAM, S-DSP output, pictures); planted error 21 fails torture and SMW | SMW -132 us, JM2 -329, Pitfall -893 |
| A4 `JITMEMO` | the event time worked out again only when its inputs change | check build: 0 differences in 1.9 million memo answers (three games, torture); planted error 22: 1.1 million differences in SMW; games equal | on top: SMW -319, JM2 -69, Pitfall -397 |
| A3b `JITXSH` | a call or return is a jal to a shared routine plus its constants, where it was about forty words inline | SMW 484, JM2 935, Pitfall 920 frames equal; the I/O torture ROM in the draft (seed 4, 2,274 frames) equal to the draft without it; planted error 23 stops SMW at its first frame | SMW -1,172 us, JM2 -90, Pitfall -120 |
| A1b `JITCHASH` | the chain table's slot from the address folded | three games equal; torture seed 3 | SMW -149, JM2 0, Pitfall -65 |

All four are on by default in the HLE draft (other builds not timed: 0
there). The plain torture ROM never reaches a frame in the draft (it does
not answer the sound handshake the draft runs by); its I/O form does, and
for draft-only changes it is run translator against translator
(`REF_FLAGS="JIT816=1 HLEDRAFT=1"`).

Rejected: a 1024-slot chain table (fewer misses, but SMW +1,472 us: the
table is twice the 8 KB data cache).

A1c `JITCSLOTS=512` (2026-12-11, on in the draft): at 256 slots SMW's
chained exits found no entry for the next block about half the time
(24,702 misses against 22,486 blocks entered per report, all through the
lean loop); at 512 slots, 8 KB, about 30%. 65816 time, matching windows:
SMW -4.9%, JM2 -2.6%, Pitfall -5.4% (whole run -2.7, -1.6, -2.5%; 1024
slots again slower for SMW, +11.7%). Game RAM, sound RAM, S-DSP output and
pictures equal on SMW 436, JM2 674, Pitfall 599 frames, with and without
`JITLIFT=4` (since removed); JM2 and Pitfall step counts equal. SMW runs 86 fewer 65816
instructions a frame from frame 156 on: a wait loop whose blocks now chain
is seen as a wait a few laps sooner, laps that cost no clock in the draft.
Torture (I/O form) against the draft at 256 slots: seeds 15 and 16 pass.

What the PC-sample split says after A3 and A4 (G2, between blocks): SMW 7.4
ms (was 7.3), JM2 1.1 (1.5), Pitfall 2.6 (3.6). SMW did not move, and the
reason is not the loop's shape:

- SMW's translated code does not fit. A 512 KB buffer (a diagnostic, not a
  proposal: memory-budget work is deferred) takes 2.46 ms a frame off SMW
  and nothing off the other two. With 384 KB the ring is found full of
  code in use and holds (no block is made for 100,000 instructions): 9,704
  block entries in 60 frames declined for that, which is most of what SMW
  interprets. Blocks are also dropped and made again, about one a frame,
  each costing about 0.85 ms (0.4 translating, 0.5 finding room, the worst
  single search 6 ms).
- Translated code is large: 14.7 MIPS words a 65816 instruction in SMW. Of
  235,000 words, calls, jumps and returns took 49,700 (each inlined three
  byte pushes, the call record and the exit), branches 32,400, the work
  itself 106,000. With `JITXSH` the transfers are 14,100 and the whole
  about 189,000; the ring went round 22 times in the run instead of 37,
  and entries declined for a held buffer fell from 9,704 to 7,780 per 60
  frames -- still the largest cause of what SMW interprets.
- The chain table misses about half the time once calls and returns use
  it (SMW: 27,279 chained, 27,671 not found, per 60 frames): it is indexed
  by the address's low byte, so blocks 256 bytes apart put each other out.
- Pitfall: 3,199 entries per 60 frames at `JSR (a,X)`, which is not translated
  (Stage B3).

## Stage B and C results so far (2026-12-10)

What the interpreter still ran, by guest cycles in 60-frame reports
(`N64_INTERP_REPORT`): in Pitfall a quarter was `JSR (a,X)` (three call
sites) and a sixth an interrupt handler's wait for H-blank (`LDA $4212`,
`BIT`, `BEQ`, run with its clocks, as the draft runs handlers); in SMW the
largest single instruction was `JML [a]`. Both games' main loops also spin
on a RAM flag until the next frame, which the wait detector ends.

| Step | What | Checks | Run time a frame (matching windows) |
|---|---|---|---|
| C `JITBLEAN` | a branch forward inside its block, or out of it, is the flag's test and one MIPS branch with the step count in its delay slot (the draft has no clock to test there); loops keep their lap test | SMW 484, JM2 935, Pitfall 920 frames equal; I/O torture seed 4 (1,860 frames) equal to the draft without it; planted error 24 (a forward branch an instruction late) stops SMW at frame 1 and the torture ROM before its first frame | SMW -1,684 us, JM2 -130, Pitfall -87; SMW's branch code 33,000 words to 17,600 |
| B3 `JITIND` | `JSR (a,X)`, `JMP (a)`, `JMP (a,X)`, `JML [a]` translated: the target read ahead as the lean loop reads it; one that is not ROM, or has a compiled body, leaves the block before the instruction, as before | three games equal; torture with a new `--ind` form (indirect jumps and calls through ROM tables and through pointers written to RAM) with I/O, seeds 4 (3,116 frames) and 2 (3,324), equal to the draft without it; planted error 25 (each target a byte late) changes RAM from frame 0 in Pitfall and frame 2 in SMW and fails the torture ROM | SMW -135, JM2 -170, Pitfall -954; entries declined as untranslatable per 60 frames: SMW 464 to 0, Pitfall 1,800 to 60 |
| C `JITCCONT` | a block goes on past `JSR` and `JSL` with what the call returns to (each instruction has its own entry, which the return reaches through the chaining code); not after a call to a routine with inline arguments | three games equal; torture seed 4 with I/O (2,946 frames) and seed 2 in the `--ind` form with I/O (3,440) equal to the draft without it; planted error 27 (carry cleared where a call returns to) changes RAM from frame 270 in SMW and frame 0 in Pitfall and fails the torture ROM. (A first plant, a misaligned scan after the call, was not caught -- and could not be: a return looks its address up, finds no entry at a misaligned one, and has a block made there.) | on top of the two above: SMW -480 us, JM2 -284, Pitfall -224; block tails in SMW 23,300 words to 18,500 for more code made |

All three are on by default in the draft. The first two together: the
three games equal, and SMW -1,377 us, JM2 -240, Pitfall -1,017 a frame
against the defaults before them.

The PC-sample split with the first two (ms a frame, SMW / JM2 / Pitfall;
before Stage B and C in brackets): translated game code 6.6 / 2.9 / 3.3
(7.5 / 3.0 / 3.9), interpreter 1.4 / 0.5 / 1.0 (1.8 / 0.6 / 1.4), between
blocks 6.0 / 1.2 / 1.9 (6.7 / 1.2 / 2.3). SMW's time between blocks is the
lean loop (3 ms) and lookups, spread thin: the blocks it is asked for are
often declined because the buffer is held full, which is the capacity
question above, not the loop's shape.

Rejected (A5): the ring's use marks as a bitmap over the buffer, so that
finding room tests a few words instead of looking up every passed block's
entries. Slower in all three (SMW +353 us, JM2 +119, Pitfall +271): the
mark costs something on every block entry and the search was not where the
time went at these defaults. Its planted error (marks never seen) was
visible in the ring's counts, but the real form also kept slightly more
blocks than the reference (a block translated again elsewhere left its old
copy's mark behind).

Not taken: running interrupt handlers translated (B2). The draft charges a
handler's instructions to the clock so that it reaches the line it wants;
translated code keeps no time in the draft, so this means compiling the
timed form of every instruction into the draft as well. What it would save
is the H-blank wait above, about a sixth of Pitfall's interpreted cycles
and less elsewhere -- not worth a second form of the translator.

**512 KB in the draft, tried again at the new defaults and not taken
(2026-12-10).** SMW 26,338 -> 24,914 µs a frame, Joe & Mac 2 level,
Pitfall 16,101 -> 16,336 (+235, the same on a repeat run), all three
equal in state. SMW starts with 568 KB of memory left. Pitfall's loss is
steady at +200-250 µs from about frame 1020 and absent before. The
cache-profiling ares (`n64/profile/ares-icache-profiler.patch`, window
`-DN64_DCPROF=<frame>`) over 60 frames: at frame 800, instruction-cache
misses 912,403 (384 KB) and 902,842 (512 KB); at frame 1100, 740,143 and
772,713 (+32,570, about 540 a frame, which at about 40 cycles a miss is
the 235 µs). Data-cache misses are level in both windows. The extra misses
are in the translated code (112,522 -> 143,062), and the misses from one
translated line pushing out another double (30,718 -> 60,976). Most of
that is two hot blocks of about 700 bytes made exactly 19 x 16 KB apart:
their twelve lines share cache sets and evict each other about 2,000
times each. It is placement by chance, not more work: the larger buffer
keeps blocks where they were first made, and these two happened to
collide. Any buffer size can produce such a pair. What would help every
size is placement that knows which blocks run together (a chained pair
kept off each other's sets), the layout item already open; the 512 KB
default waits for that.

## Open measurements

- The game run split into 65816, SPC700 and device I/O.
- Why SMW's hand-over is 2.5 ms.
- Why the audio pump is 930.
- Everything on hardware (EverDrive).
