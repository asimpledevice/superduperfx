# N64 work log, 2026-11-13 to 2026-12-01

**Note, 2026-12-27.** The recompiler described here (`GEN_DIR`, `CODECACHE`,
`recompiler/`, `recompiler-rs/`, the cfg files) was removed; the last commit
that has it is `983fdf7`. This file keeps the measurements made with it.

This was `TODO.md` until 2026-12-13. It is kept as written: measurements,
decisions and the reasoning behind them, by area. Many items in it have since
been done or overtaken (see `CPU_REDESIGN.md` for 2026-12-01 to 12-08).
The open work is in [TODO.md](TODO.md).

## APU (audio split, S-DSP microcode)

See `RED_DESIGN.md` ("The audio split, as built", "The voice-major overlay
for pitch modulation", "The paging slot", "Pitch modulation as HLE").

1. **Make the audio split the default build.** `RSPDSP_STREAM` defaults to
   0. Run it on the EverDrive (correctness and frame time against the
   default build), then flip the default.
2. **Echo prefetch on hardware.** A/B the voice-major variant with and
   without the prefetch (`RSPDSP_VM_ECHO_SYNC=1`) on the EverDrive, using
   the RSP test ROM with `RSPDSP_SCREEN` (every voice playing; ares: 1,083
   with, 1,058 without, SM 878 RSP cycles a sample). Keep whichever wins.
3. **Echo-conflict voices are inexact.** A voice that reads echo bytes the
   S-DSP has not written yet is silenced (the stopgap). Rare; an exact
   answer is still to design.
4. **Echo buffers at $0000 or wrapping past $FFFF.** The microcode comments
   say such batches go to the C fallback; check how stream mode handles
   them (there is no C fallback on Blue there).
5. **Listen to the pitch-modulation HLE.** Render a passage with modulated
   voices both ways (`RSPDSP_PMOD_HLE=1` and the exact default) and
   compare by ear.
6. **SPC idle-loop skipping (exact)**, for CPU time on Blue.

Parked: the exact sample-major pitch-modulation variant (branch
`pm-variant-wip`; does not fit IMEM, see RED_DESIGN.md).

## The whole stack together (2026-11-22, ares)

`JIT816=1 SPCDBT=1 RSPDSP_STREAM=1 SCENE=1`, ms a frame, exact against the
truth build on all three: SMW 88.1 (frames 360-2400), Joe & Mac 2 64.5
(360-1300; 217 without the scene: its big tiles sent every line to the
planes), Pitfall 66.3 (760-1400). At frame 1020, CPU phase / line build /
present: Joe & Mac 2 23 / 6 / 7 ms, Pitfall 40 / 9 / 9.5 ms.

- **Memory is now the limit in SMW.** With everything on, the heap ran out
  with 866 KB of compiled routines resident (the budget says 1,536 KB) and
  the game stopped. The code cache now evicts and lowers its capacity when
  a load cannot get memory (`recomp_cache_make_room`): SMW runs on, at
  about 900 KB resident and one reload every five frames or so. Static
  buffers to look at when the memory budget is taken up: `s_jit_code` 384
  KB, the two 256 KB stacks, the SPC translator's `s_code` 256 KB and
  `s_blocks` 102 KB, `s_jit_ent` 128 KB.
- **Echo writes are off in every scene measured** (FLG bit 5 set: SMW's
  and Joe & Mac 2's attract sequences, Pitfall's first level; Pitfall's
  ring is 4 bytes at $FF00). The split's echo paths with the translator --
  read bits on the ring, diverted stores, conflicts -- have not run in a
  game here. Find a scene with echo on (a later SMW level, or another
  game) before the split becomes the default.
- Joe & Mac 2, CPU phase: translated SPC code 20%, `spc_dbt_valid` 6.5%
  (the "code" refusals), `spc_runOpcode` 5%. Pitfall, CPU phase: the 65816
  is over a third (translated code 13%, lean loop 10%, stores 6%).

## Audio: which configuration, and what each costs (2026-11-22, ares)

ms a frame, same frames, `JIT816=1`; all exact against the truth build.

| | SMW | Joe & Mac 2 | Pitfall |
|---|---|---|---|
| batches + SPC translator (`SPCDBT=1`) | 87.5 | 222.4 | 88.4 |
| audio split (`RSPDSP_STREAM=1`), SPC interpreted | 112.8 | 233.5 | 87.8 |
| batches, SPC interpreted | 90.1 | 226.8 | 103.1 |
| **audio split + SPC translator** (since 2026-11-22) | 93.5 | **217.3** | **73.8** |

The split and the translator now build together (`SPCDBT=1 RSPDSP_STREAM=1`):
the split's "may leave the fast path" bits live in `Spc.dspWatchLog` and
`dspWatchSync`, the tables the translator already checks; a new read bit
is news to the translator (`apu_streamSetSlow`); while a voice is
untracked every store takes the slow path (the ledger). Exact on the three
games against the truth build and against the split with the SPC
interpreted. Not covered: `SPCDBT_TEST` (it runs two APUs; the split's
S-DSP is one per system), and the page-bit check build compares the
interpreter's accesses only. A block's validity check asks the exact read
test, which clears stale bits (nothing else does for a page only blocks
read): "watched read" refusals went from about 290 a frame to none. The
"code" refusals (Joe & Mac 2: about 390 block runs a frame) were indexed
stores: the driver's per-voice tables lie just below its code (`$0511+X`
and the like, code from `$0600`), a block's store range for `abs+X` is the
256 bytes the index could reach, and a block whose range holds a line of
translated code never runs. Such a store now looks at the line it really
goes to (the code bitmap, nine instructions) and leaves before the
instruction if that holds code, as a store through a pointer already did;
it is emitted only where the range holds code lines when the block is made,
and a block refused later for such a range is dropped from the map and
made again (`SPC_DBT_INDEXED_STORE_CHECK`, 2026-11-23). Refusals: none in
the three games. Joe & Mac 2's SPC bucket 20.4 -> 15.7 ms a frame (total
57.4 -> 52.5), SMW 24.3 -> 23.2 (88.3 -> 87.4), Pitfall unchanged (57.1);
exact on all three, and the translator's random test passes its 32
programs. `-DSPC_DBT_REFUSED_LOG` lists the blocks and ranges refused.

What the profiles say:

- The split removes the batch bookkeeping (log, launch, join, decode) but
  runs the front end on Blue. In SMW that is about 630 BRR blocks a frame
  at some 25 us each (16 ms; `dsp_fe_run`, `apu_feRead`, `apu_feEcho`,
  the envelope), against 3.5 ms of batch bookkeeping; in Joe & Mac 2 and
  Pitfall the front end is small (about 35-40 blocks a frame) and the SPC
  interpreter is what is left (60% of Joe & Mac 2's CPU phase).
- Front-end runs are short (1.2 samples with work each, 300-400 a frame in
  SMW) and are started by the SPC's writes of the registers the front end
  follows (pitch, key on and off, ADSR), not by ARAM stores or echo
  accesses (0 off the fast path). Tried and dropped, exact but no gain:
  bringing it up to date only for stores at or above the lowest page a
  pending read can be on, and only for the registers it follows.
- Kept (small, exact): the envelope catch-up jumps between changes, and a
  bit per page decides the SPC's fast ARAM path.

So, in this order: (1) the SPC translator under the split (the one thing
that helps every game there); (2) queue the followed register writes with
their sample and run the front end once a batch, so its 630 blocks are
done in one warm pass; (3) hardware: all of this is ares, and the split's
case rests on the RSP running beside the CPU.

## Where the CPU phase goes (profile, 2026-11-21, ares, frames 900-1020)

PC samples of the CPU phase, `JIT816=1`, with and without `SPCDBT=1`.

- **Joe & Mac 2**: 35 ms a frame without the SPC translator, 31.5 with.
  About 80% is audio either way. With the translator: translated SPC code
  20%; the S-DSP hand-off on Blue about 35% (`apu_dspLogRam` 8%,
  `snesdsp_rsp_apu_launch` 6%, `decode` 6%, `snesdsp_rsp_apu_join` 6%,
  `apu_dspMarkDirEntryAt` 3%, sync, pack, unpack); `spc_dbt_valid` 4%,
  `spc_dbt_slow_write` 3%. The 65816 is about 3%.
- **Pitfall**: 59 ms a frame either way. The SPC translator gives nothing
  there because it keeps translating: `translate` 6%, `emit_insn` 1.5%,
  the cache flushes 2%. Find what invalidates its blocks. Audio in all is
  about 40%, the 65816 about 25% (translated code 9%, lean loop 6.6%, big
  loop 1.8%, `jit_translate` 1%: the 65816 buffer flushes too).

**(1) is done** (2026-11-21, `SPC_DBT_VOLATILE_LINES`): Pitfall's driver
stores into its own code at $1A94 (and once at $1901), and each store
dropped every translation. A 32-byte line that is stored into while it
holds translated code is left to the interpreter from then on. Pitfall,
frames 760-1400: flushes 10-60 per 60 frames -> 2 in all, SPC bucket 30.6
-> 21.4 ms, frame 96.2 -> 88.4 ms. Next in the SPC translator: Joe & Mac 2
refuses about 360 block runs a frame ("refused: code": a block that could
store into a line of translated code).

Order this suggests: (1) the SPC translator's retranslation in Pitfall;
(2) the S-DSP hand-off's bookkeeping on Blue; (3) 65816 code density.
The 65816's remaining opcodes are a small part of these scenes.

## 65816 JIT (`JIT816=1`, `runner/src/snes/jit816.inc`)

Exact on Super Mario World, Joe & Mac 2 and Pitfall against the
interpret-only truth build. In Pitfall's gameplay about 87% of formerly
interpreted instructions run translated, at roughly 1.6 us each against
7.3 us in the interpreter's core (one PC-sample profile). Owner direction
(2026-11-20): the interpreter is the fallback and the reference; anything
that runs in steady state should be translated.

1. **The remaining opcodes.** Done 2026-11-23 for all but 17: 239 of 256
   have code. Without: BRK, COP, RTI, WDM, STP, WAI, XCE (they leave the
   run or halt), MVN and MVP (the lean loop steps them), the indirect
   jumps and JSR (a,X) (the lean loop interprets them after a peek), BRL,
   PER, PEI and PEA (the interpreter's PEA has a special case for one
   operand value, `0xC2AE`, that clears Y: find out what it is for before
   translating it). `[jit816-end]` (translation), `[lean-interp-op]`
   (`N64_JIT_EXITS`, what the lean loop interprets) and `[jit816-xlat]`
   (which opcodes a run translated, a 256-bit map) rank what a scene uses.
   Added this round: the direct page indexed modes, shifts and bit tests of
   memory, absolute long, (dp), (dp),Y, (dp,X), [dp], sr,S and (sr,S),Y,
   the stack and status operations (PHB PHK PHD PHP PLB PLD PLP), the flag
   operations, and the transfers with S and D. A block ends after an
   instruction that may change what its key or its entry checks hold
   (`jit_op_ends`: the widths, D, the decimal and interrupt flags).
   Whole stack, ms a frame, previous commit -> now: Joe & Mac 2 62.2 ->
   57.4 (65816 buckets 15.1 -> 10.4), SMW 90.2 -> 88.3, Pitfall 56.9 ->
   57.3 (unchanged within the build-to-build wobble); exact on all three.
   **A bug found on the way:** the table of blocks seen once
   (`s_jit_seen`) was indexed by the address XOR the widths, so a REP or
   SEP of one width bit and the instruction two bytes after it shared an
   entry and put each other's first visit out for good; neither was ever
   translated. Joe & Mac 2 interpreted some 90 instructions a frame for
   it. The widths now sit seven bits up.
   **Only 32 of the 113 new opcodes are translated by the three games'
   measured scenes.** The rest is covered by the torture test below.

   **Differential test** (`n64/tools/jit816_torture.sh [seed]`): a
   generated LoROM image of random 65816 programs and nothing else
   (`jit816_torture.py`; no game code or data) runs in ares under the
   interpreter (`JIT816=0`) and under the JIT, and the WRAM hash of every
   second frame must agree. Each test sets the stack, D, the data bank, the
   widths, the flags and the registers, runs 6-28 random instructions (all
   documented opcodes except those that leave the test; forward branches,
   counted loops, calls, jumps, block moves), then stores A, X, Y, P, S
   and D. Tests run in sets of 16, each set 8 times, because a block is
   translated on its second visit; a seed that every result changes is
   mixed into the next test, so the passes differ. The frame's end cuts
   the run at a master-clock deadline, so a wrong cycle count shows as
   well: a planted error of one cycle in TXY made every sampled frame
   differ, the first included. The generator keeps every access in RAM or
   ROM (data bank $7E, direct page at most $1C00, an index register used
   with a direct-page mode only while known small, long pointers written
   just before use), which is what lets RAM alone be compared. Seeds 2 to
   5: 634, 1,002, 1,094 and 1,130 frames, no difference; about two thirds of the
   instructions run translated. Run it after any change to the translator.
   Not covered: I/O registers from translated code (the games cover
   those), emulation mode and code in RAM (the JIT does not run there).
   Also fixed: `JIT816=0` builds again (a type the plain loop uses was
   declared inside the lean loop's conditional).
2. **Calls, returns and jumps in translated code** (JSR, JSL, RTS, RTL,
   JMP, JSR (a,X)): they are most block ends in Pitfall's gameplay, and
   each goes round the big loop, which is what keeps the 9 KB
   `_interp_run_core` in the instruction cache.
   Measured 2026-11-21 (`N64_JIT_EXITS`, `[lean-break]`): a trip round the
   big loop costs about 50 us. Transfers that are not forward were the
   larger share and now stay in the lean loop while A, X or Y change
   (`SNESRECOMP_LEAN_BACK_LAPS`; Pitfall 196.9 -> 171.3 ms a frame over
   frames 360-900, Joe & Mac 2 -3 ms, SMW neutral, all exact), as do block
   moves (`SNESRECOMP_LEAN_MOVES`). What remains is the opcodes themselves
   (Pitfall: about 160 a frame). What the big loop does for them, which a
   translation has to keep:
   - a call whose target has a compiled body is run compiled ("bounce"):
     ask `cpu_dispatch_has_entry` before the call is executed (for
     JSR (a,X), peek the pointer first) and leave the block if it has;
   - a return past the run's entry depth (`s_enter`, unless `yield_pc` or
     `stop_on_rti`) ends the run: compare S before pulling, leave if so;
   - `tail_frames` (calls recorded for tail jumps into compiled routines):
     clear them (`tail_n = 0`) after any translated call or return;
   - a jump back is a loop head for the wait detector: as branches.
   **Done 2026-11-21 for JMP, JML, JSR, JSL, RTS, RTL** (`SNESRECOMP_JIT_XFER`,
   direct targets in ROM without a compiled body; a return is a block of
   its own; the call records are kept by `jit_tail_call`/`jit_tail_ret`).
   Exact on the three games. Lesson: which routines run compiled shows in
   the state hashes (a first version that dropped the call records changed
   which jumps ran compiled, and SMW's WRAM hash differed for a few sync
   points at a time), so a change may not alter that. Gain is small so far
   (SMW 90.7 -> 89.9 ms, Joe & Mac 2 228.1 -> 227.3; Pitfall's loading
   frames 2% fewer profile samples). Still to do: JSR (a,X), JMP (a),
   JMP (a,X), JML [a] (Pitfall: JSR (a,X) is the most frequent one left),
   and calls whose target has a compiled body.
   **The code buffer now fills** in Pitfall's loading scene (4 flushes
   against 1): a translated instruction is some 30-60 words. Make the code
   denser (item 6; shared exit stubs) before growing the buffer.
   Fewer bounces were counted with the lean-back rule (Pitfall 16 against
   33 a frame): find which entry into compiled code the big loop made at
   those addresses and whether it is worth keeping.
3. **Translate on the first visit?** A block is made the second time its
   start is reached. Measure what a translation costs against interpreting
   the block once before changing it.
   The aim (owner, 2026-11-20): everything gets translated, and the
   interpreter and the translator both go quiet once a scene settles.
   Storage is not the limit (384 KB buffer, flushed when full); what costs
   is the translator's own code running through the caches, so translate
   once and keep, rather than translate and discard.
   **The code buffer keeps what runs (2026-11-24, `SNESRECOMP_JIT_EVICT`).**
   A full buffer used to be flushed whole. Measured with smaller buffers
   (`SNESRECOMP_JIT_CODE_KB`), whole stack, ms a frame:

   | buffer | policy | Joe & Mac 2 | Pitfall, play | Pitfall, loading (frames 400-1300) |
   |---|---|---|---|---|
   | 384 KB | flush | 52.5 | 57.1 | 117.3 |
   | 192 KB | collect | 52.4 | 56.3 | 115.8 |
   | 96 KB | flush | 53.5 | (106 flushes; did not reach play in the run) | 169.8 |
   | 96 KB | collect | 52.6 | 67.5 | 129.9 |
   | 48 KB | flush | 74.2 | (216 flushes) | - |
   | 48 KB | collect | 66.2 | 72.1 | 134.8 |

   Now: blocks are placed one after another, each with a header; a block
   is made in the buffer's last 12 KB and copied to its place (its code is
   position independent but for one address). When there is no room, a
   collection drops the blocks that have not run since the last one and
   moves the rest down together. If that frees less than an eighth, or
   comes within 25,000 instructions of the last, the buffer is full of
   code that runs: nothing is made for 100,000 instructions and what does
   not fit is interpreted. The reason is the price of a block: making one
   costs about five times interpreting it once, so evicting code that runs
   to make code that will be evicted in turn is the worst thing to do. Two
   versions that did that were measured and dropped on the torture ROM at
   48 KB (one the buffer cannot hold a set of): a hand that evicted in
   address order, 510 ms a frame against the flush's 348; the collector,
   198. A third, letting the coldest quarter leave under pressure by a
   count of instructions run, took Pitfall at 96 KB from 67 to 90 ms: the
   newcomers were no hotter.
   The default buffer is now 192 KB and its table of entries 64 KB (was
   384 and 128): 264 KB for the JIT in all, against 520.
   At that default: exact on the three games (3 to 4 collections each in
   Pitfall and Joe & Mac 2, none in SMW) and on the torture ROM (922
   frames, 193 collections; also at 48 KB, where it collects constantly).
   Pitfall 55.6 ms a frame, Joe & Mac 2 52.5, SMW 89.4 (87.4 before; SMW
   never fills the buffer and its 65816 buckets are unchanged, the
   difference is in the sound and "other" buckets, as between other
   builds).
   `-DN64_JIT_BUFLOG` logs the turnover every 60 frames (`[jit816-buffer]`:
   blocks made, runs, collections, dropped, kept) in any build.
   Left: a game whose running code is larger than the buffer interprets
   the overflow first come, first kept; nothing ranks blocks by how much
   they run (the heat count above did not pay with Pitfall's flat
   profile, but a game with a few very hot loops among much lukewarm code
   may differ). The same question for the SPC translator's buffer, which
   still flushes whole.
4. **What is "not worth translating" is decided by counting, not by kind.**
   Decimal-mode ADC/SBC, emulation mode, an instruction across an 8 KB page
   boundary and code in RAM stay with the interpreter today. If a game runs
   one of them every frame (a decimal score counter), it pulls the
   interpreter back into the caches each time and belongs in the JIT.
   **Density audit, 2026-11-22** (`[jit816-words]`, `N64_JIT_DUMP=n` logs
   blocks' code for `objdump -b binary -m mips:4300`). Pitfall before: 54
   MIPS words per 65816 instruction -- the instructions' own work 30%
   (about 20 words each), the step end 21% (14 each), exit stubs 15% (about
   10 each), branches 22% (about 90 each), transfers 7%, tails 5%.
   Stage 1, done, exact on the three games: no `nop` after `mfc1`/`dmfc1`
   (the VR4300 interlocks; the project's assembler emits none either), one
   base register (s7) for the globals a block uses, a store's write-log
   bookkeeping once instead of twice: **44 words**. Pitfall 66.3 -> 62.5
   ms a frame (65816 bucket 18.2 -> 13.9), SMW 88.1 -> 85.9, Joe & Mac 2
   64.5 -> 66.0 (its translation counts improved; the difference is in
   buckets this does not touch).
   A block translated before a flush is made again on its first visit
   (a state of `s_jit_seen`; a separate 8 KB table for it cost Joe & Mac 2
   3 ms a frame in data-cache misses: no new tables on these paths).
   Stage 2a, done, exact: the clock as one register, the time left before
   the event (`JR`), written out to the clock register, the coprocessors'
   clock and the SPC's pending time before a C bus function or the way out
   and taken again after; step end 12 -> 4 words. And a byte store to
   plain WRAM is made by a shared routine (`s_jit_st8`: the byte, its
   speed, the write epoch, the latch, the bus address) when nothing watches
   stores (`cpu_wram_store_plain`), instead of bridge_bus_write: 38 words
   an instruction; Pitfall 62.5 -> 59.2 ms a frame (65816 bucket 13.9 ->
   10.2), Joe & Mac 2 66.0 -> 64.8, SMW 85.9 -> 86.5. (The clock change
   alone slowed Joe & Mac 2's store-heavy scene: every store's C call had
   the clock to hand over and back. The fast store removes the call.)
   Stage 2b, done, exact: one shared way out (`s_jit_xcommon`), a thunk a
   block and a one-word table entry an instruction, the index in the step
   end's delay slot: 25 words. Stage 2c, done, exact: a store's latch and
   write-log pc go to the store routine as two registers and are used only
   on its slow path; pushes and calls the same: **23 words** (54 at the
   audit's start). Pitfall's buffer no longer flushes in the measured run.
   Whole stack, ms a frame, before the audit -> now: Pitfall 66.3 -> 60.2
   (65816 buckets 25.4 -> 15.2), Joe & Mac 2 64.5 -> 64.4 (18.0 -> 16.2),
   SMW 88.1 -> 87.9 (7.8 -> 7.6; it has 586 translated instructions).
   Stage 2d, done, exact (2026-11-22/23): A, X and Y in s0/s5/s6 across a
   block; the direct page's low-byte penalty in the block's key instead
   of 7 run-time words; a constant cycle cost as one `daddiu`: **21
   words**. No time gained by the last step: its denser blocks landed on
   the shared routines' cache lines (a PC profile showed the added samples
   on the entry words of the read routine and the way out), so blocks now
   keep off the word indexes, modulo the 16 KB cache, that the shared
   routines occupy (`SNESRECOMP_JIT_KEEP_SHARED`, a tenth of the buffer).
   The lean loop's own time still moves by about 1 ms with the blocks'
   positions (Pitfall): the same question for `bridge_lean_run` and
   `jit_find` belongs to the layout retrain (item 10).
   N and Z in an ordinary register: looked at and left; the lazy register
   is already one `mtc1` away, so it would save about half a word an
   instruction.
   Left: (d, done) A, X, Y in ordinary registers across the block (the "work"
   is now about 12 words an instruction, much of it mfc1/mtc1 and the lazy
   N/Z); branches about 25 words; the 384 KB buffer is not yet small
   enough to cut (Pitfall's translated set is 2,771 instructions, 254 KB).
   `N64_JIT_DUMP=n` also logs the shared routines (`[jitshared]`).
5. ~~Stores to plain RAM still call the bus function~~ (done: `s_jit_st8`).
6. **Per-instruction bookkeeping.** Each translated instruction adds its
   clocks, the SPC's pending time and compares with the next event; do it
   once per straight run.
7. **Chain blocks**: a branch out to an address that is translated jumps
   there instead of returning to the lean loop.
8. **Export the block list** (address, M/X) so the recompiler compiles
   those routines ahead of time; later, run the ROM in a dummy system
   during recompilation to find them (owner, 2026-11-20).
9. **Before making it the default:** ~~the register test on the EverDrive~~
   (`n64/regtest`, owner's photo 2026-11-24: ALL OK. MTC1 keeps the high
   half, 100 of 100; all 25 FPU registers keep 64 bits over 30 vblanks and
   490 timer interrupts, split halves too; ErrorEPC round-trips 64 bits and
   is kept over interrupts, cache operations and the console; a register
   read-add-write costs 7.01 cycles in an FPU register against 7.01 in
   cached RAM and 8.01 in ErrorEPC). What the JIT and the CPU state in FPU
   registers rest on holds on hardware. Left: a long soak per game.
10. **Layout.** The lean loop is in `.text.unlikely`, wherever the link puts
    it; the layout was trained without the JIT, the second interpreter core
    or the SPC translator. Owner: retrain near the end.

## Compiled game code: density (measured 2026-11-24, SMW, lean emitter)

Why: compiled game code takes 6,300-6,400 I-cache misses a frame in SMW,
and 59% of its missing lines run once a frame or less (the cache what-ifs
price it 4x denser at about 5 ms with the SPC code, 2x at about 1.7 ms
alone).

*Static* (all 3,655 routines of the pack; guest instructions decoded from
the ROM at each block label): 1.84 M MIPS words for 94,081 guest
instructions, **19.6 words a guest instruction**, blocks of 3.5
instructions. A regression of a routine's words on what it holds (2,990
routines, R^2 0.97):

| | count | words each | share |
|---|---|---|---|
| a block (entry charge and its yield test, the branch that ends it) | 26,123 | 16.0 | 25% |
| a routine (prologue, frame, epilogue, yield and unwind paths) | 2,990 | 83 | 15% |
| ADC / SBC (the decimal path inline) | 4,103 | 53 / 59 | 14% |
| LDA / STA | 32,984 | 6.1 / 5.0 | 11% |
| JSR / JSL / RTS / RTL | 8,231 | 24 / 38 / 15 / 22 | 12% |
| REP / SEP / PHP | 2,058 | 91 / 28 / 91 | 8% |
| index and transfer operations (INY 25, TAY 20, PHX 33, INX 18: both widths emitted) | | | 5% |

*What runs* (a code-line trace of frames 900-960 with the routines'
addresses): 187 routines execute, 542 KB compiled, 8,102 lines touched --
43% of the once-a-frame routines' words are on touched lines; the decimal
paths, the yield paths and the other width are mostly not, so they cost
ROM and RAM but few misses. On the touched lines of the 130 once-a-frame
routines (43,108 words; roughly 12-17 for each guest instruction run):

| | share |
|---|---|
| constants and moves (mostly helper arguments: every helper takes `cpu`) | 35% |
| arithmetic, loads, stores | 19% |
| mfc1/mtc1 (guest registers live in FPU registers) | 15% |
| jal | 14% |
| branches | 8% |
| nops | 5% |
| stack frame | 4% |

and the calls (5,900): `recomp_block_enter_charge` 906, `cpu_write_a_m`
857, `cpu_charge_dl` 495, `cpu_charge` 386, `cpu_charge_page` 245,
push/pull 699, reads and writes about 1,700, routine entry 3 x 130. A
third of all calls are cycle accounting.

*What that offers* (touched words, so misses and executed instructions
alike): the direct-page and page-cross charges inside the access helper
they precede (740 calls, 6-7%); the block charge as a subtract and test on
a pinned counter instead of a call (about 4%); helpers without the `cpu`
argument where it is not in a delay slot (up to 10%). About a fifth in
all -- 1.25x denser, not 2x. The static 19.6 would fall much further
(decimal paths, REP/SEP/PHP and routine entry as shared code: about a
third of the pack, 2.4 MB of the 7.4), which is ROM and code-cache RAM
rather than time. Not started: an emitter change (host tool) with the
whole recompiled corpus to re-validate; SMW is the consumer (the other
two games spend 1.4-2.4 ms a frame in compiled code).

## The loop between blocks, and what it really is (2026-12-01)

Category profile with DMABULK=1 (`gx.sh ... T`, instrumented: shares),
CPU phase, ms a frame:

| | SPC | loop | translated blocks | compiled C | registers + DMA | beam |
|---|---|---|---|---|---|---|
| Super Mario World | 10.4 | 6.3 | 3.0 | 17.8 | 1.6 | 0.6 |
| Joe & Mac 2 | 9.7 | 5.3 | 7.1 | 1.3 | 1.1 | 0.4 |
| Pitfall play | 10.1 | 7.4 | 8.5 | 1.5 | 1.4 | 0.6 |

The loop, split (`[tcat2]`: TCAT_REPLAY and TCAT_LEAN out of TCAT_INTERP):
SMW big loop 4.2, wait replay 0.1, lean loop 1.2; Joe & Mac 2 big loop
0.8, wait replay 0.1, lean loop 3.7 for 789 block trips a frame (4.7 us a
trip). The wait replay is not the cost (a guess that was wrong).

PC samples (`PROFILE=1`, 200 us, CPU phase): Joe & Mac 2 `bridge_lean_run`
13.4% of samples by itself, 65816 blocks 16.5%, SPC blocks 11.6%. Inside
`bridge_lean_run` the busiest instructions are the ones after a call
returns (after `jit816_run`, after the block) and the first loads of the
trip: misses, not work.

Instruction-cache misses in the CPU phase (ares icprof, plain builds):

| | misses a frame | at 52 cycles | of them in run-time code | distinct run-time lines in 60 frames |
|---|---|---|---|---|
| Super Mario World | 24,210 | 13.4 ms | 10,366 | 10,678 (340 KB) |
| Joe & Mac 2 | 13,759 | 7.6 ms | 5,981 | 3,044 (97 KB) |

So about a third of the CPU phase is instruction-cache misses in both
games, and the working set of generated and compiled code is 6 to 20 times
the 16 KB cache. Evictions a frame: run-time code by run-time code 2,145
(JM2) and 3,937 (SMW); `bridge_lean_run` and run-time code evicting each
other 857 + 830 (JM2); `_interp_run_core` and run-time code 620 + 626
(SMW).
(Corrected 2026-12-01: an instruction-cache line is 32 bytes; the sizes
first written here, 170 and 48 KB and "3 to 10 times", took 16.)

What follows from it:
1. **Chain 65816 blocks to each other** (as the SPC translator's link stubs
   do), with the event test inline, so a block's end does not come back to
   `bridge_lean_run`: 789 trips a frame at 4.7 us in Joe & Mac 2, and the
   1,700 misses of the ping-pong.
2. Denser generated code (both translators) is the lever on the rest; the
   SPC's is 18 words an instruction.
3. Cache colours for run-time code against the engine's hot loop: only if
   1 leaves a ping-pong worth it.

## DMA as one run (2026-11-30)

`DMABULK=1` (`SNESRECOMP_DMA_BULK`), the default since 2026-12-01 (owner
decision; Pitfall hash-checked: 121 states, 58 marks); 0 is the
byte-at-a-time reference. See docs/n64/HARDWARE_MAP.md
section 4.

General DMA cost 7.5 ms a frame in Super Mario World (about 1,560 bytes:
1,000 to VRAM, 544 to OAM, 20 to CGRAM) and 2.4-5.3 ms in Joe & Mac 2,
about 450 CPU cycles a byte (`-DN64_DMA_STAT`, `[dmastat]`): four
`dma_cycle` calls, a bus read through the address decoder and a full PPU
register write for each byte, though the transfer's guest time is charged
in one step before it.

`dma_bulk` takes a channel from work RAM or a plain cartridge to OAMDATA,
VMDATAL/H or CGDATA. The VMDATAL/VMDATAH pair without remap and whole
words of the low OAM table go a word at a time; other shapes and leftovers
go through `ppu_writeData`, the code `ppu_write_raw` uses for those ports
(about 70 instructions a byte). Other transfers are left to `dma_cycle`.

| ms a frame (plain builds) | reference | DMABULK=1 |
|---|---|---|
| Super Mario World (900-1560) | 52.41 | 46.20 |
| Joe & Mac 2 (1300-2620) | 37.96 | 35.35 |
| Pitfall play (840-1680) | 37.16 | 34.20 |
| Pitfall later play (2160-4000) | 48.51 | 45.28 |
| Pitfall loading (four samples) | 222 226 259 308 | 222 227 259 308 |

Exact against the reference on SMW (33 states) and Joe & Mac 2 (46): WRAM,
ARAM, S-DSP output marks, and `[ppumem]` (VRAM, OAM, CGRAM, the ports'
address registers and latches, the write counters). Pitfall: not yet.

Time inside DMA: SMW 7.5 -> 0.86 ms, with 1,456 of 1,508 bytes a frame a
word at a time; the 32 bytes of high OAM are the only regular bytes on the
slow loop. What the remaining 0.8 ms is has not been measured (a guess:
the transfer's half-dozen functions out of the instruction cache each
time). Two wrong guesses on the way, recorded so they are not made again:
a stack buffer evicting PPU state (removing it changed nothing), and
"15-30 instructions a byte" for the shared routine (it is about 70; the
disassembly said so at once).

Still to do: Pitfall's hash check, then the default; a host-side test of
random channel set-ups through both paths; DMA to the work-RAM port
(unused by the three games in these runs).

## SPC audit (2026-11-30)

**The SPC ran two frames for each of the game's.** Per frame in SMW and
Joe & Mac 2: 357,368 master clocks (one field) and 34,154 SPC cycles, where
a field holds 17,088. `RtlRunFrame` counted the frame, then flushed the
bridge's pending SPC time: guest time is the frame number plus the clocks
since the frame began, so those clocks were counted from the next frame's
number, a frame ahead. The SPC then stood a frame past every port write of
the following frame, each of which re-anchored guest time to where the SPC
was (`apu_schedulePortWrite`: `[spcanchor]` showed one re-anchor a frame, of
17,067 cycles), so a game that writes a port every frame ran its SPC at
twice the 65816's rate; one that seldom does (Pitfall in play) ran it at
the right rate, a frame early. The flush now comes before the frame number
moves (`SNESRECOMP_APU_FLUSH_AFTER_FRAME=1` keeps the old order): 1,025,280
SPC cycles in every 60 frames in all three games, Pitfall's loading scene
included (it ran 1.9M), and no re-anchors. **This changes what is heard:**
music in SMW and Joe & Mac 2 played at twice its tempo relative to the game
and now plays in step with it.

Then the catch-up interval: with the SPC no longer ahead, catching it up
every 16,384 master clocks was 22 runs a frame, each a change of working set.
`APUFLUSH=400000` (more than a field) leaves the port reads and the frame's
end; the state hashes are the same as with 16,384 in all three games (SMW
29 frames, Joe & Mac 2 59, Pitfall 97 to frame 5760).

| ms a frame (ares) | before | flush before the count | and once a field |
|---|---|---|---|
| SMW | 61.4 | 52.7 | 52.5 |
| Joe & Mac 2 | 47.8 | 39.1 | 38.0 |
| Pitfall, play | 35.8 | 38.1 | 37.2 |
| Pitfall, loading (two bins) | 244 / 228 | 224 / 228 | 222 / 226 |

Pitfall's play is 1.4 ms slower than with the SPC a frame early: its port
reads then found the answer already there and now wait for it, as the
console does.

**What the sound side costs now** (PC samples of the CPU phase, 40 frames
of play): Joe & Mac 2 34% of the phase (about 9 ms), SMW 23% (about 10 ms).
Of the sound side: the SPC's translated code 40% / 32%, the DSP front end
(`dsp_fe_run`) 24% / 23%, the run loop (`apu_runCycles_native`) 5% / 7%,
interpreted SPC instructions 2% / 5%, and the rest in pieces of 1 to 4%
(the translator's edge and front-end tests, port and RAM access functions,
timers). The translated code is about 0.7 us an SPC instruction, some 65
host cycles: the next thing to look at, with the front end's 2.2 ms.

**Per-instruction follow-up (same day, Joe & Mac 2, ares).** The driver has
no idle loop: all 17,088 cycles a frame execute, and its busiest loop
copies a register table to the S-DSP (~70 writes a frame; every $F2/$F3
access ends the block and calls C). The front end is asked after every
sample edge (533 a frame) and decodes one block per entry (~180 a frame,
2.3-2.7 ms: ~1,300 CPU cycles a decode). Two opt-in experiments measured
the hand-over:

| Build | Frame (1300-2620) |
|---|---|
| default | 38.02 ms |
| `SNESRECOMP_FE_EDGE_FLAG` (exact: the edge says whether the front end has work) | 38.08 ms |
| + `SNESRECOMP_FE_LAG=64` (not exact: upper bound for batching the front end) | 37.30 ms |

So the calls themselves cost nothing measurable, and batching the front
end is worth at most ~0.8 ms here. An exact version (lag only while stores
avoid the pages the front end reads; off when echo writes overlap sample
data) is designed but not built: the bound is small for its risk.

**Follow-up results (same day).**
- One copy of each BRR block (`SNESRECOMP_FE_BLOCK_COPY=1` is the old
  path): exact (states and S-DSP marks: JM2 25/11, SMW 29/13; Pitfall not
  run), SMW 52.51 -> 52.41 ms, JM2 38.02 -> 37.96, Pitfall unchanged. The
  front end's cost is cold caches at entry, not the copies.
- Keeping $F2/$F3 accesses inside a block: rejected unbuilt. JM2 makes ~70
  DSP writes a frame; the saved exits are ~0.05 ms.
- The next-event division: left. A reciprocal needs 4 more bytes a voice,
  which moves the Apu's pinned data-cache positions, for ~0.06 ms.
- Layout retrained on the post-fix traces (seed 6; simulated misses SMW
  -1%, Pitfall play -33%, loading -6%, JM2 held out -8%): reverted.
  Measured SMW 52.41 -> 52.33, JM2 37.96 -> 37.26, Pitfall loading 222/226
  -> 219/222, but Pitfall play 37.16 -> 37.56 (frames 840-1680), against
  the simulator's prediction. One run each; the Pitfall difference is the
  size of the wobble seen before between layouts, so the simulator is not
  seeing what costs Pitfall play its time (likely data, not code).

## Where the 65816's time is now, and the port handshake (2026-11-29)

Measured with `-DN64_TIME_CATS -DN64_INTERP_REPORT -DN64_JIT_EXITS
-DN64_JIT_REPORT` (the buckets carry the timers' own cost; read them as
shares) and `-DN64_APU_PORTSTAT` (a plain build with three counters).

**Play: almost nothing is interpreted.** Instructions a frame, translated /
interpreted: Joe & Mac 2 3,900 / 20, Pitfall 4,000 / 64 (JSR (a,X) and what
follows a call or return), SMW runs compiled C. ms a frame by bucket:

| | interpreter loop | translated or compiled | SPC | I/O registers | beam |
|---|---|---|---|---|---|
| Joe & Mac 2 | 4.5 | 1.2 | 20.1 | 6.8 | 0.4 |
| Pitfall | 5.5 | 1.0 | 8.5 | 4.4 | 0.6 |
| SMW | 1.5-4.4 | 11-24 | 10-20 | 5-9 | 0.4 |

So in play the SPC and the I/O registers are the larger parts, not the
65816. The interpreter loop's share is its cost around the blocks (entry,
exit, the settle at an event, the waits' replay), not instructions it
interprets: Pitfall leaves a block 540 times a frame (310 by a branch out,
170 at an event, 60 at a block's end).

**Pitfall's loading scene (frames 600-780, about 380 ms a frame, 68 s in
all) is a byte-by-byte transfer to the SPC with a handshake on both
sides.** A frame of it: the 65816 reads a sound port 5,900 times, each
read catching the SPC up by about 50 master clocks (one SPC cycle or two);
the SPC reads a port 2,750 times and writes one 307 times (a byte each).
Every 65816 read ends its block (an access outside RAM and ROM drops the
event time: 354,534 of 359,648 event exits in 60 frames had no event), so
a poll is a round trip through the block's exit, the lean loop's settle,
the beam, the bus functions, the APU's catch-up and one or two SPC
instructions. That path is larger than the instruction cache: 300,000
instruction-cache misses a frame (about 167 ms on hardware) and 49,000
data misses. By bucket: interpreter loop 77-116 ms, SPC 77-91, beam 28-31,
for 15,000-17,000 loop iterations.

**Built: port polls replayed as the waits are (`PORTPOLL=1`, the default;
`SNESRECOMP_PORT_POLL_REPLAY`, interp_bridge.c; 0 is the reference).**
`bridge_wait_replay` runs a learned lap of a stable wait step by step with
each step's cost, the beam and the SPC's pending time. A lap whose only
reads outside RAM and ROM are sound ports is replayed the same way; at a
step that read a port the replay walks the beam and catches the SPC up to
that instant, as the read does, and looks at the ports: unchanged, the lap
goes on; changed, the replay leaves before that step and the run goes on
there. Exact because the SPC's catch-up runs to an absolute target of guest
time however it is sliced (`SNESRECOMP_LLE_APU_GUEST_TARGET`), and a read is
made at the clock of its instruction's start in the interpreter and in a
block alike: the SPC is caught up at the same instants as when every poll
is stepped (Pitfall's loading scene: the same 164,876 port reads, 18,441
writes and 354,507 catch-ups in 60 frames either way).

How a lap is found: the detector cannot (a port read moves the read epochs
every lap, and the other users of those epochs must keep seeing that), and
these waits are short (20 polls a byte), so there is no time for it. The
lean loop notes where the run stands after a step that read a port -- a
block leaves at once after such a step -- and the third time in a row at
one pc hands the run to the big loop, which records a lap from there on
trust: if the state does not come back with nothing but port reads in
between, the record is dropped and the steps simply ran as steps. A pc
whose lap closed is remembered (eight of them) and handed over at once
from then on: per byte, one poll in the block, one recorded, the rest
replayed (82% of the polls in that scene). Not used with a coprocessor, a
registered port observer, or before the SPC has guest time.

Measured (ares, ms a frame; the layout retrained with a trace of the
loading scene as a third training input, Joe & Mac 2 held out):

| | before | after |
|---|---|---|
| Pitfall, loading (two 60-frame bins) | 377 / 393 | 244 / 228 |
| Pitfall, play | 35.5 | 35.9 |
| SMW | 61.2 | 61.4 |
| Joe & Mac 2 | 49.4 | 49.0 |

Instruction-cache misses a frame in the loading scene: 300,000 -> 177,000
with the replay -> about 105,000 with the layout. State hashes (WRAM, ARAM,
DSP output) equal the reference build: Pitfall with `PORTPOLL=0` at every
sampled frame to 1080, through the loading scene; SMW and Joe & Mac 2
against their earlier runs. The 0.2 to 0.4 ms in SMW and Pitfall's play
is with fewer instruction-cache misses in every stage (SMW 1.72M -> 1.70M),
so it is not the code path; it is in the size of what unpinned data moves
between builds, and unexplained.

Left in that scene: the SPC is still caught up 5,900 times a frame, a cycle
or two at a time, and each catch-up costs far more than the cycles it runs
(the layers between the bridge and the SPC's loop). Either make a catch-up
of a few cycles cheap, or let the SPC run ahead to its next port access
while the 65816 is in a replayed poll (it cannot be affected by the 65816
until it reads a port, and the 65816 sees nothing until it writes one).

**Polls given up on for good (2026-12-23, `PORTRETRY=1`, the default).** In
today's build Pitfall's two loadings (frames 600-720 and 1800-1980) had
hardly any of this: a pc whose lap does not close the first time was never
tried again, and the main loop's poll (`$80FCD7`) failed its one try at
frame 29, long before the loading. With `PORTRETRY=1` such a pc is tried
again after 8 refusals, then 16, up to 4,096. A replay is not worth its
hand-over when waits are short, as in Super Mario World's upload at boot
(first form: 334 -> 374 ms a frame there), so each poll has a score, laps
replayed less 4 a hand-over, and goes back on the list when it falls to -32.

Run stage, ms a frame, 60-frame windows, translator, ares:

| window ending at | `PORTRETRY=0` | `PORTRETRY=1` |
|---|---|---|
| Pitfall 240 / 300 | 272.5 / 278.1 | 229.0 / 223.6 |
| Pitfall 660 / 720 | 252.1 / 307.2 | 209.3 / 259.8 |
| Pitfall 1860 / 1920 / 1980 | 207.8 / 343.3 / 134.4 | 175.0 / 282.7 / 126.2 |
| Pitfall 60 (boot) | 266.5 | 270.6 |
| SMW 60 / 120 (boot) | 333.6 / 50.6 | 337.4 / 51.2 |
| SMW 420 (a level load) | 30.2 | 32.8 |

In play the windows are within about 0.3 ms either way. Joe & Mac 2, first
form only: 214.9 -> 221.7 in its worst window (180), play unchanged.
State (sound and game RAM, S-DSP registers) equal to the reference: Pitfall
76 frames compared (to 2,250, both loadings), SMW and Joe & Mac 2 61 each
(to 1,800).

**What is left there** (PC samples, frames 640-655 with the retry, 24,638):
the SPC's own run about 33%, the layers that catch it up about 15%, the
replay and the loops around it about 28%, beam and bus about 10%. No one
function stands out (the largest is 11%): the cost is some 6,000 catch-ups
a frame of a cycle or two. So the next step is the second idea above: in a
replayed poll, let the SPC run ahead until it writes a port, and find by
its cycle the poll that sees it. Not started.

## 65816 JIT: a dense block form (owner 2026-11-24: try a prototype)

The JIT is as wide as the compiled C: 20 words a guest instruction (Joe &
Mac 2: 8,937 instructions, work 85,895, step end 27,492, branches 23,293,
transfers 23,063, tails 12,208, exit stubs 6,873). Census of what it
translates (`[jit816-census]`, instructions / words with the 4-word step
end; branches and transfers apart):

| operand | Joe & Mac 2 | words each | SMW |
|---|---|---|---|
| none (implied, accumulator) | 1,230 | 9.1 | 49 |
| immediate | 1,618 | 11.8 | 115 |
| direct page | 1,046 | 21.2 | 97 |
| direct page,X | 713 | 20.6 | 2 |
| abs below $2000 | 579 | 22.0 | 126 |
| abs elsewhere | 211 | 17.5 | 54 |
| abs,X / abs,Y | 495 | 25 | 5 |
| REP / SEP | 578 | 15.2 | 27 |
| push / pull | 350 | 20 | 36 |
| long in $7E/$7F | 21 | 20 | 10 |

A quarter (JM2) to 43% (SMW) of them address WRAM at an address known
when translated, given D = 0 and a data bank that mirrors WRAM's first
8 KB; with an 8-bit X, direct page,X is WRAM too, and pushes and pulls
with S inside page 1's neighbourhood.

Plan for the prototype, in the existing JIT, opt-in:
1. *The context in the block's key* (jit816_run computes it in C, so no
   guard code): D = 0, the data bank's class, stores plain
   (`cpu_wram_store_plain`), S in range. A block with TCD, PLD or PLB is
   not dense.
2. *Direct accesses* for those operands: `lui at / lbu` (the address is
   WRAM's, absolute), 6-9 words an instruction with what must stay exact:
   `g_open_bus` (one store), the write epoch (three words a store), the
   access's 8 clocks folded into the instruction's constant, and
   `cart->cpuBusAddress` left to the exit table (only SA-1 reads it, in C).
3. *One time test a block* instead of one an instruction: enter only if
   the block's longest path ends before `s_lean_event` (else the lean loop
   interprets up to the event, as it does today past one).
Projected for Joe & Mac 2: the non-branch instructions 16.5 -> about 7
words; everything 20 -> about 13, until branches (12 words each),
transfers and tails get the same treatment.

**Step 2 built (`JITDENSE=1`, opt-in, off by default; 2026-11-24).** The
context as bit 27 of the block's key, and direct loads and stores for
direct page, abs below $2000 and long $7E/$7F operands of the loads,
stores and read operations (not read-modify-write, pushes, pulls or
indexed forms yet). The bus address is left by a cold stub on the event
exit, and before the tail when the instruction is the block's last.
Exact: the torture ROM (seed 1, 460 sampled frames) and the three games'
state hashes, sync points and DSP marks.

| | dense instructions | words each (with the step end) | before |
|---|---|---|---|
| Joe & Mac 2 | 1,351 | 15.1 | 21.4 |
| Pitfall | 1,092 | 15.7 | 21.8 |
| SMW | 187 | 13.2 | 19.1 |

Not the 6-9 projected, and no faster (frame times within noise; Pitfall
makes 909 blocks where it made 631: the same code under both contexts).
The access itself is 2 words now; what is left around it is the
bookkeeping an instruction does one at a time: the clock (the ori of the
constant, the subtract, the count, the event test: 6 words), the bus
latch (1-2), a store's write count (3-4), then the operation. So the
order was wrong: step 3 is the step that matters, and it is wider than a
time test -- a block has to keep the clock, the latch and the write count
*per block* (known when translated, written where a block can leave or
call out), which is a different shape of block from the one the JIT
makes, not a mode of it. That is the next decision.

Guest registers and the FPU (owner's question): the FPU cannot do the
65816's arithmetic. Its registers hold the raw bits (which as floats are
denormals: the VR4300 traps on them), and add.d on converted values gives
no wrap at 8 or 16 bits, no carry, no AND/OR/shift, and nothing usable as
an address without converting back; add.d is 3 cycles against 1. What
removes the mfc1/mtc1 (15% of the words on the lines compiled code runs)
is keeping A, X and Y in general registers: inside a JIT block they
already are (s0, s5, s6); for the whole program it is task 20, three
callee-saved registers reserved with -ffixed as the FPU ones were (newlib
and libgcc rebuilt the same way).

## PPU (scene builder, `SCENE=1`)

**Waiting on the owner's console (ROMs sent 2026-11-24).** Each of the
three games twice: `*_pertile.z64` (HEAD with rsp_scene.S of f41d996: a
load a tile) and `*_groups.z64` (HEAD 5398ff2: groups of 8, four kept).
Built with `JIT816=1 RSPDSP_STREAM=1 SCENE=1 SPCDBT=1` (+ `CODECACHE=1`
SMW, `ROMPAGING=1` the others) and
`EXTRA_CFLAGS="-DN64_PRESENT_PROF -DN64_PRESENT_RDPWAIT"`, which waits for
the RDP every frame to read its counters (so slower than a normal build).
To read on the cyan status line, same scene in both ROMs of a game: `p`
RDP pipe busy and `t` TMEM busy, tenths of a ms a frame (0 in ares). The
expectation: `p` falls (SMW layer loads about 4.4 -> 1.6 ms by rdptest
page 6's figures), `t` may rise a little. A photo of SMW's world map in
the groups ROM also confirms it is drawn by the RDP now (PPU ms on the
yellow line; it was 166). What the answer decides: `p` still several ms ->
keep groups between commands (275 -> 193 loads in SMW), then overdraw;
`p` small -> the cost is the CPU's (the profile below).
The owner's hwtest photo of 2026-11-24 was v1 of that ROM: its test 2
"FAIL" is the known back-to-back quirk recorded on 2026-11-13, nothing new.

**Mode 7 (owner, 2026-11-24): done as a CPU-sampled plane row** (PPU_DESIGN.md,
"Mode 7"): Joe & Mac 2's scene 166 -> about 60 ms a frame, the picture
exact. Left: EXTBG, direct colour and mosaic lines; modes 2-6 (software
lines still); the sampler's 17 ms.

**Where the CPU's PPU time goes (SMW level, 2026-11-24; sampling profile by
phase, `PROFILE=1`, and ares's I-cache profile by stage).** The PPU stage
is the frame's raster replay, 224 times: journal -> registers
(`ppu_rasterApplyLine`, `ppu_write`), HDMA (`dma_doHdma`), the description
and the line (`n64_ppu_desc_line`, `n64_ppu_build_line`, `line_sprites`,
`clear_line`), and the software PPU's state-only line
(`PpuDrawVisibleLine`: the sprite range/time flags). In the profiling build
10.7 ms: replay and HDMA about 4.6, sprites about 2.5 (`line_sprites` 1.5),
description and build about 2.5. The present stage's 5.5 ms is a third
sound (`RtlRenderAudio` 1.3, `dsp_peek` 0.4) and 0.24 the status line's
text.

Part of that is not work. I-cache misses a frame (48 cycles each in ares,
so 1,953 misses are a millisecond):

| stage | misses/frame | ms |
|---|---|---|
| emulation | 35,682 | 18.3 |
| PPU | 3,147 | 1.6 |
| present | 1,584 | 0.8 |

and the largest are pairs of functions that call each other from the same
cache sets, each call evicting the other:

| pair | misses/frame | ms |
|---|---|---|
| `dsp_fe_run` / `apu_feBlock` | 2,866 | 1.5 |
| `PpuDrawVisibleLine` / `line_sprites` (/ `clear_line`: 231) | 1,790 | 0.9 |
| `apu_runCycles_native` / `spc_dbt_run` | 984 | 0.5 |
| `_interp_run_core` / `bridge_lean_run` | 656 | 0.3 |

(code-cache modules, on the heap, are 12,839 of the emulation stage's.)
icache_order.ld was trained before the JIT, the SPC translator, the tracker
and the scene: `apu_runCycles_native` has outgrown its gap, 52 of the 529
placed functions are no longer where planned, and none of the functions
above but two were ever placed. This is item 10 of the 65816 list (retrain,
"near the end"), now with a size: the pairs alone are 3.2 ms a frame, and
they are the engine's, not a game's.

**What the misses are made of (same build, a code-line trace of 60 frames
replayed offline; emulation stage, misses a frame).** Owner 2026-11-24: no
retrain; look for structural answers.

| | misses/frame |
|---|---|
| as linked (direct-mapped 16 KB) | 35,700: engine text 22,950, compiled game code 6,420, SPC translated code 5,570, 65816 JIT code 770 |
| the same trace in a fully associative 16 KB cache (what no placement beats) | 20,050: engine text 9,930, generated code 10,120 |
| engine text alone, fully associative | 6,520 |
| fully associative 32 KB / 64 KB | 14,300 / 10,460 |

- 44% of the misses are placement, 56% are capacity: the working set does
  not fit, whatever the layout. (PPU stage: 3,147 against a floor of 660,
  so there it is placement.)
- Generated code is visited 38,500 lines a frame and misses a quarter of
  them even in the ideal cache: it is long straight-line code run once a
  frame or once a burst (compiled game code: 256 KB touched in 60 frames,
  one miss per 2.1 line visits; SPC code one per 3.9).
- *Run it uncached?* No. Compiled game code out of the cache would remove
  9,600 misses (its own and those it causes), 0.46 M cycles, and fetch
  13,600 lines' instructions one memory access each.
- *Give generated code its own part of the cache?* No. Engine text folded
  into 12 KB: 48,800 misses; into 8 KB: 67,900. Keeping generated code off
  the sets of the hottest 64-320 engine lines: 34,600-40,200, no better
  than 35,700. Generated code is not what evicts the engine; the engine
  evicts itself.
- *Pack the hot engine functions into one block?* No gain with whole
  functions (16 KB of the hottest: 36,200). With only their hot lines
  (an ideal hot/cold split): 30,700.
- *Denser generated code?* Yes, the largest: the same trace with compiled
  game code and SPC code 4x denser, 25,500 (-5.2 ms); 8x, 21,700; SPC code
  alone 2x, 31,700. (Before the cost of whatever makes it denser: shared
  routines called instead of code inline.) A cold guest instruction costs
  more in misses than in execution, so for code run once a frame a call
  into a routine that is already in the cache beats inline code.

- *Run in "16 KB loops"?* Two forms, same trace. The sound side (SPC,
  tracker, their generated code) run once a frame after the 65816 side:
  32,700 (-8.5%; ideal cache 16,700). A kernel that is never evicted (the
  hottest 256-384 engine lines in their own sets, everything else confined
  to the rest): the kernel's misses go to 4-6 a frame and the total stays
  at 33,200-34,800. The hottest 8 KB of engine text takes 81% of the
  engine's line visits and is resident already; the misses are the tail,
  about 2,300 engine lines (opcode handlers of three 65816 interpreters
  and two SPC engines, register and DMA handlers) and 10,600 lines of
  generated code, each visited a few times a frame. The frame is one wide
  pass, not a loop; what narrows it is fewer bytes of host code per guest
  operation and fewer engines doing the same job.
- *How much layout moves the PPU stage, seen the same day:* its time in
  ordinary frames went 4.9 / 5.7 / 8.3 ms (Joe & Mac 2, Pitfall, SMW) ->
  5.5 / 6.0 / 8.8 -> 6.6 / 8.2 / 11.5 over builds whose changes were in
  the SPC translator and the JIT's counters, not the PPU. Packing the
  stage's hottest functions into one block by hand, in the simulator: 8
  functions in 16 KB take the stage from 3,145 misses to 1,768 and cost
  the other stages 3,270; 8 KB and 12 KB blocks make the stage itself
  worse (6,100 and 5,390). Where a block lands against everything else
  decides it -- what a trained layout settles and a hand rule does not.
- D-cache, same run: 23,250 misses a frame; `s_blue_stack` 17% and
  `s_host_stack` 7%, both at their tops, which are 256 KB apart and so on
  the same cache lines (to try: offset one by 4 KB).

Tools: ares's `ARES_ICTRACE` and n64/profile/icsim (the what-ifs above
were one-off simulators over the same trace, not kept).

*I-cache reference (pasted by the owner 2026-11-24 from an AI search
summary; kept for later, marked where we have not checked it ourselves).*
- Geometry (as we measure and as ares models it): 16 KB, direct-mapped,
  512 lines of 32 bytes (8 instructions); separate from the 8 KB D-cache.
  Index = address bits 5-13, so two addresses a multiple of 0x4000 apart
  share a line; bits 0-4 pick the instruction in the line.
- Virtually indexed, physically tagged (unchecked by us: a 2-entry
  instruction micro-TLB in front of the 32-entry TLB). KSEG0 and mapped
  addresses use the cache; KSEG1 does not.
- No coherency: the cache never notices RAM being written (by the CPU, a
  DMA or the D-cache). Whoever writes code flushes the D-cache and
  invalidates the I-cache lines (what both our translators do).
- CACHE operations on the I-cache: Index Invalidate (0x00), Index Load Tag
  (0x04, tag and valid bit to CP0 TagLo), Index Store Tag (0x08), Hit
  Invalidate (0x10), Fill (0x14: fetch a line without jumping to it; it
  blocks for as long as a miss would). Hit Write Back (0x18) also exists.
- Levers it lists, with what we know of each:
  - *Placement* (link order, padding, aligning hot loops to 32 bytes so
    they span the fewest lines): the layout work; 44% of our misses are
    placement, and packing whole hot functions did not help by itself.
  - *An evictor at target + N x 0x4000* replaces exactly the target's
    lines: of no use to us, but it is the mechanism of our ping-pong pairs.
  - *Stale lines*: code keeps running from the cache after the RAM under it
    is overwritten, for as long as nothing else uses those lines. So RAM
    under resident code could in principle be reused; nothing guarantees
    the lines stay, so not for anything that must be exact.
  - *TLB aliasing*: with 4 KB pages, address bits 12-13 come from the page
    number, so one physical page can sit at any of four cache positions,
    chosen at run time. Our what-ifs say a fixed split of the cache
    between kinds of code costs more than it saves; this is the tool if a
    finer rule is ever found. Mapped code needs TLB entries (32, shared
    with ROM paging) and a TLB miss costs far more than a cache miss.

*A second summary (owner, 2026-11-25), on build-to-build layout noise.*
Its premise is a hot set that fits beside everything else: pin 12-16 KB of
routines and keep all other code off their lines. Ours does not fit (the
emulation stage misses 20,055 lines a frame even with a fully associative
cache), so the pinning schemes come out as the fixed split the what-ifs
already rejected. What it adds:
- *Three ways to keep other code off chosen lines:* holes in the link
  layout (other code skips the same 12 KB of every 16 KB), TLB page
  colours (as above), and filling a buffer's lines with `CACHE Fill` and
  never running anything else at those indices. All three are the split.
- *`CACHE Fill` before a loop* saves the first pass's misses only; ours
  are steady-state.
- *`-falign-functions=32` with `-ffunction-sections`:* a function starts
  on a line, so an edit elsewhere cannot change how it straddles lines.
  It costs up to 28 bytes a function, and capacity is 56% of our misses;
  `icache_order.ld` already fixes the placed functions' addresses and
  `check_placement.py` warns when one moves. Worth one measurement on the
  placed set only (aligning what the order file lists), since that is
  where the 8.3 -> 11.5 ms swing of the PPU stage came from.
- *Wrong for this CPU:* it says the VR4300 has performance counters. It
  has none; Count (and ares's profiler) is what there is.
- *A candidate it suggests without saying so:* code we place at run time
  -- the code-cache modules, the SPC translator's cache, the 65816 JIT's
  -- gets its cache index from the address we load it at, with no TLB.
  **Tried the same day and rejected** (`n64/profile/icsim/icplace.c`
  replays a trace with chosen units moved; SMW, 60 frames, I-cache misses
  of the emulation stage):

  | placement | misses | |
  |---|---|---|
  | as loaded | 2,399,000 | |
  | best offset for each of the 60 units most involved, searched on the same frames | -12% | a ceiling: fitted to the frames and to the game |
  | every module where the fixed code's heat under it is least, heat measured on another window | -6 to -9% | game-agnostic: the heat is the engine's, and it holds across windows |
  | the same, also spreading modules apart from each other | 0 to -1% | few modules are hot together; stacking them on the cold lines is right |
  | only the 16 / 64 modules that ran most (92 / 293 KB) | -2% / -4% | the gain is spread thin |
  | gap-free: 1 to 16 open regions filled front to back, a module to the coolest next position | 0 to -3%, as random | packed solid, modules cover every line whatever the order |
  | the SPC and JIT buffers rotated to their best start | -4% | fitted to SMW; "keep the first N lines off the heat" gave 0 or worse |

  At 48 cycles a miss the game-agnostic row is 1 to 2 ms of a 60 ms frame,
  and only for a title with the code cache. It needs each module at a
  position of its choice, which leaves gaps, and there is no memory for
  gaps: SMW keeps 417 modules (1,108 KB) resident and the heap had about
  1,150 KB for them. A prototype (a PC-sampling timer for the heat, an
  allocator choosing positions in 64 KB chunks) ran out of room 41 times,
  the cache shrank to 497 KB, and a frame went from 55 ms to over 300.
  Without the gaps there is no gain. So: not without the memory-budget
  work, and then for a percent or two. The prototype is not in the tree.

**Instruction-cache layout: pinned harder and retrained (2026-11-25).**
Three things let a build's code land on other cache lines than the ones
`icache_order.ld` was trained for, and all three had happened:

| what moved | why | now |
|---|---|---|
| 57 of the 529 placed functions | 21 had outgrown their slots (`n64_ppu_build_line` 6,368 bytes in 2,880) and pushed their followers | each slot is the function's largest size in any training build plus 12% (`icache_trg.py --slack`); `check_placement.py` names the function and the slot, and `PLACEMENT_STRICT=1` stops the build |
| hot functions never placed (`dsp_fe_run`, `apu_feBlock`, `n64_ppu_desc_line`, `line_sprites`, `bridge_lean_run`) | newer than the training, or in a section not named after the symbol (`.text.unlikely.*`, a renamed copy) | retrained; a function is placed by the section at its address, whatever its name (654 placed, 99.5% of the graph weight) |
| the 65816 JIT's and the SPC translator's code, and code-cache modules | the two buffers are `.bss` arrays and moved with every change in program size; the heap anchor was modulo 8 KB, so a program 8 KB larger put every module on the other half of the 16 KB cache | both arrays aligned to 16 KB; `heap_anchor` modulo 16 KB |

The third was the large one and the reason builds differed by many
milliseconds "by accident": the trainer treats run-time code as fixed
where the trace saw it, and it was not fixed. A layout trained before the
change predicted 0.71M misses for Pitfall and the build took 3.33M; after
it, prediction and build agree (SMW 1,814,665 / 1,811,916, Pitfall 654,493
/ 715,784, Joe & Mac 2 1,393,706 / 1,398,229).

ares, same frames, old layout (shifted, as every recent build was) against
the retrained one (JIT816, SPCDBT, RSPDSP_STREAM, SCENE; ms a frame as run
+ PPU + present, and I-cache misses in a 60-frame window):

| Game | Before | After | Misses before | after |
|---|---|---|---|---|
| SMW | 59.7 + 6.6 + 4.6 = 70.9 | 55.8 + 6.3 + 4.6 = 66.6 | 2.38M | 1.81M |
| Pitfall | 68.2 + 6.6 + 2.9 = 77.7 | 61.8 + 5.2 + 2.8 = 69.8 | 4.87M | 0.72M |
| Joe & Mac 2 (held out) | 36.8 + 6.7 + 8.5 = 52.0 | 35.7 + 5.2 + 8.5 = 49.4 | 1.70M | 1.40M |

Cost: 115 KB of RAM for SMW (.text 1,278 -> 1,392 KB: gaps and the growth
room), and up to 16 KB before each of the two aligned arrays. The PPU test
ROM and the JIT torture ROM are unchanged by it.

To retrain (when `check_placement.py` reports a shift, or hot code is new):
build the training games with `-DN64_DCPROF=<first frame>`, run each in
ares with `ARES_ICTRACE=<file>` for a 60-frame code-line trace, then

    python3 profile/icache_sweep.py -o icache_order.ld \
        --train smw.elf smw.map smw.trace --train pit.elf pit.map pit.trace \
        --held jm2.elf jm2.map jm2.trace

which runs seeds 0-7, scores each in `icsim` on the training traces only
and installs the best (geometric mean against the best seen per game).
Rebuild and confirm in ares. The layout is trained on the configuration
above; another one (no scene, no JIT) links with one to three functions
reported as moved, since their sizes differ. What is still not pinned: functions outside
the placed set (0.5% of the weight) follow in link order, and a code-cache
module's address still depends on the order modules were loaded in.

**Functions that became hot since: put into the layout's gaps
(2026-12-25).** Twelve functions that run often had no place in
`icache_order.ld`, so every change moved them, now and then onto other hot
code: `bridge_jit_event_update`, `snes_advance_master_cycles`, the front
end's `apu_feCatchUp`, `apu_feStore`, `apu_feLagAllowed` and
`apu_feWalkStore`, `ppu_write_raw`, `spc_read_`, `snes_writeReg_raw`, and,
busy while a game starts, `snes_catchupApu`, `apu_runCycles` and
`snes_readReg_raw`. `profile/icache_fill.py` gives such functions a place in
the gaps the layout has anyway (378 KB of them): nothing placed before
moves, and no RAM is used.

ares, default build, same frames in play, run stage; three builds without
the places, which behave the same and differ by where the link put things:

| Game | Without | With | Faster in |
|---|---|---|---|
| SMW | 28.89-29.40 ms | 27.61 | 60 of 60 windows |
| Joe & Mac 2 | 17.85-18.29 | 17.42 | 54 of 54 |
| Pitfall | 21.48-21.56 | 20.91 | 44 of 44 |

State equal to the reference at every frame compared (534, 641, 795).

A first version was chosen from traces of play only. It made the first
seconds, while the sound driver is sent over, up to 22% slower in Joe &
Mac 2 and Pitfall (273 -> 334 ms a frame). Traces of the first 60 frames now
count too, at a quarter of the weight, and the start is no slower than
before in any window of the three games (Pitfall, frames 50-180:
131-143 -> 129 ms).

How far it holds for another game: the search was repeated with each game
left out. Simulated instruction-cache misses of the game left out, in play:
SMW -7.1%, Joe & Mac 2 -6.5%, Pitfall **+7.8%**; at the start -7.7%, -34.7%,
-18.6%. So for a game that is not one of the three it is likely to help and
may cost: a game's own hot code is not in the layout, and what it needs is a
layout made with the game ([TODO.md](TODO.md), section 7).

To place more (after `profile/icache_fill.py ... --list` shows them):

    python3 profile/icache_fill.py icache_order.ld -o icache_order.ld \
        --build smw.elf smw.map smw.trace --build ... \
        --light smw_start.elf smw_start.map smw_start.trace --light ... \
        --place FUNCTION ...

It takes seconds: `icsim/icpos` finds the misses for all 512 positions of a
function in one pass over the trace (0.07 s for 8.5 million entries; the
same numbers as replaying the trace 512 times, 10 s).

**Data cache: a profile, two structural collisions, pinning from two
games (2026-11-27).** ares's data-cache profile of SMW's level: 21,900
misses a frame, about 9.8 ms of a 66 ms frame at the EverDrive's 42
cycles a miss. By owner: APU state 14%, PPU state 12%, the two stacks
11%, the DSP front end's block 4%, code-cache bookkeeping 4%. Two pairs
of cache lines were evicting each other on every use:

| pair | misses a frame | fix |
|---|---|---|
| the PPU's write counters / the widescreen shadow's layer state, on every VRAM byte | 2,030 | the shadow is told of a store only once a layer has been registered (`g_ws_shadow_any`; never on the N64) |
| `Ppu.vramDirty` (the struct's last words) / the DMA channels storing to VRAM | 1,370 | `vramDirty` sits beside `vramWriteCount`, which the same store writes |

`dcache_order.py` now merges profiles of several builds by variable name
(`--also`, each profile weighted equally), keeps the block placed by hand
(`--keep`) and can start at a chosen cache position (`--start`).
`data_order.ld` is regenerated from SMW and Pitfall (196 variables, 4 KB
of positions). A candidate that kept clear of the hot stack frames
(`--start 0x1820 --budget 2016`) was slower in SMW and regressed Joe &
Mac 2 by 0.6 ms: not used.

ares, same frames, before -> after (with the PPU-stage changes of the
same day; ms a frame as run + PPU + present):

| Game | Before | After |
|---|---|---|
| SMW | 55.8 + 6.3 + 4.6 = 66.6 | 51.9 + 5.5 + 4.6 = 61.9 |
| Pitfall | 61.8 + 5.2 + 2.8 = 69.8 | 60.9 + 5.1 + 2.8 = 68.8 |
| Joe & Mac 2 (not in the profiles) | 35.7 + 5.2 + 8.5 = 49.4 | 35.2 + 5.1 + 8.4 = 48.8 |

**The APU's fields against the SPC's own RAM (2026-11-28).** `Apu.ram` is
64 KB, eight data caches long, and so are the port queue and the DSP log
after it, so every hot field behind the RAM (cycle counter, ports, timers,
the DSP registers, the front end: 0x2B0 bytes in three places) sat on the
cache lines of SPC addresses $0000-$02AF, the zero page and the stack
page: 900 to 1,600 misses a frame in each of the three games. A pad after
the RAM moves them (`Apu.cachePad`; a second pad at the end keeps the
struct's length modulo 8 KB, so nothing allocated after it moves; the
save-state bytes are the same, written as two blocks). Where to matters:

| pad | SMW | Joe & Mac 2 | Pitfall play | Pitfall loading (two 60-frame bins) |
|---|---|---|---|---|
| none | 61.92 | 49.96 | 35.99 | 370 / 386 |
| 0x800 (cold SPC RAM, by the profiles) | 61.53 | 49.33 | 35.99 | 406 / 420 |
| 0x1d20 | 61.16 | 49.37 | 35.53 | 365 / 383 |

0x800 put the fields at cache positions 0x1a0-0x450, on the pinned
statics the same code uses (`s_apu_pending_master`, `s_producer`): in
Pitfall's loading scene, where the CPU waits on the APU, 20,000 more
misses a frame. 0x1d20 puts them at 0x16c0-0x196f, the one band that is
above both stacks' hot frames (0xb30-0x1690), below the SPC's zero page
(0x19a0 on) and off the pinned statics (0-0x1000). Data misses a frame:
SMW 16,372 -> 14,928, Joe & Mac 2 15,700 -> 14,801, Pitfall's loading
scene 93,201 -> 48,763. State hashes (WRAM, ARAM, DSP output) of SMW equal
the build before.

The map of cache positions this now rests on (8 KB): pinned statics 0 to
0x1000 (with the opcode tables placed by hand at 0x100-0xaff), the host
and guest-CPU stacks' hot frames 0xb30-0x1690 (`N64_STACK_COLOR` 0x1820,
both stacks), `Snes`, the SPC and DMA structs 0x1468-0x1690, the first two
pages of WRAM 0x14a0-0x16a0 (by link order: not pinned), the APU's fields
0x16c0-0x1970, the SPC's zero and stack pages 0x19a0-0x1ba0. What
overlaps: the stacks with each other, with WRAM's direct and stack pages
and with `Snes` (about 800 misses a frame in SMW). ares's data trace
(`ARES_DCTRACE`) records misses only in this build, so `dcache_sim` cannot
replay other positions: each candidate is a build and a run.

Left in the profile: in Pitfall, one line of the guest-CPU stack against
the ROM page the game's hot loop is on (3,160 misses a frame, 1.4 ms: any
hot guest code whose address modulo 8 KB falls in the stack's band does
this; the cure is fewer hot stack lines in the interpreter, not a
position); a stack line against the first words of `Snes`
(470 misses a frame), a stack line against libdragon's low-priority
queue state (260), and the APU and PPU structs' own spread. To profile:
build with `-DN64_DCPROF=<first frame>`; ares writes `dcprof.txt`
(`profile/ares-dcache-profiler.patch`).

See `PPU_DESIGN.md` ("Step 4: the scene builder", "The RSP must never wait
on the RDP mid-command").

1. **Hardware RDP and RSP time.** Measure present on the EverDrive with
   `SCENE=1` against the planes; ares models neither unit's time.
2. **Clip-to-black coverage.** Find a scene that clips main pixels to black
   through the colour window and check it with RENDER=2.
3. **Mid-frame VRAM or OAM changes.** The scene draws from one VRAM
   snapshot per frame; sprites use OAM as of the frame's first scene line
   (later lines fall back after a change). BG layers have no such check: a
   frame that writes VRAM in a mid-frame forced blank draws its earlier
   lines from the later VRAM.
0. **Present no longer waits for the RDP (2026-11-24, `N64_PRESENT_ASYNC`).**
   `n64_ppu_draw_and_show` ended in `rdpq_detach_wait`, only to draw the
   status text on the finished frame and show it: 7 to 12 ms a frame of the
   CPU standing still (70% of the present phase by PC samples). Now the
   status line is the frame's last rectangles (a small RGBA16 texture), the
   RDP's completion callback shows the frame, and `n64_ppu_present_sync`
   waits for that callback just before the next frame is built -- the first
   point where anything the queued commands read (planes, TLUTs, the VRAM
   snapshot) is written again. So the next frame's emulation runs while the
   last one is drawn, with no second copy of anything; the frame-late
   pipeline (`N64_PIPELINE`) is off with it. In ares the wait at that point
   is 0 to 2 us a frame. With a word-wise compare for the per-line "same as
   the line above?" questions (`n64_mem_eq`: newlib's memcmp goes byte by
   byte), ms a frame, run + ppu + present:

   | | before | now |
   |---|---|---|
   | Joe & Mac 2 | 34.1 + 6.2 + 11.1 = 51.5 | 33.0 + 4.9 + 4.1 = 42.1 |
   | Pitfall | 37.1 + 6.8 + 9.5 = 53.5 | 34.3 + 5.7 + 2.7 = 42.8 |
   | SMW | 59.2 + 12.3 + 18.5 = 90.0 | 60.0 + 8.3 + 7.1 = 75.4 |

   Exact on the three games (emulation is untouched; picture and status
   line checked by screenshot). RENDER=2 and `N64_PRESENT_RDPWAIT` keep
   the wait. **To confirm on the EverDrive:** ares does not model the RDP's
   time, so there the wait before building may be more than nothing; the
   log line `[present] waited ...` says how much.
   **Looked at after it, 2026-11-24, and left:**
   - *Software lines.* `N64PPU_WHY_LOG` on the three games' measured play:
     all 224 lines of every frame are RDP lines (Joe & Mac 2 has two
     60-frame stretches of mode 7, nothing else). No line falls back for
     colour maths *in those windows* -- but they do not reach SMW's world
     map, which is the known consumer (PPU_DESIGN.md: mode 1, main
     BG1+BG3+OBJ, sub BG2, `cgwsel 03`, `cgadsub 30`: plain add, no halving,
     for the backdrop and sprite palettes 4-7; all of it software lines,
     166 ms a frame on the console). The backdrop part is a palette. The
     sprite part is an add of two pictures, which the hardware page shows
     is exact on the RDP only below a sum of 47 of 31.
     **First step done (2026-11-24), exact:** when OBJ is the only
     main-screen layer with maths, only sprites of palettes 4-7 take it,
     so a line with none in range has no such pixel and is an RDP line
     (`objmath_line`, n64_ppu_build.c; the lines that do hold one stay
     software lines). The map as a new game shows it has none: 224 RDP
     lines, and in ares 253 ms a frame (run 45, PPU 180, present 28)
     becomes 60 (45, 10.4, 5.0). To get there unattended:
     `-DN64_INPUT_SCRIPT -DN64_INPUT_SCRIPT_MASK=1 -DN64_INPUT_SCRIPT_TO=1400`
     (the confirm button every 64 frames: title, file, players, the intro
     scene's message; the map from frame 1461), and `-DN64_WATCH_WRAM=0x100`
     logs the game's mode byte to tune such a script. Start as well pauses
     the intro scene and never leaves it.
     Still software in SMW's first minute: the title's opening (3 s:
     backdrop maths with OBJ on the subscreen, `N64PPU_WHY_SUB_OBJ`) and
     the mosaic fades.
     Half-add against a composed subscreen has no consumer yet. It is also not one pass: with a subscreen pixel the
     SNES halves, without one it adds the fixed colour unhalved, so the RDP
     needs a per-pixel mask -- a Z-buffer as mask (subscreen pixels marked;
     decal compare draws on them, ordinary compare off them; front-to-back
     with "covered" as a third value) is the design to test on an rdptest
     page when a game needs it.
   - *1-cycle mode for flipped tiles.* Its first reason was a smaller cache
     to keep two copies of; nothing is kept twice now. What is left is
     192 KB (the mirrored halves of the 2bpp and 4bpp caches) against 9%
     more RDP time and new conversion and scene microcode. Worth it when
     memory is what is short.
   - *What page 6 was for* (plan of 2026-11-20: "many tiles per load, and
     whether to retire the planes"): a tile layer costs the RDP 5.4 ms with
     a load per tile -- what the scene did -- and 3.1 ms with 32 tiles to a
     load. **Done (2026-11-24), as four groups of 8:** the scene microcode
     loads tiles in aligned groups of 8 (512 bytes) and keeps four groups
     in TMEM, the least recently used replaced (`Tile_slot`,
     rsp_scene.S). Counted with `-DN64_SCENE_LOADSTAT` (loads a frame,
     gameplay windows):

     | | tiles = loads before | one group of 32 | 2 x 16 | **4 x 8** | 8 x 4 |
     |---|---|---|---|---|---|
     | Joe & Mac 2 | 702 | 134 | 122 | **133** | 171 |
     | Pitfall | 1052 | 232 | 205 | **229** | 310 |
     | SMW | 1661 | 663 | 391 | **275** | 283 |

     One 32-tile group -- the page's variant C -- would have been slower
     than a load a tile: the games' tile rows jump between groups, and the
     page's TMEM counter (0.4 ms for 57 KB whichever way it is cut) says a
     load's time follows its bytes, about 7 us a KB beside at most 2.6 us
     a load. By those figures SMW's layer loads go from about 4.4 ms of RDP
     time a frame to 1.6, Pitfall's 2.8 to 1.3, Joe & Mac 2's 1.9 to 0.8
     (ares does not time the RDP; the owner's console decides). Pictures
     against the software renderer (RENDER=2): no frame differs in any of
     the three. A plane layer is cheaper still for the RDP (1.5 ms) but is
     built by the RSP and issued by the CPU, so the planes are not retired
     on RDP time alone.
   - *The PPU phase* is 5 to 8 ms: sprite evaluation for the range and
     time-over flags, HDMA transfers, the description's copies. No single
     part stands out any more.
4. **Double-buffered tile caches and TLUTs**, so the next frame's sync never
   waits for the RDP (`rdpq_fence`) and TLUT slots are never rewritten
   while the RDP may read them; frame pacing in Green; an RDP watchdog.
5. **Math and black TLUTs on the RSP** (260 us of CPU a frame in SMW's
   attract demo).
6. **Modes 2-7** in the scene (software lines today). Big tiles are done
   (2026-11-20): four cache tiles per tilemap entry.
   **Layer colour maths:** the fixed-colour case is done through palettes
   (`tl_fix`, `N64PPU_SCENE_TL_FIXED`), checked by RENDER=2 only on Joe &
   Mac 2's white flash (add, no halving, all layers). Subtract, halving, a
   colour window and the OBJ palette 0-3 exemption are coded but no test
   game shows them: write a generated-scene check. Layer maths with a
   composed subscreen still falls back (needs two colours per pixel; see
   rdptest page 5 on hardware).
7. **Sprite fallback lines.** Lines with range or time over, or a front
   sprite of lower priority overlapping one of higher priority, use the
   planes. An exact per-pixel answer on the RDP is still to design.

## The layout made by the build (`LAYOUT=1`, the default; 2026-12-25)

`icache_order.ld` fixes an order of functions and pads between them. When one
grows, all after it move; and its padding costs RAM. What matters is only
where a function lies modulo the cache's 16 KB, so that is what is kept now:

- `icache_pos.txt`: for each of some 520 hot runtime functions its line (0-511) in
  the cache; `@end 228`, the line where Tier 1's code begins after them.
- `profile/layout_pack.py`, at each build: takes the sizes the functions have
  in this build, puts them one after another at their lines and fills the
  gaps with functions that are not hot. About 0.4 KB stays empty.
  `LAYOUT=0` links `icache_order.ld` as before.

The lines were found by `profile/icsim/icopt.c` from cache-line traces of the
three games, with the lifted driver and with the translator, in play and
while loading: each function in turn goes where the traces miss least.

**Not placed:** the game's own sound-driver routines. Their names are
addresses in one game's driver, so a place for them means a profile of that
game, which a build does not have.

**A game it was not made with.** The search repeated with one game left out;
simulated instruction-cache misses of that game against `icache_order.ld`
(which had been made with it):

| Left out | Play, lifted | Play, translator | Starting, lifted | Starting, translator |
|---|---|---|---|---|
| SMW | +2.9% | +4.9% | -17.2% | -34.5% |
| Joe & Mac 2 | -7.8% | -13.6% | -72.7% | -77.4% |
| Pitfall | +0.7% | -9.5% | -26.8% | -16.8% |

So another game's start should gain, and its play be about as before.

**The layout alone** (the translator, `LAYOUT=0` to `1`, run stage in play):
SMW -5.2%, Joe & Mac 2 -5.8%, Pitfall -3.0%.

To make it again (after hot code changes): trace each game (`TESTING.md`,
instruction-cache profiler), write a CONFIG as `icopt.c`'s head describes,
with `start` lines from `icache_pos.txt`, and run

    cc -O2 -o icopt profile/icsim/icopt.c -lpthread && ./icopt CONFIG OUT

then check each game in ares: the simulator sees instruction misses only.


## The sound driver's place, and new positions (2026-12-27)

**The sound driver was filler.** `layout_pack.py` filled the gaps between
placed functions with any function that had no place, and that included the
game's sound driver as C, 90-140 KB that runs all the time. So its functions
lay somewhere else in every build, and two builds could differ by 0.5 ms a
frame in Joe & Mac 2's quiet scenes for that alone. It also spoiled the
search: the positions were found for a driver that then moved. Now
`spc_hle_driver.o:*` in `icache_pos.txt` keeps the driver together, at a fixed
line, in whatever build and game. `memset` (newlib, a member without a section
of its own name) can be placed too; it fell on `ppu_runLineState`.

**New positions,** by `icopt` from traces of the build with the driver fixed:
11 windows in the search, 5 only looked at. The simulated miss rate is lower
than the build before in all 16. In ares, all three
games, against the build before (`4f7b8c3`), 60-frame windows:

| | Run stage after frame 480 | Frame | Largest gain | Slower windows |
|---|---|---|---|---|
| SMW | -3.5% | -2.3% | start: 233.2 to 199.9 ms | none above 0.4 ms |
| Joe & Mac 2 | -0.8% | -0.5% | loading: 152.9 to 139.3 ms | six, by 0.3 to 0.5 ms |
| Pitfall | -10.2% | -8.4% | loading: 104.7 to 60.6 ms | none above 0.4 ms |

State: no frame differs (SMW 207 frames compared, Joe & Mac 2 278, Pitfall
113).

**Which windows are traced matters.** A first search without Joe & Mac 2's
first two windows made them 33 and 8 ms slower: during the sound upload every
write goes `bridge_lean_run`, `bridge_bus_write`, `bridge_apu_flush`,
`apu_runCycles_native`, and no other traced window does that, so it had put them on
each other. Trace a start, a sound upload, a loading screen, a quiet scene and
play of every game.

**Tried and not kept: the call graph in place of traces.** A penalty in the
search for each function lying on one it calls (931 calls, two strengths), and
for chains of calls up to six deep (7,432 pairs, less for each step, three
strengths).
With that upload window left out, all of them still gave it 12 to 31 times its
misses: the graph says who can call whom, not which loop runs.

`profile/window_cmp.py` and the profilers name windows differently: "1020" in
the log is frames 960-1020, `ARES_ICPROF_FROM=1020` begins at 1020.

**Tried and removed: JIT blocks off the register-read functions**
(2026-12-27). `snes_readReg`, `bridge_reg_read`, `cpu_read8`,
`ReadRegOpenBus` and `cart_note_cpu_bus` (77 lines) were put together at the
cache's end and the JIT kept its blocks off those lines, as it does for its
shared routines, with the positions found again for that. Against the
positions above: every start slower (SMW 60 +15.6%, 240 +16.5%; Pitfall 60
+6.0%), most of Pitfall's loading windows +4 to +6%, play about the same (run after frame 480:
SMW +0.5%, Joe & Mac 2 -1.2%, Pitfall -0.2%). The clash it was
for, a hot block on `bridge_reg_read`, had gone with the new positions, and
77 lines that nothing else may use cost more than the clashes that were left.

## Data at its cache positions (2026-12-28)

**What was wrong.** Of the data-cache misses in traces of 14 windows of the
three games, 17 to 24% were the runtime's own variables putting each other
out, and another 11 to 31% variables and the two stacks. Both are ours to
place. The hand-made order of the large ones left most places to chance, and
the emulated machine's structures (`Snes`, `Cpu`, `Apu`, `Ppu` ...) came from
the heap, so where they lay moved whenever the size of `.bss` did.

**Now:** `profile/data_pack.py` does for `.bss` and `.rodata` what
`layout_pack.py` does for code: each hot variable or table at its line in
`dcache_pos.txt`, cold ones in the gaps. The machine's structures are statics
(`runner/src/snes/machine_static.h`; a second machine, as in the tests, still
comes from the heap), so they have lines too. The positions and the colours
of the two stacks were found together, by `icopt` with its new `data` line
(16-byte lines), then again on a trace of the build that came of it.
`LAYOUT=0` keeps the hand-made order (`data_order_big.ld`). The small
variables (`.sdata`, `.sbss`) are still in `data_order.ld`, in one run.

In ares, all three games, against the build before (`45d30a6`):

| | Run stage after frame 480 | Frame | Loading and starts, run stage |
|---|---|---|---|
| SMW | -4.8% | -5.2% | 60: 199.9 to 192.4 ms |
| Joe & Mac 2 | -1.0% | -2.1% | 60: 111.2 to 100.7; 180: 139.3 to 129.1 |
| Pitfall | -4.6% | -4.5% | 720: 179.8 to 168.0; 1920: 194.8 to 182.8 |

One window is slower by more than 0.15 ms: SMW 2040, +0.55 ms in the run
stage (its frame is 0.65 ms faster).

**Why not the data cache's half for the runtime** (4 KB kept free of the
game's RAM by mapping it around): on the same traces its best case removed 19
to 38% of the misses, and the placement 29 to 54% in windows left out of the
search, with no mapping. The two could be added; not tried.

State: no frame differs (SMW 207 frames compared, Joe & Mac 2 307, Pitfall
187). The C and Python tests pass.

## The sound CPU runs ahead in a port poll (2026-12-28)

**What was wrong.** While a game sends data to the sound CPU, its 65816 loop
reads a sound port until the SPC answers. `PORTPOLL` replays such a wait
without stepping it, but still caught the SPC up at every poll: thousands of
switches a frame between the two, a few SPC instructions each.

**Now (`PORTAHEAD=1`; 0 is the reference):**

- While the 65816 waits in such a loop it writes nothing, so the SPC cannot
  be given anything new. It runs ahead (`rtl_apu_run_ahead`, up to 4,096 of
  its cycles) and stops at the instruction that changes a port the loop
  polls. Polls before that instant are known to see nothing, and whole laps
  are skipped.
- A two-instruction poll (read, branch) seen once is not stepped again at the
  next wait: its lap is rebuilt from the registers and the ports
  (`bridge_port_memo_lap`).

In ares, all three games, against the build before (`a965b66`):

| | Run stage after frame 480 | Frame | Loading and starts, run stage |
|---|---|---|---|
| SMW | +0.2% | +0.1% | 60: 192.4 to 180.1 ms; 240: 38.1 to 35.0 |
| Joe & Mac 2 | -3.6% | -0.2% | 180: 129.1 to 105.9; 240: 118.5 to 86.8 |
| Pitfall | -7.8% | -5.9% | 120 and 180: 87.8 to 4.1; 240: 149.5 to 90.3; 720: 168.0 to 138.7; 1920: 182.8 to 150.4 |

Fourteen SMW windows after frame 480 are slower by 0.15 to 0.8 ms in the run
stage (1440 the most), and one of Joe & Mac 2's by 0.5 ms; these are of the
size a change of layout makes.

**The positions were found again, on whole windows.** The code that grew
made Pitfall windows without a wait 5 to 16% slower. A first new search made
some of them worse (360 +38%, 600 +26%, 780 +30%, 1800 +27%; SMW 60 +22%)
although it promised a gain in 360: its traces held 25 million line entries,
the first part of windows of up to 75 million, and in the rest a different
JIT block was the hot one and lay on `bridge_reg_read`. **Trace whole
windows**, not their beginning (up to 160 million entries), and take the ones
that got slower into the search.

SMW's start had a second cause: a lap taken from memory saves nothing by
itself, but was scored as one saved, so loops not worth replaying were kept.

**Tried and not kept:** JIT blocks that read a hardware register kept off
`jit_rd8`, `bridge_reg_read` and `cpu_read8_hwreg` only. The hot block moved
onto `snes_readReg` instead: Pitfall 360 still +30%, SMW's play +2.1%.

**What is left of loading** is about 350 waits a game frame in Pitfall, one a
byte, each some 2,000 cache lines and 470 instruction misses.
`[spcdbt] SPC cycles` used to count the cycles asked for, not those run; fixed.

State: no frame differs (SMW 207 frames compared, Joe & Mac 2 307, Pitfall
187). The C tests (with 12,436 random run-aheads against the
reference, 3,027 of them stopped by a changed port) and the Python tests pass.

## The layout searched once more (2026-12-31)

With the recompilers, Tier 1, the JIT, widescreen and HD Mode 7 gone, the positions
of code and variables were searched again, once, as decided on 2026-12-30: from every
game's boot, loading and play.

**Samples of the whole run, not whole windows.** The older traces were of chosen
windows, and a list broke what they did not show. Now ares writes a short burst
at even steps from power-on to frame 1900 (70,000 line fetches of every 900,000,
100,000 data accesses of every 2,000,000; both profiler patches have it), so no
stretch of that is left out. Every second burst is searched; the others only
score the result.

**A start anywhere is better than today's list.** Searches begun from random
positions ended lower than those begun from the list in use, and a second round
from the best one with 10 to 15% of it moved, lower again.
`profile/layout_search.py` does all of this, for code and for variables.

**300 functions, not 463.** 522 functions gave the same times within 0.15 ms in play
(Pitfall's boot and loading 0.7 less) and left 181 KB of gaps; 300 leave 0.2 KB.

Whole frame, ms, ares; before is `2a5bbbf`:

| | Before | Code | Code and variables |
|---|---:|---:|---:|
| Super Mario World, boot (to 120) | 80.1 | 71.8 | 65.4 |
| start (180 to 480) | 33.0 | 32.1 | 30.9 |
| play (8 windows) | 18.80 | 18.31 | 17.70 |
| Joe & Mac 2, boot | 56.1 | 47.1 | 33.8 |
| start | 41.5 | 37.7 | 35.2 |
| play (15) | 17.24 | 17.14 | 16.97 |
| Pitfall, boot | 57.7 | 53.9 | 38.2 |
| start | 44.6 | 41.2 | 35.7 |
| loading (2) | 75.4 | 64.1 | 57.4 |
| play (10) | 18.06 | 17.76 | 17.50 |

No window is slower by more than 0.02 ms. The variables' old list was made when `Ppu`
was some 115 KB larger, which is part of what they gain.

**A game the search has not seen.** Searched without one game's traces and scored
on that game (misses, simulated, against the build before):

| Left out | Code: boot, start, play, loading | Variables: the same |
|---|---|---|
| Super Mario World | -8%, +5%, +3% | -32%, -9%, -3% |
| Joe & Mac 2 | -42%, -15%, -10% | -73%, -23%, -13% |
| Pitfall | **+100%**, +26%, +7%, -13% | -88%, -50%, -14%, -46% |

The list before had seen all three, so about even in play is good; Pitfall's boot
is the warning. A new game may start slowly until its traces are in a search.
Not measured in ares.

State: no frame differs (SMW 207 frames compared, Joe & Mac 2 307, Pitfall 187).
Not run on the console.
