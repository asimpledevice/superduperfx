# Lifting translator for the 65816 (design draft, 2026-12-10)

Status (2026-12-13): no longer design only. The lifter
(`runner/src/snes/lift816.c`, `tools/n64/lift/lift_test.c`) and Tier 1 with
whole-program passes 1 to 8 are built and tested ([TIER1_C.md](TIER1_C.md);
`tests/run_c_tests.sh`, "lifter against interp816" and "Tier 1 optimizer
and C back end against interp816"). The console's own lifting stages
(`JITLIFT`, "Progress" below) were built and then removed on 2026-12-12.
Loop passes are deferred. The rest of this page is the design as written.

Status at writing (2026-12-10): design only. Nothing here is built. Numbers marked "measured" come
from `docs/n64/CPU_REGISTERS.md` and `docs/n64/CPU_INVENTORY.md`; the rest
are estimates and say so.

Applies to the HLE draft (`HLEDRAFT=1`), where the 65816 costs no clock.
The exact build and its translator are unchanged.

## Why

The current translator (`runner/src/snes/jit816.inc`) turns each 65816
instruction straight into a fixed MIPS template. A template cannot know
what comes after it, so every instruction computes every flag, merges 8-bit
results into A, and leaves its state in canonical 65816 form. Every
instruction is also an entry point, and blocks are at most 32 instructions,
so the state must be canonical almost everywhere anyway.

Measured word census of translated code (SMW, 24 blocks, 310 instructions,
2,904 words, about 9.4 words per 65816 instruction):

| Part | Words per instruction |
|---|---|
| The work itself | 4.57 |
| N/Z form | 0.96 |
| Step count | 0.95 |
| Exit stubs | 0.72 |
| FPU moves | 0.46 |
| 8-bit A merge | 0.44 |
| Write epoch | 0.40 |
| Carry by full subtract | 0.32 |
| Flag tests | 0.28 |
| Copies, masks | 0.26 |

About half of the translated code is bookkeeping for the 65816's form, not
the game's work. The VR4300 has no flags and 64-bit registers. A 65816 flag
is a value the MIPS code would have to ask for, and a 65816 multi-byte add
is one MIPS add. The lifting translator emits MIPS shaped by what the code
computes, and builds the 65816's form only where something can see it.

Illustration (an estimate, not measured): a sprite-movement routine in SMW
is 31 instructions that together do `position += speed * 16` on a 24-bit
fixed-point position kept in three byte tables. The templates make roughly
290 words of it. Written by hand for the VR4300 it is about 20.

## Vocabulary

| Term | Meaning here |
|---|---|
| Guest / host | The 65816 (and SNES) / the VR4300 (and N64) |
| Template translation | Each guest instruction to a fixed host sequence (today's translator) |
| Lifting | Turning guest instructions into what they do, written as IR |
| IR | Intermediate representation: a short list of simple operations on named values |
| SSA | Static single assignment: every IR value is written once and has its own name |
| Lowering | IR to MIPS: instruction selection and register allocation |
| Region | The unit the lifting translator works on: a function body, a loop, or a run of blocks, larger than today's 32-instruction block |
| Sync point | A place where guest state must be complete and canonical (exits, calls into C that read it, interrupt points, unknown callers) |
| Materialize | Build the canonical guest form (P as a byte, A with B, and so on) from the values the IR kept |
| Liveness | Whether a value is read before it is overwritten or reaches a sync point |
| Peephole rule | A rewrite of a short known sequence into a shorter equivalent |
| Tiered translation | A quick plain translation first, a slower optimized one for code that runs often |

## Pipeline

### The recomp pipeline (owner direction, 2026-12-12)

```
SNES ROM -> superset disassembly -> code lifting -> Tier 1 / Tier 2+

Tier 1  -> IR optimization -> lowering to C -> GCC (MIPS) -> baked into the shipped N64 ROM
Tier 2+ -> hints and metadata that are cheap for the recomp to find and
           expensive for the JIT, so the JIT does as little as possible
           when it translates that code
```

Tier 1 is code the coverage runs executed; Tier 2+ is everything else
([COVERAGE_RECOVERY.md](COVERAGE_RECOVERY.md)). (These tiers name classes
of code. The "tier one" and "tier two" below are the console translator's
two translations, template and lifting.) The IR, lifter and evaluator are
shared by the recomp and the JIT; Tier 1's lowering is a C back end of the
same IR. The JIT and the interpreter stay the reference, and the C tier is
a build flag (HLE policy).

Step 1, the C back end on the host, is in [TIER1_C.md](TIER1_C.md). It is
checked against the evaluator and interp816, and it gives the size of all of
Tier 1 as VR4300 code. The whole-program builder and passes 1 to 8 below are
built there too (2026-12-12), each behind its switch, each with a planted
error that is shown to fail.

### Inside the console translator

```
65816 bytes --decode--> instructions --lift--> IR --optimize--> IR --lower--> MIPS
```

Tier one is today's template translator, unchanged. It stays the first
translation of all code and, with the interpreter, the LLE reference for
the HLE policy. Tier two, the lifting translator, takes regions that tier
one has seen run often and replaces their entry in the block tables.

## The IR

A flat array of operations in SSA form, built per region. Each 65816
instruction lifts to several operations, one per effect. `ADC $14EC,X` in
8-bit mode, for example:

```
a   = and   A, 0xFF
m   = ld8   wram, 0x14EC + X
s   = add   a, m, C
res = and   s, 0xFF
C1  = shr   s, 8
V1  = ovf8  a, m, res
N1  = shr   res, 7
Z1  = eq0   res
A1  = merge8 A, res          ; B kept
```

Rules:

- **Flags are separate values.** There is no P register in the IR. P is
  packed only at a sync point or for `PHP`.
- **Widths are known at lift time.** A region is lifted for one M/X/E state
  at its entry, as blocks are keyed today. `REP`/`SEP` with a constant
  operand change the state for the rest of the region; anything else ends
  it.
- **D and DB are region constants** when the region's key fixes them, as
  today; `TCD`, `PLD`, `PLB` end the region or fall back to a run-time
  value.
- **Memory operations carry a class**, decided at lift time from the
  address: plain WRAM (provable, for example `abs,X` with 8-bit X inside a
  WRAM window), ROM, or unknown (I/O, pointers, anything not provable).
  Only plain WRAM and ROM operations may be moved, merged or removed.
  Unknown ones keep their count and order and go through the bus as today.
- **Sync points are operations** (`sync`) that read every guest value.
  Liveness treats them as readers of everything.

Size: a region of a few hundred guest instructions lifts to roughly a
thousand IR operations. Fixed-size arrays, no allocation per operation.

## Passes

All linear or close to it; nothing here needs a general compiler.

1. **Constant and copy propagation (forward).** `CLC` makes C a constant 0,
   `LDY #0` makes Y a constant, transfers become copies.
2. **Store-to-load forwarding (forward).** A load of a plain-WRAM address
   just stored to uses the stored value. This removes the stack round trip
   of `PHP` ... `PLP` and `PHA` ... `PLA` from the values (the stores stay;
   see Exactness).
3. **Common loads.** A second load of the same plain-WRAM or ROM address
   with no store in between reuses the first.
4. **Combining rules.** Algebraic rewrites on the IR: four `shl 1` to one
   `shl 4`; a compare whose flags are read only by the next branch to a
   fused compare-and-branch; an 8-bit add whose carry-in is the previous
   add's carry-out, on neighbouring bytes of one number, to one wider add;
   sign extension by `CMP #$08`/`ORA #$F0`/`DEY`-style sequences to a
   sign-extending load. Each rule is game-agnostic and has its own planted
   error.
5. **Dead code elimination (backward).** Remove operations whose values are
   never read before a sync point. Most N, Z and V values, most 8-bit
   merges, carries out of shifts.
6. **Lowering.** Instruction selection (`beq`/`bne` for equality, `sltu` or
   `sltiu` and a branch for unsigned order, `bltz`/`bgez` for sign, `lb`
   for sign-extended bytes, `addiu`/`andi`/`ori` with immediates), then
   register allocation by linear scan over the region's MIPS registers.
   Values live across a call into C are spilled around it.

Passes 1 to 6 are linear and local: none of them sees a loop as a whole.
Tier 1 code compiled at recomp time can also afford loop passes. These need
loop analysis (back edges, dominators, induction variables), which SSA makes
direct: a counter is one value merging its start and its previous value plus
a step at the loop head.

7. **Loop passes (recomp time only).**
   *Deferred (owner, 2026-12-11)* until longer play shows loops that
   matter; see the loop census in [COVERAGE_RECOVERY.md](COVERAGE_RECOVERY.md).
   Clear/copy recognition must handle strided fills (sprite-table clears).
   - *Register promotion.* Guest A, X, Y and RAM counters stay in VR4300
     registers for the whole loop and are written back on exit. The loop
     head only tests whether an interrupt is pending; a cold stub writes the
     exact 65816 state back and takes the interrupt. Exact state is needed
     only when an interrupt is actually taken.
   - *Invariant hoisting.* Width checks, D and DB setup and fixed address
     arithmetic move above the loop.
   - *Index strength reduction.* `X*2` plus a table base becomes a pointer
     that steps each pass.
   - *Clear and copy recognition.* A loop whose counter, bound and store
     range are known (SMW's start-up clear of $0000-$1FFF, for example)
     becomes 8-byte `sd` stores, if the range is plain WRAM, touches no I/O
     and does not overlap the stack, and the exit values of A, X, Y and the
     flags are rebuilt exactly. MVN/MVP are the same case.
   - *Unrolling, rarely.* Loops stay loops by default. Unroll by 2 to 4 only
     when the body is a few MIPS instructions, the profile shows high pass
     counts, and the result stays within about two 32-byte icache lines.
   - *No loop fission by default.* Splitting a loop needs proof that the
     halves are independent, keeps I/O writes in order, and must run as one
     unit with no interrupt test inside (an NMI could otherwise see a state
     the original never produces). Use it only where a hardware measurement
     shows a gain. Hot/cold splitting and profile-ordered layout are the
     main icache levers.

## Whole-program passes (recomp time)

Owner direction, 2026-12-11: these are standard compiler practice and are
adopted as design, not gated on measurement. Each has its own build-time
off switch (on by default once built, like a compiler's optimization flags)
so any one can be disabled to troubleshoot; off restores the plain
translation. Each switch is validated like a combining rule: equal results
on and off, and a planted error that is shown to fail. Start with 1 to 3;
they compound (known widths and banks enable memory classes, which make
flag liveness pay).

They apply to Tier 1 code (code the coverage runs executed; see
[COVERAGE_RECOVERY.md](COVERAGE_RECOVERY.md)), which the recomper can
analyze as a whole program with execution profiles. Every fact is a guarded
hint: a block checks what it assumed at entry and falls back to the JIT.

| # | Pass | Off switch | What it does |
|---|---|---|---|
| 1 | Width and bank facts | `OPT_STATE_FACTS` | Propagate M, X, E, D (decimal), DB and the direct page register through the call graph from what callers pass and what the runs observed. Fixed widths remove width checks and two-width code; a known DB or D turns absolute and direct-page operands into fixed addresses. Entry guard on the facts used. |
| 2 | Memory classes | `OPT_MEM_CLASS` | With fixed addresses, classify each access as WRAM, ROM, I/O or SRAM. WRAM becomes plain loads and stores on its RDRAM copy (no bus call). ROM is immutable, so a ROM read at a constant address folds to its value at recomp time (constant-index table lookups become constants). I/O keeps its exact order and side effects. |
| 3 | Interprocedural flag liveness | `OPT_IPA_FLAGS` | Dead code elimination stops at calls and returns today. With every caller known, flags (N, Z, C, V) a routine leaves are computed only if some caller reads them; the same for A's high byte (B) and other outputs. Unknown callers (JIT code, interrupt entries) count as readers unless the JIT honors the same summary. |
| 4 | Native call and return | `OPT_NATIVE_CALL` | JSR/JSL and RTS/RTL become `jal`/`jr`. The 65816 return address is still written to its stack (exactness); the return checks the stack still holds the expected address and falls back if not (routines that consume their return address, such as inline-table dispatchers). |
| 5 | Jump-table resolution | `OPT_DISPATCH` | Indirect jumps whose targets are all Tier 1 become a native table or compare chain, hottest targets first, with a fallback for any other target. Covers inline-table dispatchers and bytecode interpreters' handler tables. |
| 6 | Inlining small leaves | `OPT_INLINE` | Short routines without calls are copied into callers; the call, return and stack traffic go, and passes 1 to 3 see across the join. The original entry stays for other callers. |
| 7 | Global redundancy | `OPT_GVN` | Value numbering across a routine: repeated loads with no store between, recomputed values. Decimal-mode checks vanish where D is known clear; 8-bit operations skip merging B where B is dead. |
| 8 | Profile layout | `OPT_LAYOUT` | Hot/cold splitting and placement ordered by calls and execution counts, so a frame's hot code covers few icache lines. |
| 9 | Loop passes | (pass 7 above) | Deferred. |

### One system with the JIT

The recomper and the JIT are designed together, not in isolation
(owner direction, 2026-12-11):

- **Shared facts.** The recomper emits its summaries (per-routine width,
  bank and direct-page facts, flag outputs read by callers, entry map,
  jump-table targets, Tier 2 likely entries) as a table in the build. The
  JIT reads it, so code it translates later starts from the same facts and
  honors the same summaries when it calls into or is called from Tier 1.
- **Shared conventions.** Guest registers and flags have the same homes at
  every sync point on both sides; a handoff in either direction is a jump.
- **Guards fall back to the JIT,** and the JIT can hand a block it has
  translated back to precompiled code at any Tier 1 entry.
- **Summaries are contracts.** If a summary says callers never read a
  routine's carry, the JIT must not either, or it must call a variant that
  produces it. Violations are caught by the planted-error checks.

## Regions, entries and sync points

The passes only pay where sync points are rare. Today every instruction is
an entry (returns, holds and chaining resume anywhere) and blocks end at
every branch out, call and return.

A region:

- has a small set of **entries**: its start, the return addresses of the
  calls inside it, and branch targets reached from outside. A jump to any
  other address inside the region gets a separate tier-one block, as a
  misaligned return does today.
- **materializes on exits only, in cold stubs.** The main path keeps values
  in MIPS registers; each exit stub packs P, merges A, writes A/X/Y/S back,
  and adds the owed step count.
- **takes interrupts only at chosen points** (region entries and loop
  heads), as the draft already decides where interrupts are taken. No
  fused group straddles one.
- **calls C for unknown memory** with the guest values that C can read
  (the bus may read none of A/X/Y/P; the interrupt and hold paths read all
  of them, through a materializing stub).
- **counts steps** once per path through the region (as `JITSRUN` does per
  straight run), so the step count stays exact.

## Exactness

The draft's checks compare game RAM, sound RAM, S-DSP output, pictures and
the step count per frame. The lifting translator must keep them equal to
tier one. Consequences:

- **Stack writes stay.** `PHP`, `PHA`, `JSR` and friends write bytes below
  the stack pointer that are often never read again, but they are RAM.
  Keeping them means the P byte at each `PHP` is built, so the N, V and Z
  values it holds are live there. Dropping such writes would be a
  documented minute difference under the HLE policy and is the owner's
  decision, not assumed here.
- **Registers at returns to unknown callers** are materialized unless the
  region includes the caller.
- **Unknown-class memory operations** are not merged, moved or removed.
- **Decimal mode**: tier one leaves ADC/SBC in decimal mode to the
  interpreter; tier two does the same (a region is lifted for D = 0 and
  ends at `SED`).

## Assumptions: safe, unsafe, and guarded

Reference for 65816 behaviour: Eyes and Lichty, *Programming the 65816*
(WDC edition), chapters 4 and 16 (native and emulation mode), 7 and 11
(addressing modes and their wraparound), 9 (arithmetic, compares, decimal
mode), 18 (each instruction's flag effects: the lifter's specification).
SNES behaviour (memory map, I/O, DMA) is not in that book.

### Safe because the guest is a 65816

- Every instruction's flag effects are defined exactly, so a flag shown
  dead by liveness can be dropped.
- The M/X widths are known at translate time where `REP`/`SEP` take
  constants (the case in practice; a region ends otherwise).
- The wraparound rules are exact: absolute indexed crosses into the next
  bank past $FFFF, direct page indexed wraps in bank 0, emulation mode
  wraps in the page. Where the translator can show a boundary cannot be
  reached (`abs,X` with 8-bit X and a base that leaves room), the address is
  plain arithmetic; otherwise it keeps the full form.
- ROM code never changes; only code run from RAM needs invalidation.
- Games run in native mode after boot. The lifter covers native mode only;
  emulation mode stays with tier one and the interpreter.
- Not a shortcut: on the 65816, N, V and Z are valid in decimal mode (on
  the 6502 they are not), so decimal ADC/SBC stay exact, with the
  interpreter.

### Safe because of how the draft runs the machine

The 65816 executes one instruction at a time, but the SNES around it does
not (SPC700, PPU, self-changing registers, interrupts, coprocessors). In
the draft, the SPC700 catches up only at port accesses, DMA starts only at
a write to its register, and interrupts are taken only at chosen points.
So between two sync points, plain WRAM changes only through the translated
code. That allows:

- keeping WRAM variables in MIPS registers within a region, written back
  at the next sync point;
- store-to-load forwarding, and reordering or merging plain-WRAM stores (a
  single core needs no memory barriers);
- interrupts at region entries and loop heads only.

Not plain memory, so none of the above applies: I/O addresses (`$21xx`,
`$40xx`-`$43xx`), memory shared with a coprocessor (SA-1, SuperFX), and
any address the translator cannot classify. Mirrors (bank $00 $0000-$1FFF
is $7E:0000-$1FFF) are converted to one canonical address before
forwarding, or aliasing is missed.

### Safe because the host is the VR4300

- 64-bit registers: carry chains become one add; flags are bits of a
  result.
- 32 registers: room for A, X, Y, the WRAM base, the direct-page base and
  cached variables.
- The 16 KB instruction cache: shorter code also means fewer misses (the
  Pitfall 512 KB finding was cache conflicts), so size is a target along
  with instruction count.
- Limit: the SNES is little-endian, the VR4300 here big-endian and
  strict about halfword alignment. Merging byte loads into wider loads
  rarely pays; merging byte arithmetic into wider arithmetic does.
- One host only: fixed register conventions and VR4300 instructions, no
  portability layer (AGENTS.md).

### Unsafe assumptions

- **Entries only at instruction starts.** Games jump into the operand of
  an instruction (the `BIT`-skip idiom) and read different instructions
  there. Any entry address must work (a separate tier-one block, as now).
- **`RTS`/`RTL` return to the caller.** Games push an address and return
  to jump, pull the return address to read inline data (jump tables after
  a `JSR`), or drop it to return two levels. A predicted return target is
  checked, never assumed.
- **I/O reads are pure.** Reading `$4210` clears the NMI flag, `$2137`
  latches the beam position.

### Guards

Speculation with guards: assume a fact, check it once at the region's
entry, and leave for tier one (deoptimize) when it is false. Candidates:
D and DB equal to the values seen when the region was made, S inside low
WRAM, the M/X/E state, a predicted return address. Today's blocks already
key on widths and D; regions extend the same idea.

## Validation

As for every translator stage so far:

- Three games (SMW, JM2, Pitfall) equal per frame to tier one, with
  `N64_STATE_HASH` and `N64_STATE_STEPS`.
- The differential torture ROM (`n64/tools/jit816_torture.sh`) with I/O and
  with the `--ind` form, equal to tier one.
- A planted error per combining rule and per pass, shown to fail.
- Timing: `$V/cmpw.py`-style windows (a session scratch script; the
  committed equivalent is `n64/profile/window_cmp.py`, TESTING.md) against a freshly built baseline,
  "run" µs per frame, in ares; whole-title cost before any default change.
- No game may regress; gains elsewhere do not offset a regression.

## Costs and limits

- **Translation time** on the VR4300. Tier two runs only for hot regions;
  the budget per region and the hotness threshold are to be measured. For
  scale, Pitfall spends about 1.6% of its run time translating today
  (measured).
- **Code size.** Tier-two code should be smaller than tier one's, but both
  live in the code buffer until tier one's copy is collected. Dedicated
  memory-budget work is deferred by the owner; this design does not change
  the buffer size.
- **Complexity.** A second translator to keep correct. Tier one and the
  interpreter remain the references.

## First measurements (before building)

1. **Used entries.** How many of the per-instruction entries are ever
   entered (`kJitUsed` already marks them), per game. This sizes the cost
   of restricting entries.
2. **Dead flags and merges.** From a trace, how many computed N, Z, C, V
   values and 8-bit A merges are overwritten before being read or reaching
   an exit, per game, for today's blocks and for whole functions. This
   gives the upper bound of passes 1-5.
3. **Region shape.** Typical size of hot functions and loops, and how
   often their bodies call into C (unknown memory), per game.

If these show little value, stop here (AGENTS.md: reject proposals that
show no value).

## Staged plan (if the measurements justify it)

1. IR, lifter and lowering for straight-line code inside today's blocks,
   with entries restricted to used ones; no combining rules. Check equal,
   time.
2. Liveness and dead code elimination; compare-and-branch fusion.
3. Regions across branches and loops; cold exit stubs.
4. Combining rules, one at a time, each with its planted error.
4a. Whole-program passes 1 to 3 (state facts, memory classes, flag
   liveness), then 4 to 8, each behind its off switch, with the shared
   facts table the JIT reads.
5. Tiering policy (when to retranslate) tuned per game, measured whole.

Each stage is a build flag (off is tier one only), checked and timed on
its own, in the order above.

## Progress (2026-12-11)

**Removed 2026-12-12 (owner decision).** The JIT's lifting stages below
showed no value that could be measured apart from code placement, and
Tier 1 (`TIER1_C.md`) now does this work ahead of time. The switch,
`jit816_lift.inc` and `tools/n64/lift/lower_test.c` are gone; the lifter
and `lift_test` stay, since Tier 1 is built on them. The record below is
kept as history.

Build flag `JITLIFT` (HLE draft only; 0 is the reference):

| Level | What it adds |
|---|---|
| 1 | runs of two or more register/immediate instructions lifted and lowered as one piece; only a run's first instruction stays an entry |
| 2 | a run of one or more with the conditional branch after it (the branch tests the run's value); flag liveness through the block's branches |
| 2 + rules | constant folding, ADDI/ANDI chains, OR of two masks of one value, `sltiu` compares, value numbering, A/X/Y computed straight into their homes |
| 3 | flags read only where a fused branch leaves the block (out of it, or a loop's laps) written on that way out, not on every pass |
| 4 | in dense blocks, loads, stores and read-modify-writes of plain WRAM inside runs: `lbu`/`sb` at the host address, the write count added once a run |

Checks, each with a planted error shown to fail (plants 31 to 36; the
lifter's dense rules, plant 4 in `lift_test`):

- Host: `tools/n64/lift/lower_test` runs the lowered MIPS words in a small
  interpreter against the IR evaluator, 100,000 to 200,000 random runs per
  register configuration, and every run SMW logged (`--dump`) from 20
  random states. 0 failures; each plant fails thousands.
- ares: per-frame WRAM/ARAM/DSP/picture hashes and step counts equal to
  the reference for SMW, JM2 and Pitfall (with and without the carry and
  N/Z registers); the JIT torture ROM passes for several seeds and fails
  with each plant.

Timing (whole run, µs per sampled window, ares):

| Game | off | 1 | 2 |
|---|---|---|---|
| SMW | 26,447 | +2.8% | +3.6% |
| JM2 | 13,298 | 0% | +0.6% |
| Pitfall | 16,099 | −0.6% | −0.8% |

**These timings are mostly layout, not lifting.** ares times a binary
the same on every run (two runs of one build agree to the microsecond),
so any difference between builds is real, and layout is one of them.
Linking the lift code moves about 400 other functions; with lifting
switched off as the game runs (`N64_LIFT_AB=1`, the same binary), SMW's
SPC emulation still takes about 500 us a frame more than the reference
build's (8,933 against 8,418) and its 65816 code about 220 us less.
Lifting itself, on against off in that binary, changed SMW's 65816 time
by 0.1% at level 2. Padding the text at one place with 4 to 27 KB did not
move the SPC time: the cost is in which functions move, not how far.
Lifting is timed from now on as `N64_LIFT_AB=0` against `=1`.

Step 3's exit write-backs are checked by the host test only: with plant
34 (none written) SMW, Pitfall and the torture ROM stay exact, because
the code where a branch leaves rewrites those flags before it reads them.

The default stays 0. What the SMW logs show:

- Most runs end at a branch out of the block, so every flag was written
  back on every pass; level 3 moves those writes onto the way out.
- The SMW block total grew 4.7% at level 1: blocks requested at an
  instruction inside a lowered run (no longer an entry) are translated
  again from there. The counter `[jit816-mid]` (with `N64_LIFT_DUMP`)
  measures it; the proposed fix is to split the containing block at that
  instruction when it is asked for.

### Step 4 (level 4, 2026-12-11)

WRAM loads, stores and read-modify-writes inside runs, in dense blocks
and in dense forms only (`jit_dense_one_base`), with store-to-load
forwarding inside a run. What it took to make it exact:

- **No event test inside a lowered run.** A lowered run's WRAM access
  had kept the template's event test; an exit there had the interpreter
  run the rest of the run again (SMW and JM2 WRAM differed from frame 1).
  Its instructions are now `notest` like the run's other instructions.
- **First visit to an instruction inside a lowered run.** Such an
  instruction has no entry. Without lifting it would have been an entry of
  the block it is in, run on the first visit; with lifting the console
  waited for a second visit to make a block there. SMW's NMI wait
  (`LDA $10 / BEQ`, re-entered at the branch after the handler) then
  spent its first wait partly interpreted, and its step count was 14 low
  from frame 1 on (found by bisecting the lowerings: the 75th). The keys of
  instructions inside lowered runs are now kept (`s_jl_mid`, 512 slots,
  2 KB), and a first visit to one makes its block at once. A key lost to
  another in its slot only costs the old extra visit.

Checks: WRAM, ARAM, DSP and picture hashes and step counts equal to the
reference on every frame for SMW, JM2 and Pitfall, at levels 3 and 4,
with and without the carry and N/Z registers; torture seeds 9 to 14 pass.
Plants 35 to 37 fail the host test (thousands of runs); 36 and 37 are not
reached by the games or the torture ROM.

Making blocks is the cost. One lowering took about 650 us on the
console at first (lifting about 110 of it, rewriting most of the rest);
placing the lowering's state by data-cache index (it had thrashed with
the lifted operations, 8 KB direct-mapped) and the dense-only rule
brought it to about 400 (SMW 403, JM2 363, Pitfall 423 us). A run's IR
is about 85 operations for 3.5 instructions, over half of them constants
and register inputs. Only about a quarter of SMW's lowerings repeat an
earlier one, so remembering lowered runs would save little.

Timing, lifting on against off in the same binary (`N64_LIFT_AB`),
total / 65816 time:

| Game | total | 65816 |
|---|---|---|
| SMW | −1.9% | −1.2% |
| JM2 | −0.5% | +6.3% |
| Pitfall | −1.3% | −2.4% |

The totals move by about 2% between runs of different builds, so they
show no measured gain. JM2's 65816 time is 5 to 6% worse with lifting in
every run (block making), a regression that keeps the default at 0.
Removing the console's lowering cost for code the coverage runs found
(Tier 1, lifted at recomp time) is the direction this points to.

Where SMW's CPU phase goes at level 4 (sampling profile, frames 250 to
350): translated 65816 code 22%, the lean loop between blocks 11%, making
blocks about 8% (lowering 4%, translating 2%, lifting and cache writes the
rest), `jit_find` 3%, the event update 3%; the SPC side most of the rest.
Lifting can only shrink the first share. JM2's profile, lifting on against
off: its translated 65816 code 5% fewer samples, the SPC's translated code
7.5% more, 0.6% more in all -- an instruction-cache interaction, not
slower lifted code.

## Instruction scope

The 65816 has 256 opcodes, all defined (no illegal opcodes), from 92
mnemonics and 24 addressing modes; the M and X flags make many of them
8- or 16-bit, and emulation mode (E) changes the stack and some widths.
Tier one translates 243 of the 256 opcodes (2026-12-10). The 13 it leaves
to the interpreter: `BRK`, `COP`, `RTI`, `WAI`, `STP`, `WDM`, `XCE`,
`MVN`, `MVP`, `PEA`, `PEI`, `PER`, `BRL`. Decimal-mode ADC/SBC are also
the interpreter's. The lifting translator needs the same coverage as tier
one at first; it lifts per operation and mode, so its lifter is a table of
roughly 50 operation kinds times the addressing modes, not 256 cases.
