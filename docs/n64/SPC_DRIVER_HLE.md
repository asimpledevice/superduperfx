# The sound driver's host, and the driver as C (removed)

Status 2026-12-30. The game's sound driver is run by an interpreter of its own
(`SPCDRV=1`, the default; `runner/src/snes/spc_int_core.S`, `spc_int.c`) inside
the host this document describes (`spc_hle.inc`, `spc_hle.h`). How the
interpreter works, what it finds by itself and its figures are in
[CODE_SIZE.md](CODE_SIZE.md), section 4 ("The sound driver interpreted" and what
follows it). `SPCDRV=0` is the reference: the SPC700 under the translator
([SPC_TRANSLATOR.md](SPC_TRANSLATOR.md)).

The host was first built for the driver converted to C when the ROM is made
(2026-12-07 to 2026-12-30). That C, its generators (`spc2c.py`, `spcir`,
`liftspc`, `auto.py`), the drivers' descriptions and `SPCHLE`, `SPCIR`, `SPCCOV`,
`SPCINT` and `SPCLEARN` were removed on 2026-12-30 (owner decision). The last
commit with them is `1163887`, where this document and `SPC_LIFT_IR.md` have the
full account.

## The host

- **The wait is not run.** The driver goes round its main loop until a timer
  counts. SPC time is moved straight to the cycle at which the loop's read would
  have found a count, and a pass is run with that count. A long pass finds a
  count of 2 or more next time, as on the SPC700.
- **A loop that polls** (the ports and several timers each turn, no wait) is run
  a turn at a time. A turn that changed nothing is not run again until a timer it
  reads counts or a port it reads is written.
- **A pass can stop.** It runs on a small stack of its own; at the end of a
  catch-up it stops at its next I/O access and goes on in the next catch-up. Each
  I/O access is made at its SPC cycle.
- **Plain stores wait for what could see them**: a store at or past the
  countdown's mark first runs the sample edges before it (`spc_hle_due`), unless it
  is to one of the driver's variables and nothing can read those
  ([DSP_FRONT_END.md](DSP_FRONT_END.md), "Plain stores for variables").
- **Hand-over** (`spc_hle_lost`). At an instruction the interpreter does not
  have, or in a transfer, the SPC700 goes on from that instruction with the same
  registers, stack, timer and time. The interpreter takes over again when the
  SPC700 is next at the main loop's wait (`spc_hle_rejoin`). H is not kept.
- **The echo beside the driver's variables.** With the S-DSP late, a store to a
  line the echo may still use is not made at once (`apu_echoDivert`), and the
  driver's direct reads would not see it. So the interpreter does not take over
  while the echo is near a page it reads directly (`g_spc_hle_pages`,
  `spc_hle_echo_near`), stores there wait for the S-DSP, and if the echo moves
  onto one the driver is handed back (`g_spc_hle_echo`). Found in Pitfall, which
  waited for ever without it.

Not covered: the driver's `PUSH` does not ask the front end, so a voice that
plays the stack page may read a byte pushed after its sample (no state
difference seen).

`[spchle]` every 300 frames: on or off, passes, counts above 1 (or quiet turns
not run), hand-overs, times taken back.

## Tests

All in `tools/n64/spc_hle/test`, with made-up drivers and no game data; each
compares with the SPC700 running the driver alone, cycle by cycle, and
`tests/run_c_tests.sh` runs the first four with planted errors.

| | |
|---|---|
| `run_test.sh` | handed to the SPC700 in the middle of a pass, and taken back |
| `run_echo_test.sh` | the echo on the driver's variables |
| `run_edge_test.sh` | stores racing the voices; with `GEN=make_learn_test.py`, variables learned |
| `run_swap_test.sh` | drivers loaded one over the other |
| `run_int_test.sh`, `plants_int.sh` | the assembly against the C, an instruction or a few at a time, in ares |

`check.sh` does the same for a game, from its recorded port writes
(`-DSNESRECOMP_APU_PORT_TRACE` in an N64 build logs them; `harness.c` replays
them); `tad/` builds a homebrew driver's ROM to try; `survey.sh` looks at how a game delivers its driver
([SPC_DRIVER_SURVEY.md](SPC_DRIVER_SURVEY.md)).

## What the driver as C showed

Kept because it bears on anything built here again. Figures from ares.

- **It was the faster form, and not the better one.** Against the interpreter it
  saved 0.04 to 0.47 ms of a frame in play. It ran a third as many instructions for each
  SPC700 instruction, and missed the instruction cache 1.5 to 2 times as often. It
  needed the coverage explorer, a description of each driver and 72 to 138 KB of
  program, and knew only the driver it was made from.
- **Against the translator** it took 15.9%, 20.3% and 7.7% off the run stage in
  play (SMW, Joe & Mac 2, Pitfall; 2026-12-25), 8 to 15% with both on the same
  new layout.
- **The layout decided more than the code.** The first lifted driver was slower
  than the translator because `spc_hle_due` and `spc_hle_sync` shared
  instruction-cache lines with `dsp_fe_run` (1,215 misses a frame there, 246
  without). Compare two forms only with a layout searched for each.
- **Smaller was not faster.** `-Os` made the C 39 to 43% smaller and slower on two
  games of three. A store's test cut to two instructions, fixed registers for
  A, X, Y, SP and the RAM base, and the sound RAM accessors forced inline gained
  nothing either: the checks are the cost, not the calls.
- **Most of the sound's cost is the host**, whichever form runs in it: 2.7 to
  3.1 ms a frame, against 1.1 to 1.9 for the driver itself.
- **A driver's own code is odd in ways that matter**: operands it rewrites in
  its own instructions, returns to pushed addresses, loaders that load the real
  driver (the Terrific Audio Driver, Pitfall). The interpreter needs nothing said
  about any of them.
