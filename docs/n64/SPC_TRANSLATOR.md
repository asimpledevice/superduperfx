# SPC700 translator (n64/src/spc_dbt.c, `SPCDBT=1`)

Runs the SPC700 sound driver as MIPS code generated at run time, exactly:
the state hashes (WRAM, ARAM, S-DSP output) match the interpreter's.

Status (2026-12-31): **removed** (owner decision). What the sound driver's
interpreter hands over runs on the SPC700's interpreter (then `spc.c`; since 2027-01-01 `apu_spc.inc` and `spc_int.c`). The last commit
with the translator is `385aa17`. What it did for the default build, and what its
going cost and saved: [TODO.md](TODO.md), "The audit after the interpreter". The rest of
this file is history.

Status (2026-12-30): the sound driver runs on an interpreter of its own now
(`SPCDRV=1`; [SPC_DRIVER_HLE.md](SPC_DRIVER_HLE.md)). This translator was still in the
default build for what runs outside it (the boot, a driver's start-up, long
transfers); with `SPCDRV=0` it runs everything.

Status (2026-12-13): on by default since 2026-12-04 (`SPCDBT ?= 1`, owner
decision; `SPCDBT=0` is the reference, the SPC interpreter), with CPU port
reads inline (`SPCPORT ?= 1`). No EverDrive run is recorded. Later steps
(8b/8c, 9, 10, 11) are in [CPU_REDESIGN.md](CPU_REDESIGN.md).

## Where it stands (2026-11-18, SMW attract, ares)

**SPC catch-up time per frame** (`APUTIME=1`, frames 360-1000, builds run
side by side):

| Build | SPC time | Run phase |
|---|---|---|
| Interpreter (B wait skip + A run loop) | 35.5 ms | 76.8 ms |
| Translator, end of steps 1-5 + wait loops | 27.6 ms | 72.1 ms |
| + epoch follows P (6a), dp,dp / dp,#imm (7), exactness fixes | **25.7 ms** | 75.0 ms |

(Frames 360-1650 for the earlier rows: 32.75 / 24.73 / 24.25 ms; the
window matters because the attract demo's music changes.)

The run phase alone is not a reliable measure between translator builds:
builds with identical SPC behaviour moved by up to 4 ms (65.3 vs 69.0 ms)
because the I-cache layout (trained without the translator) no longer
matches the code. The history, by run phase (frames 360-2700, one build
each, so read with that in mind): interpreter 76.1 ms; step 1 73.0;
steps 2-4 75.6; blocks only at targets 74.7; superblocks 68.7; full
store-range table ends the block 65.3.

- Exact: S-DSP output marks (a hash at every 65536 samples, independent
  of how far the SPC has run at a checkpoint) and WRAM/ARAM hashes match
  the interpreter.
- Interpreted SPC cycles: ~0.58M per 300 frames (~6%); the rest is
  translated or wait-skipped.
- Pitfall and Joe & Mac 2: S-DSP marks and states match the interpreter
  too (7 marks / 14 states, 24 marks / 28 states). No translation in steady state (0 blocks made per 60
  frames, no flushes).
- Lessons from the bugs found on the way: DIV used t8 (the budget) as a
  temporary; the shared routines were never written back to memory (it
  worked while later block flushes covered them); branches left the
  instruction length at 1, harmless until fall-through continued after
  them; a refused block made the interpreter step one instruction and
  every suffix of the block got translated (~450 blocks hot).
- An opt-in self-check (`EXTRA_CFLAGS=-DSPC_DBT_SELFCHECK`) checks that
  every run handles exactly the sample edges in its cycles.

## What other translators do (read for ideas only; all GPL)

- **gpSP** (ARM to MIPS, PSP): one host frame for the whole run (s-registers
  saved once, guest registers pinned, no per-block prologue); every direct
  exit is a countdown check (`bltzal` to a trampoline) plus a `j` patched to
  the target block, ~4 instructions; blocks continue through conditional
  branches, and branches back into the block are direct jumps; links die
  with a whole-cache flush; stores check a code tag in a shadow copy of RAM
  with the store in the delay slot.
- **beebjit** (6502 to x64): countdown checked per run of straight-line
  code (block entry and after each conditional branch) for the worst case;
  when it would go negative nothing in the run has executed, so the
  interpreter steps to the exact event; dead-flag and constant passes;
  collapses polling loops; per-instruction invalidation (more than we need:
  SMW had no code-store flushes).
- **sodium64** (SNES on N64): also an SPC700-to-MIPS translator, in
  assembly; registers pinned and written back only when changed, lazy N/Z,
  timers caught up lazily. But blocks never chain (back to the dispatcher
  after each block), and it trades accuracy for speed (SPC underclocked 2x,
  cycles approximated, no H flag, simplified S-DSP): not acceptable here.

## Plan

Each step: state hashes against the interpreter (SMW, then Pitfall and Joe
& Mac 2), ares timing against the same build without the translator, and
the chain-end counters. The I-cache layout retrain (scheduled separately)
makes later timings comparable.

1. *(done; the worklist half was reverted: it doubled the blocks)* **Stale epochs** (largest chain breaker). apu_dspSyncFor/Join bump the
   epoch on every call; bump only when they clear marks that were set.
   **Untranslated targets**: translate a block's direct targets when it is
   translated (gpSP's worklist), so chains do not stop at first visits.
2. *(done)* **One frame per run.** Save s0-s8 once when C enters translated code;
   blocks lose their prologue/epilogue; C helpers spill only what they
   clobber.
3. *(done)* **Patched direct links.** A direct exit becomes: epoch compare, cycle
   check, `j target` patched once the target exists; links reset on flush.
   Indirect exits (RET) keep the map lookup. Replaces the shared chain
   routine (~40 instructions per hop).
4. *(done)* **Countdown budget in a register** (cycles to the end of the run or the
   next queued CPU write), replacing the limit/used bookkeeping; sample
   edges keep their exact handling before stores, I/O and exits.
5. *(done)* **Superblocks.** Continue through conditional branches (the taken side
   is an inline exit); branches back into the block become direct jumps
   behind the budget check, so driver loops stay in one block. Needs edge
   timing from a running cycle register instead of static offsets.
6. *(6a done)* **Cheaper checks and flags.** The largest translator
   overhead in a profile was block validation, run every time the
   validity epoch moved, and SMW's driver toggles the direct page ~1800
   times per 60 frames. The epoch's bit 0 now follows P (so a block
   validated under one P is current again when P flips back), P changes
   count only when P changes, and a new sync mark moves the epoch only on
   a page some translated block reads: slow-path entries 17k -> 0 per 60
   frames, SPC time 24.25 -> 21.87 ms per frame.
   *Evaluated, not done:* one per-page "store needs care" byte (saves two
   instructions per store but needs hooks wherever the S-DSP's log or
   view-fresh marks change) and dead N/Z elimination (almost every
   instruction can leave the block, and N/Z must be right there). Both
   are small next to what remains (see 7).
7. *(mostly done)* **Coverage.** Done: OR/AND/EOR/CMP/ADC/SBC dp,dp and
   dp,#imm; a pc whose instruction is not covered marks the next one as a
   block start. [dp+X] and [dp]+Y are written (targets checked at run
   time: I/O and IPL ROM leave the block, sync-marked pages read through
   the runtime, stores to translated code lines leave the block, MOV's
   dummy read syncs like the interpreter's). They were opt-in while
   Pitfall diverged with them on; the cause was the IPL ROM range test
   (sltiu with 0xffc0, which the CPU sign-extends: it never fired, and
   Pitfall reads the ROM through a pointer). Fixed 2026-12-04, and the
   modes are always translated (docs/n64/CPU_REDESIGN.md, step 9).
   Computed I/O through the helpers (`SPC_DBT_DYN_IO=1`) was exact but
   neutral (21.01 vs 21.02 ms SPC time): off. Left: PSW push/pop,
   TCALL/PCALL, BRK/RETI, SETP/CLRP (blocks are kept per pc, not per
   direct page). What SMW still interprets (~0.5M cycles per 300 frames)
   is mostly its CPU handshake loop ($05A9-$05C0), which nothing made
   faster.
8. *(done except hardware)* **Validation and default.**
   - `SPCDBT_TEST=1`: an N64 test ROM (src/spc_dbt_test.c) runs random
     SPC programs (structured loops of random non-branch instructions with
     random operands, and fully random memory) on a translated and an
     interpreted APU and compares ARAM, ports, timers, registers and the
     S-DSP after every slice. It found the missing code-store check (see
     below) on its first full run.
     Result: 256 programs passed without the live S-DSP; with it (half
     the programs), 128 passed, then program 138 differs only in the echo
     buffer, and does so with both APUs interpreted too
     (`-DSPC_DBT_TEST_BOTH_INTERP`): a harness limit (two APUs share
     global S-DSP state), not the translator.
   - SMW, Pitfall, Joe & Mac 2: S-DSP output marks and WRAM/ARAM states
     match the interpreter (SMW 69 marks / 74 states, Pitfall 44 states,
     Joe & Mac 2 17 marks / 20 states). (Pitfall's own run is not reproducible between
     builds after ~frame 800, translator or not, so it compares against a
     no-translator run of the same source.)
   - Not done: EverDrive timing (the owner's hardware).
   - Default: stays off (`SPCDBT=0`) until it has run on the EverDrive:
     the translator writes code and maintains the caches itself, which
     ares checks but hardware has the last word on. (Default on since
     2026-12-04 by owner decision, before a hardware run; see
     CPU_REDESIGN.md, "Defaults from 2026-12-04".)

Bugs the test and the games found in this round:
- The interpreter's store path checked for translated code only in the
  audio-split build: in the translator's own configuration a store into
  translated code never dropped it (Pitfall uploads code as it plays).
- S-DSP echo writes can land on translated code (no SPC store to say so):
  a page with translated code that gets a sync mark (the S-DSP may write
  it) now drops the translations, and code on a sync-marked page is not
  translated.
- [dp+X] stores skipped the dummy read that syncs the S-DSP.
- Struct initializers broke when a field was added mid-struct.
- Test harness only: the two APUs share the RSP (each one's S-DSP batches
  are now joined before the other runs) and the validity epoch (the
  reference's P changes flipped the bit that follows the translated
  APU's P).

Options to weigh along the way (from the same projects):

- **Interpreter to the exact event** (beebjit): a budget check that fails
  before a run of code means nothing in it has executed, so the interpreter
  steps to the exact event; could replace part of the per-block edge
  handling in step 5.
- **Self-patching memory calls** (gpSP): an access whose region is not known
  at translation calls a patcher that rewrites the call to the right fast
  path (plain ARAM or the I/O page).
- **Constant propagation** (beebjit): known register and carry values within
  a block (ADC with C known 0 becomes an add; stores of known values).

Not adopted: sodium64's accuracy shortcuts; beebjit's fixed host slot per
guest byte (64 KB x 64 bytes would not fit) and per-instruction
invalidation (whole-cache flush is enough so far).

## I-cache layout retrain (2026-11-19)

`n64/icache_order.ld` was trained without the translator. Retrained from a
profile of the `SPCDBT=1` build (SMW attract, frames 400-520, 23,606
samples, 277 functions placed) and measured against the committed layout,
translator off and on, four builds side by side (frames 360-1650,
`APUTIME=1`):

| Layout | Translator | Run phase | SPC time |
|---|---|---|---|
| Committed | off | 74.0 ms | 32.51 ms |
| Committed | on | 71.0 ms | 21.81 ms |
| Retrained | off | 79.1 ms | 34.86 ms |
| Retrained | on | 72.5 ms | 21.58 ms |

Not adopted. The rule was: better SPC time and run phase with the
translator on, and no regression with it off. The retrained layout gains
0.23 ms of SPC time with the translator on but its run phase is 1.5 ms
longer, and with the translator off it is 5.1 ms slower.

The committed layout is itself out of date: with today's code 40 of its
529 placed functions no longer land at their planned addresses (the first
is `dma_doDma.part.0`; the function before it outgrew its gap), which the
build reports. The comparison above is therefore between a stale layout
and a fresh one trained on a single configuration, and the stale one still
wins. A retrain worth adopting should profile both configurations, and is
better done once the 65816 changes in progress have settled, since they
move which code is hot.

## Buffer use and code size (measured 2026-11-24, whole stack, ares)

`[spcdbt-flush]`, `[spcdbt-words]` and `[spcdbt-stubs]` (every 600 frames,
totals so far) say why translations were dropped and what translation emits.

| | Joe & Mac 2 | SMW | Pitfall |
|---|---|---|---|
| flushes: SPC reset / memory replaced | 2 | 2 | 2 |
| flushes: a store into translated code | 0 | 0 | 5 |
| flushes: no room, no block records, S-DSP page | 0 | 0 | 0 |
| blocks / SPC instructions translated | 270 / 2,292 | 278 / 1,924 | 837 / 6,328 (over its flushes) |
| words, main paths | 35,415 | 31,498 | 101,491 |
| words, cold paths (stubs) | 24,953 | 23,987 | 69,530 |
| words an instruction | 26.3 | 28.8 | 27.0 |
| of the 65,536-word buffer | 92% | 85% | at most a third at a flush |

- **No flush is for room**, so a collector (as the 65816 JIT's buffer has)
  would save nothing today. But one scene of Joe & Mac 2 fills 92% of the
  256 KB: a driver a little larger flushes for room, and then everything
  is made again.
- **Two fifths of the code is cold paths.** By kind, Joe & Mac 2: a store
  to a watched page 757 stubs of 18 words (13,626: 23% of all code); the
  sample edges before a point 1,177 of 6 (6,950); the front end before a
  store 644 of 4; leaving before an instruction 380 of 4. The store stub
  is the same code each time but for an address, a register and a cycle
  count: as one shared routine and a few words a site it would give back
  about a sixth of the buffer.
- The main paths are 15 words an instruction, the 13-word link stub of
  every exit included. Not yet read instruction by instruction, as the
  65816 JIT's were (54 -> 21 words there).
- Pitfall's five flushes are stores into its own code; each drops
  everything (about 22,000 words, 110 blocks), though the store touches
  one 32-byte line. Dropping only the blocks on that line needs their
  links undone, which nothing records yet.

Order this suggests: the shared store stub and the edge stub (size, no
change to what runs); then the main paths' audit; a smaller buffer after
that; a collector or per-line dropping only if a game shows the need.

**Stubs shared (2026-11-24).** The watched-store stub is one routine
(`s_wstore`; a site passes the address, the byte and the cycle offset: 6
words, was 18), and the edge and leave stubs put half of their constant in
the jump's delay slot (5 and 3 words, were 6 and 4). Nothing on a block's
main path changed. Words an instruction: Joe & Mac 2 26.3 -> 21.7 (76% of
the buffer, was 92%), SMW 28.8 -> 23.4 (69%, was 85%), Pitfall 27.0 ->
22.5. Exact on the three games and the translator's random test; frame
times as before (Joe & Mac 2 52.8 ms against 52.9, Pitfall 55.5 / 55.7,
SMW 89.8 / 89.1, its SPC bucket 22.6 against 21.8: within what two builds
of the same code differ by, but the store routine is two jumps longer than
the stub was, so look at it again if SMW's watched stores turn out hot).
Cold paths are now 29% of the code. Next: the main paths (15 words an
instruction), then the buffer's size.

**Main paths, read by what the words are for (2026-11-24).** `[spcdbt-main]`
counts them. Joe & Mac 2 before: 15.5 words an instruction on the main
path -- link stubs 18%, stores 19%, the edge test and budget at exits 10%,
edge tests before stores and I/O 8%, front-end tests 6%, Z and N 6%, the
segments' time tests 3%; the instructions' own work 30%, under 5 words
each. So the work was done on what surrounds the instructions:

- **An exit pays its budget first** (`exit_edges`): `addiu t8; subu; bltz;
  sw t8` in the delay slot, 4 words for 6, and the edge stub's offset is 0
  (one word less there, and a computed exit loses three more).
- **A store asks about the edges and the front end at once**
  (`fe_check`): one test of the two conditions and one stub (`s_edge_fe`:
  the edges if one is due, then the front end if it is behind -- the order
  the two tests had), 6 words and a 5-word stub for 7 and two stubs.
- **A store's watch test reads one bitmap under the audio split**: the
  batch host's "page is current" bitmap is never set there.
- **Links: 3 words an exit and 10 a block** for 13 an exit. The epoch and
  time checks moved from every link stub into the target block's linked
  entry, eight words before its code, which a stub's `jal` lands on; a
  failed check goes to `s_link` with `ra` still the stub's, so the stub is
  linked again when its target was retranslated. (The entry's `slti` is
  patched with the block's longest path before the caches are flushed:
  after, and the stale word ran -- ares models the instruction cache.)

Words an instruction, at the start of the audit -> after the stubs ->
now: Joe & Mac 2 26.3 -> 21.7 -> 17.8 (62% of the buffer, was 92%), SMW
28.8 -> 23.4 -> 19.0 (56%, was 85%), Pitfall 27.0 -> 22.5 -> 18.3. Exact on
the three games and the random test at each step. Frame times did not
move beyond what two builds differ by (SPC bucket, before the audit ->
now: Joe & Mac 2 17.1 -> 17.8 ms, SMW 21.8 -> 21.2, Pitfall 11.9 -> 11.4):
the gain is room, not time.

Left, by size (Joe & Mac 2, of 40,726 words): stores 5,021 (6.4 each: a
static store is load, mask, branch, nop, store); the watched-store stubs
4,542; link stubs and entries 4,249; edge and front-end tests 4,126; nops
3,305, most in the delay slots of those tests; Z and N 2,244 (two
registers, two moves). The buffer stays 256 KB for now: at 62% a smaller
one would bring back the room question it just lost.

## Where the sound time goes (PC samples, 2026-11-24, whole stack, ares)

`n64/profile/sound_split.py` splits a `PROFILE=1` log. 120 frames of play
each; ms a frame from the share of samples and the frame's time.

| | Pitfall | Joe & Mac 2 | SMW |
|---|---|---|---|
| sound, all of it on the CPU | 11.0 | 15.2 | 22.6 |
| translated SPC code | 3.9 | 5.7 | 6.7 |
| `dsp_fe_run` (the front end's tracker) | 0.5 | 0.4 | 6.3 |
| `apu_cpuWrite` + `apu_cpuRead` (the 65816's port accesses) | 1.3 | 2.1 | 1.0 |
| `apu_runCycles_native` | 0.6 | 0.6 | 1.5 |
| `spc_runOpcode` + `spc_read` (interpreted) | 0.6 | 0.2 | 1.5 |
| `spc_dbt_edge` + `spc_dbt_fe` (sample edges, front end calls) | 0.6 | 1.0 | 1.3 |
| `dsp_fe_write`, `dsp_write`, `apu_feRead`, `apu_feNow` | 0.7 | 1.6 | 1.4 |
| `spc_dbt_valid`, `_link`, `_run`, `_may_run` | 1.2 | 0.5 | 0.6 |
| `apu_native_waitSkip`, `apu_yellow_post`, timers, the rest | 1.6 | 3.1 | 2.3 |

- Translated code is the largest part everywhere, a third of the sound
  time, and it is slow for what it is: Joe & Mac 2 runs some 8,000 SPC
  instructions a frame in 5.7 ms, about 65 CPU cycles each for under 20
  MIPS instructions. That is cache misses: a frame of the driver walks
  through far more translated code than the 16 KB instruction cache holds.
  Fewer SPC instructions run (waits), or the same ones in fewer words.
- SMW's tracker is 6.3 ms on its own.
- Everything else is a tail of parts under 1 ms each.

**The front end's tracker in SMW (2026-11-24).** `dsp_fe_run` is 6 ms a
frame there: 420 calls, 605 BRR blocks. What was tried:

- `apu_feRead` asked a 16 KB table of per-line stamps for every block read;
  it now asks one word first (`echoDirtyMax`: no line at all is late, the
  usual case). 1.0 -> 0.4 ms. Kept; exact on the three games.
- The voices' "next event" in one array beside the header, so a call reads
  only the records of voices with work. No change in the samples. Kept (it
  is no worse), but it was not the cost.
- The data-cache profile (ares, 60 frames) gives `dsp_fe_run` 1,610
  misses a frame, about 0.8 ms at 48 cycles each, and `apu_feBlock` one a
  block (the record's new line). So misses are an eighth of it, not most
  of it, as the PC samples alone had suggested.
- By PC sample the time is at three places: the return from the block
  callback (a quarter), the 9-byte copy of the block out of ARAM (a
  sixth), the entry (an eighth). The copy fits its instruction count and
  two misses; the other two do not add up from instructions and misses,
  and are not explained yet.
- Batching the calls was tried before (2026-11-22, notes in WORKLOG_2026-11.md):
  exact, no gain.

What would remove it rather than trim it: the S-DSP reading sample data
from ARAM itself, with the store ledger covering only the pages that hold
samples, so the front end makes no block records. That is a change to the
audio split's contract, not to this function.

## Density (2026-11-24)

Why: SMW's translated SPC code takes 5,570 I-cache misses a frame (2.9 ms
of the 6.7 ms spent in it). They are not in cold blocks: lines visited
less than three times a frame take 390 of them; the 708 lines (22 KB)
visited 3 to 30 and more times a frame, the music driver's loop, take
5,180. So "cold blocks call shared routines" has nothing to work on here;
what helps is fewer words in every block.

Where a block's words go (SMW, main path, 13.5 words an SPC instruction;
the cold paths are another 5.5): stores 19%, linking (entry and stubs)
17%, delay-slot nops 12%, exits' edge test and budget 9%, edge tests 7%,
front-end tests 7%, Z and N 7%, segment time 3%; what the instructions
themselves do is about a fifth.

- **Done:** link stubs of 2 words (the lui in the jal's delay slot), the
  linked entry's j with the first check word as its delay slot, a
  computed store's ADDU in its test's delay slot. Main path -4% (SMW
  25,949 -> 24,834 words, Pitfall 84,126 -> 80,769); sound time
  14.8 -> 14.6, 22.6 -> 22.4, 11.2 -> 10.5 ms (Joe & Mac 2, SMW, Pitfall).
- **Rejected:** shared routines for reads and stores at a computed address
  that may be anywhere (17 and 25 words inline, 4 and 5 as calls). Exact
  (random test, three games), but none of the three games' blocks holds
  such an access: the code is the same size to the word. Pitfall's frame
  moved 2 ms with it all the same -- the shared code grew by 80 words and
  every block moved: layout noise, at its usual size.
- **Left, each about 2% of the main path:** Z and N as one register (one
  move a definition instead of two), the front-end flag folded into the
  edge register (one test instead of two before a store), the epoch
  within reach of s0. Twice as dense, which the cache what-ifs priced at
  about 2 ms, is not reachable by trimming: 45% of a block is the time
  machinery (edges every 32 cycles, the front end, the budget, linking),
  and that is the design, not slack.

## Idle passes and block ends (2026-12-06; removed 2026-12-30)

`SNESRECOMP_SPC_IDLE_SKIP` (default 0) skips a driver's main-loop passes
that change nothing; see Step 10 in [CPU_REDESIGN.md](CPU_REDESIGN.md).
With it on, `translate()` asks `apu_idleReadKind` at each read of a timer
counter: a block ends before a read that has a recorded pass, and the
block starting there keeps its `g_spc_dbt_wait` bit, so links to it go
through C. `spc_dbt_run` returns at once while a pass is being recorded
(the interpreter runs it). Measured on the way: a block end at every
timer read costs about 0.6 ms a frame in Joe & Mac 2, and a flush costs
about 30 ms (300 blocks made again).

## Live bytes and I/O bit tests (2026-12-07)

Found with a homebrew driver (the Terrific Audio Driver's sound test,
tools/n64/spc_hle/tad): its main loop polls the ports and two timers
every 44 cycles and tests a port bit with `BBC`, and its tick rewrites
the immediate operands of two `CMP X,#`.

- **`BBS`/`BBC` and `CBNE dp` on an I/O register** were left to the
  interpreter, which ended a run every turn of that loop (350 runs a
  frame). They now read the register as a load does.
- **Live bytes (`SPC_DBT_LIVE_BYTES`, default 1; 0 is the volatile lines
  as before).** A store into translated code used to leave its whole
  32-byte line to the interpreter for good. Now the byte is marked. An
  instruction whose opcode is marked is not translated. A marked
  immediate changes nothing: the code made reads immediates from ARAM as
  it runs, so a later store to the byte drops no translations, and a
  block that stores to it at a fixed address is valid. An instruction
  with any other marked operand byte is left to the interpreter.

Cost, time in SPC catch-ups a frame (ares, frames 400 to 1500): one song
playing 9.08 to 4.24 ms; a session with three song loads 13.18 to 7.87 ms.

Checked: the session against the SPC interpreter (`SPCDBT=0`) with
`-DN64_STATE_HASH`: equal at all 21 frames compared; with the
neighbouring port read (`SNESRECOMP_PLANT=13`) it differs. The random
differential test has a self-modifying loop as its first two programs
now: it passes, and with any marked operand taken as translatable
(`SNESRECOMP_PLANT=20`) it fails at the first step. The first 32 random
programs pass.
Not checked: Super Mario World, Pitfall and Joe & Mac 2 (no ROMs in the
container when this was made): both changes are on by default and those
games have not been run or timed with them. Hardware.

