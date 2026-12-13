# Survey: how games deliver their sound program (2026-12-08)

Question (owner): can the sound driver be found completely at recompile
time, with no SPC700 left in the shipped build? This survey measures what
five ROMs actually do, before anything is built on assumptions.

Tool: `tools/n64/spc_hle/survey.sh ROM TRACE WORK` (host). It replays the
port writes of a `-DSNESRECOMP_APU_PORT_TRACE` run into the emulated SPC700
and records uploads through the boot ROM, every instruction that ran and
when it first ran, instructions that ran again with other bytes, and what
changed in sound RAM; then it looks for the same bytes in the ROM, and
scans the ROM alone for SPC700 code (4 KB windows where many call targets
agree on one load address).

Runs: ares, 90 s, no input. SMW's trace is the earlier one (to frame 600).
Tetris Attack sends nothing after 2.9 s of sound time, so its run says
little past boot. Trials of Mana could not be run: it is ExHiROM (map mode
0x35), which the engine does not map.

## Results

| | SMW | Pitfall | Joe & Mac 2 | Tetris Attack | TAD test ROM |
|---|---|---|---|---|---|
| first boot-ROM upload done, s | 0.30 | 0.46 | 2.06 | 0.99 | 0.01 |
| needed input | no | no | no | no | no |
| what that upload is | the driver | a 136-byte loader | the driver | the driver | a 116-byte loader |
| bytes of code that ran | 2542 | 696 | 3256 | 465 | 862 |
| ...outside the boot-ROM upload | 0 | 600 instr. | 0 | 0 | 746 instr. |
| 12-byte pieces of that code found in the ROM as they are | 197/197 | 93/94 | 254/254 | 31/31 | 117/119 |
| instructions that ran again with another opcode | 0 | 8 (loaders, to 4.6 s) | 0 | 0 | 0 |
| ...with another operand | 0 | 9 (loaders) | 0 | 0 | 4 |
| last new instruction first ran, s | 15.4 | 10.1 | 20.5 | 1.1 | 19.1 |
| later data loaded by the driver itself, KB | 28 | 40 | 52 | 0 | 24 |
| any of it ran as code | no | the driver | no | no | the driver |
| instruction run most names | timer 0 | (none) | timer 0 | timer 0 | port 0, timer 1 |
| ROM scan finds the driver | yes, alone | yes, alone | yes, alone | yes, alone | no |

## What it says

1. No compression here. In all five, the code that ran lies in the ROM
   byte for byte (the few missing pieces are operands the loaders patch).
2. The first upload always happened with no input, within about 2 s.
3. The boot-ROM upload is not always the driver. In two of five it is a
   small loader, and the driver arrives through that loader in its own
   format. Pitfall does it in stages: a loader at $0700, a copy routine in
   page 0 that changes its own operands and one opcode while it runs, then
   the driver over the first loader. Capture must wait until the program
   has settled, not stop at the boot ROM's jump.
4. After settling, code did not change in four of five. TAD changes four
   operands for good reason (the generator already reads those live).
5. Following execution is not complete. With no input, new instructions
   were still appearing 10 to 20 s in, and SMW ran 2542 of the 3646 bytes
   of its code block. Coverage has to come from translating the whole
   image, not from what a run happened to touch.
6. Later loads through the driver's own routine are large (24 to 52 KB)
   and, where the driver was already in place, none of it ran as code.
7. The ROM scan found the driver in four of five with no false hit, and
   missed TAD's. It is a finder, not a proof. On Trials of Mana it shows
   two candidate regions (near file offsets 0x3ca800 and 0x50800);
   unverified.

## Not shown by this survey

Anything a player's input causes; any game that sends new code later in
play; compressed or generated code (none seen, five ROMs is no sample of
the library); whether the wait point can be found mechanically where the
busiest instruction names no timer or port (Pitfall).
