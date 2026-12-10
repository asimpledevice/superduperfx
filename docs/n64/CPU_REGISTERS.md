# 65816 registers and flags in translated code: mimic, do not emulate

Status: design, 2026-12-10. Nothing here is built yet.

The owner's aim: get the 65816's results without paying, at every
instruction, for keeping its registers and flags in their exact form. The
SPC700 translator already works this way (`docs/n64/SPC_TRANSLATOR.md`:
guest registers in host registers, written back only when changed, N and Z
kept lazily). This note applies the same idea to the 65816 translator
(`runner/src/snes/jit816.inc`).

## The rule

Inside a translated block, every 65816 value is kept in whatever form the
MIPS produced it in. It is turned into the exact 65816 form only where
something can look at it: a way out of the block (to the interpreter, to C,
to an interrupt, at the frame's end), an instruction that reads the whole
status register (PHP, REP/SEP, XCE, RTI's partner BRK), or a width change.
The translator knows the block's widths (they are in its key) and the
order of its instructions, so it can decide each form when it makes the
block, not at run time.

This is an exact-core change, not an HLE: everything a game, the
interpreter or a C function can see stays bit-exact. Each part keeps
today's form as its build-time reference.

## What the current form costs (measured)

`N64_JIT_DUMP=1500`, SMW (draft defaults), 24 blocks made after the first
1,500: 310 instructions, 2,904 words. Words in each instruction's own code,
by purpose:

| Purpose | Words per 65816 instruction | Share |
|---|---|---|
| The work itself (addresses, loads, stores, arithmetic, branches) | 4.57 | 49% |
| N and Z put into their exact form (`andi`, `sll` into a3) | 0.96 | 10% |
| Step count (`addiu s1,s1,1` after every instruction) | 0.95 | 10% |
| Exit stubs (only run when leaving) | 0.72 | 8% |
| Moves to and from FPU registers (C, V, P, D) | 0.46 | 5% |
| 8-bit A merged into 16-bit A (`andi s0,0xff00`, `or`) | 0.44 | 5% |
| Write epoch (a 64-bit counter in memory, `ld`/`daddiu`/`sd` per store) | 0.40 | 4% |
| Carry by a full subtract (`xori`, `addu`, `addiu`, `srl`) | 0.32 | 3% |
| Branch tests unpacking N/Z | 0.28 | 3% |
| Copies and width masks of A, X, Y | 0.26 | 3% |

Leaving out the exit stubs (not run on the straight path), about 2.7 of
8.7 words go to keeping registers and flags in their exact form and 1.35
to run bookkeeping. Example, an 8-bit `CMP #$11` today (10 words):

```
li    s2,0x11
andi  t0,s0,0xff        ; A's low byte
xori  t1,s2,0xff        ; A + ~M + 1: the 65816's own way to a carry
addu  t0,t0,t1
addiu t0,t0,1
srl   t1,t0,8
mtc1  t1,$f29           ; C lives in an FPU register
andi  a3,t0,0xff        ; N/Z put into their exact form
sll   a3,a3,8
addiu s1,s1,1           ; step count
```

The same compare in its mimicked form (3 words, with A's low byte kept
clean in its own register):

```
sltiu a2,s0,0x11        ; a2 = borrow (C inverted); the branch picks bnez/beqz
addiu a3,s0,-0x11       ; N/Z source: the difference, unmasked
```

Plus the `BCC`/`BEQ` that follow read a2 or a3 directly, without `mfc1`.

## The structure

1. **A's low byte apart in 8-bit blocks.** In a block with 8-bit A, one
   register holds A's low byte, always 0-255. The hidden high byte stays
   where it is. They are joined only at XBA, TCD/TCS, a width change and on
   the way out. No merge per load. (X and Y need nothing: with 8-bit
   indexes their high byte is zero by the CPU's own rule.)
2. **N and Z by reference.** The translator remembers, while it makes the
   block, which host register holds the last flag-setting result and at
   which width ("A, 8-bit", "the difference in t0, 16-bit"). Nothing is
   copied per instruction. A branch tests that register directly (8-bit
   BEQ on clean A: one `beqz`). Only two things put N/Z into a3: that
   register is about to be overwritten while the flags may still be read,
   or a way out (done in the exit stub, off the straight path).
3. **C in an integer register, with its polarity known at translation
   time.** C moves from `$f29` to a2 (written back with a3 before every C
   call and way out, as a3 is now). A compare leaves the borrow from
   `sltu`; ADC/SBC leave the true carry; the translator records which, so a
   branch picks `beqz` or `bnez` and only ADC/SBC/ROL/ROR/PHP pay one
   `xori` when they need the true value. V stays lazy the same way (its
   inputs kept, computed only when BVC/BVS/PHP read it).
4. **The step count once per straight run.** Every exit stub already knows
   which instruction it is; the count is needed only on the way out and at
   the chain's cap test. Add the run's length there instead of 1 after each
   instruction.

Not in this note: the write epoch (a 64-bit memory counter per store, used
by idle detection) is bookkeeping rather than a register; it can become a
register or a flag later. P, D and DB already cost little inside blocks.

## Order, checks and expected value

| Stage | What | Words saved per instruction (SMW sample) |
|---|---|---|
| R1 | A's low byte apart + N/Z by reference | about 1.4 |
| R2 | C (and V) in integer registers, compares by `sltu` | about 1.0 |
| R3 | Step count per run | about 0.9 |

Translated 65816 code is about 6.6 ms a frame in SMW and about 3 ms in Joe
& Mac 2 and Pitfall (draft PC split). If the time falls with the word
count, these three together are worth very roughly 1.5-2 ms in SMW and
about 1 ms in the other two. That is a guess until each stage is measured.

Each stage gets the usual checks: a build flag with today's form as the
reference; the three games equal in state against it; the torture ROM
(IO and IND forms, two seeds); a planted error that the checks are shown
to catch; timing in ares with matching windows; and a default only if no
game is slower.
