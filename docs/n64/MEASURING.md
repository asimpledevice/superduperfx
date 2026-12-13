# Measuring on the N64

How speed and exactness are measured for SuperDuperFX. This collects the
method the design notes already use (`BRINGUP_NOTES.md`, `TODO.md`,
`CPU_REDESIGN.md`); details and past numbers stay there. Desktop
measurements (`docs/desktop-era/PERFORMANCE.md` and the other desktop-era notes) do not
apply to this project.

## Where

- **ares** for everyday numbers: `n64/profile/ares_run.sh ROM OUTDIR "10 30"`
  runs a ROM headless and keeps the debug log and screenshots.
- **The EverDrive 64** when the question is about the hardware (timing that
  ares may not model, RSP/CPU races, cache behaviour) or before a default
  changes on ares numbers that are close.
- **The native profile host** (`n64/profile/build.sh`, then
  `n64/profile/check_hashes.sh`) for quick exactness checks of the runtime
  on the PC. It is a tool: its run times are not N64 numbers.

## Exactness first

The reference is the **truth build**: the interpret-only build, with every
speedup under test off. A change that promises exact behaviour must leave
game state identical to it:

- `EXTRA_CFLAGS=-DN64_STATE_HASH` logs WRAM/ARAM hashes every 60 frames;
  compare the two builds' logs over the same frames.
- Check all three test games (Super Mario World, Joe & Mac 2, Pitfall).
- Where a check could pass by accident, plant an error and show the check
  catches it (`PLANT=n` / `SNESRECOMP_PLANT` in the JIT torture test, and
  similar).

An HLE change is not exact by design: follow the HLE policy in `AGENTS.md`
and say what differs and where it was checked.

## Speed

- Report **ms a frame** over a stated frame window (for example SMW frames
  360-2400), per game.
- Compare builds over **the same frames**, using medians, and give the
  window. A table that compares different windows has to say so.
- Close results: run again, swapping which build runs first. Code layout
  alone can move small results (`BRINGUP_NOTES.md`, "Code layout dominates
  small comparisons").
- Where the time goes: `make PROFILE=1 PROFILE_START=<frame>
  PROFILE_FRAMES=<n>` samples PCs into the debug log;
  `n64/profile/symbolize.py <elf> <log>` maps them to functions.

## Deciding

A build option turns on by default only after the owner decides, with its
numbers on all three games (`AGENTS.md`). A reproducible regression in one
game is not offset by gains in another. Keep rejected experiments and their
numbers in the design notes.
