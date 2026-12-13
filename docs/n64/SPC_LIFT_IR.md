# The sound driver through an IR (design)

Status 2026-12-13: steps 0 and 2 are done and the first three passes
are built as a trial (`SPCIR=`, off by default); see "What is built" at
the end. The design below is as it was written before that. It follows [SPC_DRIVER_HLE.md](SPC_DRIVER_HLE.md): the sound driver
is already converted to C ahead of time, one SPC700 instruction at a
time, with no passes of our own between the SPC700 code and the C.

## What there is to gain, as far as it is known

From the explorer's 7200-frame runs and the generated C:

| | SPC700 instructions a frame | of them the wait loop's | compiled (host macros, `-O2 -march=vr4300`) |
|---|---|---|---|
| Super Mario World | 4,343 | about a third | 32 bytes an instruction, 59 KB |
| Joe & Mac 2 | 4,081 | | 27 bytes, 46 KB |
| Pitfall | 4,388 | none (it polls) | 36 bytes, 94 KB |

That is roughly 3,000 to 4,400 instructions a frame at 7 to 9 MIPS
instructions each: some 25,000 to 40,000 MIPS instructions, 0.3 to
0.5 ms a frame if nothing missed the cache. The code is three to six
times the 16 KB instruction cache, so it does miss. Sound as a whole is
5.7 to 6.8 ms a frame with the C driver (ares). **How much of that is the
driver's own code has not been measured on N64**: step 0 below. The S-DSP
front end is known to be 1.2 to 3 ms of it. An IR can only take from the
driver's share, so the likely gain is tenths of a millisecond a frame,
not milliseconds.

What the generated C spends that passes could remove (Joe & Mac 2's
driver: 1,685 instructions):

1. **Flags set and never read.** 840 instructions set N and Z
   (`fZ = fN = ...`), most of them loads whose flags the next
   instruction overwrites.
2. **Registers and flags in memory.** A, X, Y, SP and the flags are
   fields of a global; a store or I/O call between two uses makes the
   compiler reload them.
3. **Cycle counts.** 933 `HLE_CYC`, each an add to a global. Time must be
   right only at an I/O access, a call that can reach one, and a pass's
   end.
4. **Store checks.** 94 stores test whether the address is on a line
   that holds driver code, then test `g_spc_hle_dirty`; 227 already skip
   it (a fixed address). A direct-page indexed store cannot reach code
   when no code lies in pages 0 and 1.
5. **Calls.** 74 calls push the return address into sound RAM and
   compare it on return, so that the SPC700 can take over anywhere.
6. **Jump tables** are a `switch` on the word read from the table.
7. **Layout.** Routines in address order; code that never ran sits
   between code that runs every pass.

## The IR: Tier 1's

Tier 1's value form (`runner/src/snes/lift816.h`: `LiftOp`, `LiftSnap`,
`LiftRegion`) is not tied to the 65816 except for its register list. Its
operations are what the SPC700 needs: constants, add, subtract, and, or,
xor, shifts, compares, select, 8-bit load and store, cycles, guard, exit,
jump. The passes (`tools/n64/t1/t1opt.c`, `t1prog.c`) mention the 65816
in six places each; the C emitter (`t1c.c`) in 49.

So: no new IR. An SPC700 lifter writes the same operations with its own
register list, the existing passes run on them, and an emitter for the
SPC side writes the C.

- **Registers**: A, X, Y, SP, and N, V, P, H, Z, C one value each. (The
  C today does not keep H; the IR does, so DAA, DAS and a hand-over are
  right.)
- **Memory classes** for loads and stores, in place of WRAM/ROM/other:
  *plain* (sound RAM that is neither of the next two), *I/O* ($F0-$FF,
  and any address that may be one), *code* (a line the driver's code is
  on). An access the lifter cannot class is I/O-or-code and keeps
  today's checks.
- **Regions**: a routine, as `spc2c.py` finds them (from the main loop
  and the calls), cut at loop heads. A snapshot at each exit, as in
  Tier 1.
- **Exits**: a hand-over point (`HLE_LOST` today) is an exit with a
  snapshot: registers and flags are written back there and nowhere
  else.

## Passes, in the order of expected yield

Each has a switch and a planted error, as Tier 1's.

1. **Layout by run counts** (the explorer's hit counts): the main loop
   and what it calls every pass first and together, code never seen to
   run in a section of its own. Uses `t1prog`'s layout.
2. **Flag liveness**, within a routine and across calls (`t1prog`'s). A
   flag is live at every exit that can hand over.
3. **Value numbering, folding, load reuse and store forwarding**
   (`t1opt`), with the memory classes above. A store of class *plain*
   needs no code check; a load after a plain store to the same address
   is the stored value.
4. **Cycles summed to where time is observed**: an I/O access, a call
   into a routine that has one, an exit, a loop's back edge.
5. **Native calls**: a call to a routine that cannot hand over and does
   not touch the stack page pushes nothing (`t1prog`'s native calls).
   The stack pointer still moves if anything reads it.
6. **Registers in C locals** across a routine. Last, and only if it
   measures faster: the same idea in Tier 1 (`OPT_LOCALS`) grew the code
   10 to 15 % and gained nothing.
7. **Jump tables as tables**: with the table's bytes added to the code
   hash, a `switch` on the index.

Not in scope: changing what the driver does (its timing model, the
hand-over and take-back rules, the S-DSP interface). The output must be
the same S-DSP writes and port replies at the same SPC cycles.

## Checks

The oracle exists: `tools/n64/spc_hle/check.sh` compares every S-DSP
write and port reply, with its SPC cycle, against the SPC700 over an
explorer run (7200 frames, three games, all the same today). Every pass
is checked with it, on and off, and with its planted error, which must
differ. Then ares: state hashes on the exact build against the build
with the passes off, and times in windows on the three games
([MEASURING.md](MEASURING.md)).

A pass that does not measure faster is removed (owner direction
2026-12-04).

## Steps

0. Measure the driver's share on N64: time inside the passes
   (`spc_hle_pass` to its return) apart from the front end and the rest
   of the catch-up, three games. If it is under about half a
   millisecond a frame, say so before building anything.
1. Layout alone, on today's `spc2c.py` output (it needs no IR: an order
   for the routines and a cold section). Measure.
2. The SPC700 lifter to Tier 1's operations and an emitter that
   reproduces today's C with all passes off: the harness must say
   "same" before any pass is turned on.
3. Passes 2 to 5, one at a time, each measured.
4. Passes 6 and 7 if the numbers so far justify them.

## Open

- Whether the hit counts of a 120 s run are enough for layout, or the
  900 s record should be used.
- Pitfall's code in page 0 and its self-rewritten instructions stay with
  the SPC700 either way.
- The game-memory differences on the exact build
  ([SPC_DRIVER_HLE.md](SPC_DRIVER_HLE.md)) are unsolved and should be
  understood first: a faster driver that is not right is no use.
