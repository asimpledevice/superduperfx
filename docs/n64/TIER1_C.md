# Tier 1 as C: the IR-to-C back end

Owner direction 2026-12-12 (the pipeline in
[LIFTING_TRANSLATOR.md](LIFTING_TRANSLATOR.md)): Tier 1 code is lifted to the
IR, optimized, lowered to C at recompile time, compiled by GCC for the VR4300
and shipped in the N64 ROM. This page covers the first step: the back end
that writes C from the IR, on the host, checked against the IR evaluator. No
N64 build uses it yet.

## What it does

`tools/n64/t1/t1c.c` takes a **routine**: a set of lifted regions
(`lift816_region_at`, no assumptions), each the entry for one key (pc24, M, X).
It writes one C function for the routine:

- Every IR value becomes a `const uint32_t`; GCC does the rest (constant
  folding, dead flags, register allocation).
- Every region is a label. A region exit (a taken branch, `LO_END`) whose
  target key is in the set becomes a `goto`, with a budget decrement. Any
  other exit, a failed guard, or a spent budget returns `how` (0 end, 1 exit,
  2 guard, 3 budget).
- Guest state lives in a `T1Cpu` struct. A region reads its entry values from
  it, and each exit stores only the registers the region changed. That includes
  M and X when they differ from the key, which is the caller's contract. It also
  stores pc, the instruction count and the cycle count.
- Memory goes through `T1_RD`/`T1_WR` (and `T1_RDW`/`T1_WRW` for accesses the
  lifter proved are WRAM), which the including build defines in `t1_abi.h`.

The semantics are those of a stepping driver over `lift816_eval`: run a
region; on a guard, stop; if the exit's key is in the set and the budget
allows, continue there; otherwise stop. The driver is written out in
`t1_abi.h`.

## The test (`tools/n64/t1/c_test.c`, `build.sh`)

Each routine runs three ways from the same state and memory:

- the generated C, compiled by `gcc -O2` into a shared object and loaded;
- the stepping driver over `lift816_eval`;
- `interp816` (the LLE reference) for the same number of instructions.

Registers, flags, pc, the way it left, instruction and cycle counts, every
data access in order, and the WRAM checks must all be equal.

- **Random mode:** generated programs. Half the branches loop back to an
  earlier instruction. REP and SEP are frequent, so loops meet one pc at two
  widths.
- **Game mode** (`T1_ROM`, `T1_COV`): routines start at random Tier 1 keys
  from the coverage explorer's `cov.bin` (ROM instructions that ran, at a
  width they ran with) and gather only Tier 1 keys. The ROM is the game's;
  registers and RAM are random. The generated C goes to a temporary file
  that is deleted afterwards.

Planted emitter errors (`c_test N SEED PLANT`) must fail:

| Plant | Error | Failures |
|---|---|---|
| 1 | a taken exit does not count its instruction | 98 of 400 |
| 2 | SEL's operands swapped | 12 of 400 |
| 3 | the budget runs out one transfer late | 40 of 400 |
| 4 | a transfer ignores X | 1 of 400 |

Plants 1 and 3 also fail on SMW routines. Plants 2 and 4 need shapes that are
rare in game code, so the random mode is their check.

Results, 2026-12-12:

- Random mode: 14,000 routines (seeds 1–3 at 4,000 each, before the last two
  emitter changes; seed 11 at 2,000 after them).
- Game mode: 1,801 SMW routines (2.8 regions each) and 1,728 JM2 routines.
- 0 failures.

## How much of Tier 1 lifts

Counts come from `T1_STATS=1`. A key is one instruction at one width, taken from
the explorer runs in the
coverage report.

| Game | Tier 1 keys | first instruction lifts | instructions per region | at the 128 limit |
|---|---|---|---|---|
| SMW | 44,620 | 89.2% | 15.6 | 91 |
| JM2 | 38,607 | 86.9% | 11.1 | 92 |
| Pitfall | 10,723 | 88.4% | 12.1 | 0 |

The roughly 11% that do not lift start with a call, return, jump, BRA/BRL,
interrupt, block move or mode switch. Those are the next IR coverage
questions, before whole routines can be C.

## Size: all of Tier 1 as VR4300 code

`T1_ALL=out.c` writes one function per key that no earlier region runs into.
This is an estimate: functions are single regions with no gotos between them,
and entries inside a region are not separate. The output is compiled with
libdragon's `mips64-elf-gcc -march=vr4300 -mabi=o64 -Os -G0`, and memory
accesses are calls.

| Game | regions | instructions lifted | `.text` | bytes per instruction |
|---|---|---|---|---|
| SMW | 4,568 | 58,656 | 1,881 KB | 32 |
| JM2 | 6,108 | 56,748 | 2,123 KB | 37 |
| Pitfall | 1,166 | 12,326 | 536 KB | 43 |

The VR4300 runs code from RDRAM, so this is RAM, which the owner is now
budgeting. Two emitter changes have been made so far, measured on Pitfall:

- write back only changed registers: 645 → 619 KB;
- keep the state in `*cpu`, so that unused registers are never loaded:
  → 544 KB, then → 536 KB.

Where SMW's 470,356 instructions go:

| Part | Share |
|---|---|
| ALU | 42% |
| stack frame (callee-saved registers around the memory calls) | 15% |
| stores of guest state at exits | 15% |
| moves and constants | 11% |
| loads | 7% |
| calls | 7% |
| branches | 4% |

The levers, for the next steps:

- **Flags in the JIT's form.** A lazy N/Z value and the carry in one
  register, instead of four computed bytes at every exit. This is also the
  shared JIT↔C convention the integration needs.
- **WRAM accesses inline instead of calls.** This needs the dense context, or
  a guard. Fewer calls also means smaller frames.
- **Regions that stop at other regions' entries.** Today 58,656 instructions
  are lifted for 44,620 keys, because superblocks overlap. With true entry
  points from the explorer (its ENT map, not yet saved), regions can stop
  there and use a goto instead.
- **Routine-sized functions.** One frame for several regions.

## Files

- `tools/n64/t1/t1c.h`, `t1c.c`: the emitter.
- `tools/n64/t1/t1_abi.h`: the host ABI (`T1Cpu`, the memory macros).
- `tools/n64/t1/c_test.c`, `build.sh`: the test.

Generated C from game code stays out of the repository.
