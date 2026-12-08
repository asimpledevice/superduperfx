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

**1. How much the clock costs.** Translated 65816 code without cycle
counting or event tests, to see the most this can buy before designing it.

**2. Polls answered directly.** **3. Sound by tick.** **4. RAM without the
bus.** **5. Register writes by line.** Each behind its own switch, each
timed alone on the same frames.

## Not checked

The console. Any game but SMW. The picture of the step-0 build has not
been compared with the exact build's.
