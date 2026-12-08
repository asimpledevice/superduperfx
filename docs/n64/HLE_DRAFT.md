# The HLE draft (branch `hle-draft`, from 2026-12-08)

Owner direction, 2026-12-08. The exact build emulates the SNES's clock on
the N64 and cannot reach 16.67 ms a frame that way. This branch tries the
other thing: keep what the game can observe, drop the clock.

Branches: `n64-bringup` is the exact reference and stays as it is (it was
brought up to `spc-hle-fallback` at dc4b9d2 before this branch was cut).
`hle-draft` holds everything below, behind `HLEDRAFT=1`; without the switch
the build is the reference.

## What the draft is to do

1. **A frame of game logic, not a frame of time.** Run the game's code
   until it reaches its wait for vblank, deliver the interrupt, stop. No
   cycle counting, no event scheduler.
2. **Answer hardware polls directly.** A read of a status register, or a
   loop spinning on one, gets the value it is waiting for.
3. **Sound by tick, not by cycle.** The driver's pass runs a fixed number
   of times a frame; the game's port writes are delivered between passes.
4. **Memory without the bus.** Plain RAM is read and written directly.
5. **Mid-frame picture effects by line.** Register writes carry a scanline
   and the renderer applies them.

## How it is checked

The exact build is the oracle. Both builds log a hash of game RAM every 60
frames (`-DN64_STATE_HASH`). Equal: the game could not tell the
difference. Different: a timing dependence to look at. Sound RAM and S-DSP
output are not expected to stay equal once step 3 is in.

## Where the time goes in the exact build

SMW, frames 420 to 540, console clock, PC samples (ms a frame): 65816
translated code 6.7; interpreter and lean loop 9.2; block lookup, events,
bus and clock about 6; other CPU-phase work about 9; SPC700 4.7; S-DSP
2.2; CPU phase 37.6; PPU 5.1; present 3.8.

## Steps

**0. The frame driver (done).** `HLEDRAFT=1` selects the engine's generic
frame driver (`runner/src/generic_frame_driver.c`: NMI, run until the game
parks, HDMA by line when drawing) in place of the beam driver. The clock
is still counted underneath, so nothing is faster yet. SMW to frame 600:
game RAM equal to the exact build at 9 of 11 hashes (frames 180 and 240
differ and it comes back together by 300; not looked into). Run time the
same (35 to 38 ms).

**1. A frame is a step of game logic (done, 2026-12-08).** With
`HLEDRAFT=1` the frame driver no longer ends a frame when a frame's worth
of SNES clock has gone by. It runs until the game parks on its wait (a
stable wait replayed to the deadline: `g_interp_bridge_parked`), moving the
deadline on a frame at a time, up to 8 times. With NMI off (boot, loading)
a frame stays a frame of clock, since the game is not waiting for a vblank.

SMW in ares, no input, 900 frames: 5 frames ran past a frame of clock (39
more frames of clock in all; 4 of them hit the cap of 8). On the SNES
those would have been lag frames; here they are one frame each, so frame
numbers run ahead of the exact build's.

Check (per-frame game-RAM hashes, `-DN64_STATE_HASH_PERIOD=1`, and
`n64/profile/state_align.py`): of the 513 draft frames the exact
run's log reaches, 432 are equal to an exact frame, in order; draft frame
N is exact frame N+39 by the end, and all 512 pages of game RAM are equal
there (frames 498 to 502 against 537 to 541). 81 frames have no equal, in
runs (67 to 83, 148 to 152, 194 to 218 and on): loading and transitions,
where the frame's edge falls elsewhere; the state comes back together
each time. Not looked at one by one.

The clock is still counted underneath and still drives the beam, the
polls and the SPC. Nothing is faster.

**What the code showed (why the next steps are in this order).** The
65816 translator and the bridge are built on the clock: a block counts
down to the next event, waits are replayed in clock laps, the beam and the
SPC are walked to the clock at every register access. "No clock" is not a
switch there. The order that keeps a working game at each step:

2. **Devices off the CPU's clock.** The driver moves device time (beam,
   SPC) once a frame; the status polls are answered by rule (table below);
   a line interrupt runs when the field is drawn (the generic driver does
   this already). After this nothing reads the CPU's clock.
3. **Then the clock comes out** of what the translator emits and of the
   loop around it (time tests, charges, bus latch, bus address, write
   count where nothing needs it), with a small dispatch loop for draft
   mode in place of the lean loop's event handling. This is where the
   time is.
4. **Sound by tick.** 5. **RAM without the bus** where the translator does
   not already do it.

| What the game asks | The draft's answer |
|---|---|
| in vblank? ($4212, $4210) | yes inside the NMI handler; otherwise what ends the asking loop |
| where is the beam? ($2137, $213C/D) | a line that advances each time it is asked |
| pad read finished? ($4212 bit 0) | always |
| has the sound CPU replied? | run the sound driver until it has |
| multiply, divide | ready at once |
| line interrupt | its handler runs at that line when the field is drawn |

## Later (owner notes)

- **Sound ticks by real time** (owner, 2026-12-08): the first version runs
  a fixed number of driver ticks a logic frame, so music slows when the
  game does. To be changed to ticks by real time with the game's port
  writes delivered at frame boundaries.
- Throttle to 60 when the N64 runs faster.

## Not checked

The console. Any game but SMW. Input (every run so far is the attract
sequence). The picture has not been compared with the exact build's.
Sound was not compared (it is expected to differ once frames differ).
