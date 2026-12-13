# The game's sound driver as C (SPCHLE)

Status 2026-12-07: a trial, off by default, one game (Super Mario World).
Measured in ares only. Nobody has listened to it and it has not run on
hardware.

## What it is

Until now the SPC700 is emulated: the game's sound driver (a program of a
few kilobytes in the sound RAM) runs under the dynamic translator
(`n64/src/spc_dbt.c`). With `SPCHLE=<description>` the driver's code is
instead converted to C when the ROM is built, and the runtime calls it:
one call of its main-loop body each time its timer counts. Nothing of the
SPC700 runs once the driver is started: no translator, no interpreter, no
blocks, no idle loop.

Everything else is as before. The S-DSP (front end, RSP back end) is the
same, the CPU's port writes arrive through the same queue at the same SPC
cycles, the sound RAM is the same array and the driver keeps its state in
it where the SPC700 code keeps it.

The SPC700 path is the reference and stays the default: without `SPCHLE`
none of this is compiled in.

## Parts

- `tools/n64/spc_hle/spc2c.py ROM DRIVER.json OUT.c`: reads the driver's
  code out of the ROM's upload stream and writes one C function for each
  routine. The conversion is mechanical, instruction by instruction: A, X,
  Y, SP and the flags are variables, a CALL is a C call, a branch is a
  goto. It also writes the cycle count of the instructions (the table of
  `runner/src/snes/spc.c`) as `HLE_CYC(n)`, a straight run at a time, plus
  2 for a taken branch. The generated file is made from the ROM: it is a
  build product and is never committed.
- `tools/n64/spc_hle/smw.json`: the description of a driver. Its entry
  points (start-up, the main-loop body, where a pass goes on after a block
  transfer), the address of the timer wait, jump tables, the timer, and
  the transfer routine, which is replaced.
- `runner/src/snes/spc_hle.h`, `spc_hle.inc`: the runtime side. Starts the
  driver when the game's first upload ends at the entry the description
  names and the uploaded code's hash is the one the C was made from;
  otherwise the SPC700 runs as always.
- `tools/n64/spc_hle/harness.c`, `compare.py`: the host tools the numbers
  below come from. `SNESRECOMP_APU_PORT_TRACE` in an N64 build logs the
  CPU's port writes and uploads with their SPC cycles; the harness replays
  that log into the SPC700 reference or into the C driver.

## Time

The SPC700 driver goes round its main loop waiting for the timer. Here
SPC time is moved straight to the cycle at which the loop's read would
have found a count, and the body is called with that count. The body's
own cycles are counted as it runs, so a pass takes the SPC time it takes
on the SPC700: SPC time is brought up to the instruction before each I/O
access, and the next timer read is when the pass's cycles have gone by.
A long pass therefore finds a count of 2 or more next time, as on the
SPC700 (SMW in ares: 10.5 % of passes; the reference, 11 %).

## Differences from the reference

- A pass runs to its end where it starts. The part of a pass that lies
  past the end of the catch-up it began in does its I/O at that end: early
  by at most the rest of the pass.
- Cycles are charged a straight run of instructions at a time, at its
  start, so an I/O access inside a run is a few cycles late.
- Start-up and the driver's block transfer take no SPC time. The driver
  after them is some hundreds of cycles ahead of the reference.
- The transfer routine is not the driver's code: the runtime copies the
  blocks (as it already does with the SPC700) and does the routine's last
  steps itself.
- A jump through a table to an address the description does not list
  hands over to the SPC700 (see the fallback below).

## Checks (host, SMW, a 72 s session from power-on with two transfers)

1. The same inputs: the C driver is called once for each pass of the
   emulated driver, with its timer counts and the port values it read.
   Its S-DSP writes and port replies must be the emulated driver's, in
   order: 32,141 passes, 146,551 outputs, all the same. A planted error in
   the S-DSP write routine fails at the first output. This covers only
   code the session ran: two errors planted in code it ran never or once
   went unseen.
2. Its own clock: the C driver under the runtime's time model against the
   emulated driver, same port-write log.

   | | pass in no time (first try) | pass with its cycles |
   |---|---|---|
   | S-DSP writes (reference 114,318) | 134,157 | 114,322 |
   | key-ons, same voices in order | 845 of 845 | 845 of 845 |
   | key-on time apart: median / 95 % / most | 10.2 / 33.7 / 133.9 ms | 2.95 / 6.08 / 9.22 ms |
   | register file every 2 ms, values that differ | 1.79 % | 0.60 % |

   The remaining differences are mostly pitch registers caught at
   different points of a slide. Where the remaining 3 ms comes from has
   not been looked into.

## Cost (ares, SMW, frames 900 to 1560, ms per frame)

| | whole frame | run |
|---|---|---|
| SPC700 translator (default) | 46.31 | 36.94 |
| driver as C, pass in no time | 41.66 | 31.90 |
| driver as C, pass with its cycles | 41.98 | 32.36 |

The SPC catch-up itself (`APUTIME=1`) goes from about 10 to 11 ms a frame
to about 4.5 to 6.5; what is left is mostly the S-DSP front end.

## Not done

- Listening, hardware, and any game play beyond the attract session.
- Other games. Each driver needs a description; Pitfall and Joe & Mac 2
  have different drivers. A description is small, but finding the entry
  points takes a disassembly and a trace.
- A driver whose passes depend on exact port timing inside a pass would
  want the stricter design: the same generated code on its own stack,
  paused at each port read until SPC time reaches it.
- Save states and anything else that expects `spc->pc` to mean something
  while the C driver runs.

## A second driver: the Terrific Audio Driver (2026-12-07)

A homebrew driver (zlib licence, source available), tried to see what the
approach needs for a driver that is not N-SPC. `tools/n64/spc_hle/tad/`
builds its sound-test ROM and a description from its source
(`build_rom.sh`); nothing of the driver is kept in this repository.

What it needed, all in the shared tools and runtime:

- **A polling main loop** (`"poll": {"timers": [0, 1]}`). The loop reads
  the ports and two timer counters every turn (44 cycles when there is
  nothing to do) and never waits. `iter` is one turn. A turn that changed
  nothing (no byte of sound RAM, no I/O register written, no count read,
  registers as before) is not run again until a timer it reads counts or
  a port it reads is written; the turn that event falls in is then run
  from where it started.
- **A pass that can stop.** The driver's code runs on a stack of its own
  (32 KB), and a pass that reaches the end of a catch-up stops at its next
  I/O access and goes on in the next catch-up. Before this a pass ran to
  its end where it started, and its S-DSP writes could be some
  milliseconds early; now each I/O access is at its SPC cycle. An I/O
  instruction's cycles are charged after its access, as the SPC core
  does its accesses when an instruction starts.
- **Operands the driver rewrites.** It stores into the immediate operand
  of two `CMP X,#` every tick. The generator finds stores to fixed
  addresses inside code and makes those operands reads of sound RAM;
  they are left out of the code hash and the store check.
- **RET as a jump.** Bytecode instructions are reached by pushing an
  address from two byte tables and `RET`. A described RET
  (`"tables": {"<pc>": {"lo": .., "hi": .., "n": ..}}`) becomes a switch.
- **No start-up in C.** Its loader and start-up run on the SPC700; the C
  takes over when the SPC700 is first at the main loop with the code as
  generated (after a hand-over the SPC700 is stepped an instruction at a
  time for 40000 cycles so that it is caught there). Each song load
  jumps to the loader (`"lost"`), which is a hand-over.
- The P flag: code reached with P set and clear is generated for both.
  The bit instructions (`MOV1`, `AND1`, ...).

Checked (host): the driver as C against the SPC700 on recorded port
traffic of two sessions (one song; three songs with sound effects,
pause, stop). All 11,034 and 34,746 S-DSP writes and port replies are the
same and at the same SPC cycle. With the ports not looked at while
asleep (`PLANT=19`) the check fails.
Checked (N64, ares): the second session with `-DN64_STATE_HASH`, C
driver against SPC700: WRAM and S-DSP output hashes equal at all 29
frames compared (896,588 samples); sound RAM differs at 2 of them (plain
stores are made ahead of their cycle inside a pass) and is equal again
at the next.

Cost (ares, sound-test ROM, frames 400 to 1500, per frame):

| | SPC700 (translator) | C driver |
|---|---|---|
| one song playing: time in SPC catch-ups | 9.08 ms | 1.51 ms |
| one song playing: `run` | 13.33 ms | 5.56 ms |
| session with three song loads: SPC catch-ups | 13.18 ms | 5.87 ms |

The translator was slow on this driver for two reasons of its own, both
fixed afterwards (docs/n64/SPC_TRANSLATOR.md, "Live bytes and I/O bit
tests"): with them the SPC700 column reads 4.24 ms (one song) and 7.87 ms
(the session).

Not checked: hardware, listening, any other ROM using this driver, save
states. Super Mario World has not been run since these changes (no ROM
in the container): its description still generates nothing here, and
its timer-wait path is covered only by the made-up driver test.

## Kept for later: a pre-digested form (owner's idea, 2026-12-07)

Not built. The recompiler would write the sound code in a form already
analysed at build time (instruction boundaries, jump targets, which
flags each instruction's result is needed for, which stores can reach
code or registers), and the N64 would turn that into MIPS at start-up
or on load, into RAM, in place of translating raw SPC700 as it runs.
It would serve code the C does not cover, or code that arrives by
upload in a known set of versions. Worth a look if the fallback turns
out to run often in some game, or if the C driver's size in the cache
becomes the limit.

## The fallback: the SPC700 takes over, and gives back (2026-12-07)

The C covers only the code the generator was told about. Where it cannot
go on, the SPC700 (the translator on N64) goes on from the same
instruction with the same registers, and the C takes over again later.
For this the generated code keeps what the SPC700 needs to find:

- The stack. `HLE_CALL` pushes the return address the SPC's CALL would,
  `HLE_RET` takes it off. A routine that returns somewhere else than
  after its call hands over at that address.
- The timer. The pass's count is read from the real timer (`$FD`+n), and
  the next pass is due when the real timer next counts.
- The code. A bit for each 32-byte line of sound RAM that holds driver
  code; a store to such a line that changes a byte inside a code run
  hands over at the next instruction. Stores whose address is fixed and
  on a line without code skip the test (`WMF`).
- A jump through a table to an entry the description does not list.

Hand-over: `spc_hle_lost(pc)` copies the registers to the SPC, brings
SPC time up to the cycles the pass has charged and leaves the pass. The
cycles the pass ran past the end of the slice are owed and taken from
the next slices. The SPC700 then runs as in a build without SPCHLE.

Taking back: before each slice, if the SPC is at the main loop's timer
read with nothing pending and the bytes of every code run hash to what
the generator saw, the C goes on from there. While the code is changed
the hash is tried once in 64 slices. After the driver's own block
transfer the code is hashed too, and the SPC700 keeps the driver if the
upload changed it.

`[spchle]` reports hand-overs, takes back and code stores.

Differences this adds: the hand-over happens at the end of the
instruction's straight run of cycle charges, so SPC time at that point
can be a few cycles off; H is not kept by the C (as before), so the
SPC700 starts with H clear.

Test (`tools/n64/spc_hle/test/run_test.sh`, host): a made-up driver of
156 bytes whose commands return elsewhere, store into its own code, and
jump to table entries left out of the description. The SPC700 and the C
with fallback give the same 1211 S-DSP writes and port replies; 48
hand-overs, 48 takes back. `PLANT=18` (take back without the hash) makes
it differ.

## SMW on the N64 build, with the fallback (2026-12-08)

The N64 build does not upload the driver from the host: the game's own
boot transfer runs on the SPC700. Three faults kept the C driver from
working there, all fixed:

- It never engaged. Reset now starts on the SPC700 (`fell`), and the C
  takes over at the main loop when the code hash matches. `spc_hle_boot`
  (host upload) still engages at once and sets `g_spc_hle_host_transfer`.
- The game hung at its first mid-game transfer: the description replaced
  the driver's transfer routine with a host-only hook. The hook is now
  taken only when the host did the upload; otherwise the routine is handed
  to the SPC700 and the C takes back at the main loop.
- Cycle offsets: a timer pass is dated after the timer read and its
  branch (`at + kHleRead`), and an indexed access from a page-0 address
  (`mov $00f1+x,a`) is charged after the access like any other I/O.

Host (`tools/n64/spc_hle/check.sh`, a port trace of the N64 run, 95,306
port writes to frame 600): the same 74,223 S-DSP writes and port replies,
each at the same SPC cycle; 7693 passes, 2 hand-overs, 3 takes back. At
the end one byte of sound RAM differs ($48, driver scratch). `PLANT=20`
(a pass dated at the read) differs. The TAD traces and the made-up driver
still give "same".

ares, state hashes every 60 frames to frame 540, C driver against the
SPC700 translator: WRAM and S-DSP output equal at all 10; sound RAM
differs at 5 (the scratch byte). Frames 300 to 540, ms per frame:

| | sound | run |
|---|---|---|
| SPC700 translator | 7.99 | |
| C driver, ares clock | 5.32 | 33.39 |
| C driver, console clock | 4.71 | 31.03 |

(These frames include the heavy boot frames; they compare builds, they
are not a gameplay figure.)

Not checked: the console; play past frame 600; SMW with the host upload
path on N64.

## Use

    make ROM=... SPCHLE=../tools/n64/spc_hle/smw.json APUTIME=1

Host check of a description against the SPC700 on a recorded trace:

    tools/n64/spc_hle/check.sh ROM JSON DRIVERNAME TRACE WORKDIR

`[spchle]` every 300 frames: on or off, passes, transfers, counts above
1, hand-overs, takes back, code stores.
