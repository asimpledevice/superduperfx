# Measuring on the N64

How speed and exactness are measured for SuperDuperFX. This collects the
method the design notes already use (`BRINGUP_NOTES.md`, `WORKLOG_2026-11.md`,
`CPU_REDESIGN.md`); details and past numbers stay there. Desktop
measurements (the removed desktop-era notes, in git history) do not
apply to this project.

## Where

- **ares** for everyday numbers: `n64/profile/ares_run.sh ROM OUTDIR "10 30"`
  runs a ROM headless and keeps the debug log and screenshots (the times
  are screenshot times in seconds; the run ends at the last).
  [`TESTING.md`](TESTING.md) covers setting ares up and the other scripts.
- **The EverDrive 64** when the question is about the hardware (timing that
  ares may not model, RSP/CPU races, cache behaviour) or before a default
  changes on ares numbers that are close. `EXTRA_CFLAGS=-DN64_HW_LINE` puts
  the numbers on the screen, as there is no log there: the average of frames
  480 to 1200 (`AVG`, kept) in turn with the last 60 frames (`NOW`): frames a
  second, and ms a frame for the run stage, the PPU stage, waiting (a free
  picture buffer and the RDP) and the RDP's busy time, which ares does not
  count. Without touching the pad the frames are those of an ares run.
- **The log on the SD card** (`HWLOG=1`, 2026-12-31; preferred on the console). The ROM
  writes `sdfx_<game title>.txt` to the root of the flash cart's SD card
  (`n64/src/n64_hwlog.c`): every 60 frames the average of each stage, the worst frame
  and its parts, the RDP's busy times, the RSP's idle share, ROM pages read and how often the sound ran dry;
  and every change of the pad. It is written at a press of Start (300 frames apart
  or more) and otherwise every 1,800 frames, so switching off loses the last half
  minute or so; each start of the ROM adds a run to the file. A write's time is
  logged and left out of the frame's. The file's name is on screen for the first 300
  frames; `LOG FAILED` stays. `n64/profile/hwlog.py` reads it, and `--replay` makes the
  pad's changes into a file that plays the same session in ares
  (`-DN64_INPUT_CHANGES`). In ares, which has no SD card, `-DN64_HWLOG_RAMDISK`
  writes to a disk in RAM, reads the file back and compares. It costs about 0.1 ms
  a frame. These builds have no USB log: libdragon waits up to 100 ms for each line
  that nobody reads.
- **Pad scripts** (`n64/profile/pads/play_{smw,jm2,pit}.inc`): made-up button presses that get each
  game into play in ares, for frames heavier than the attract sequences. Build with
  `EXTRA_CFLAGS='-DN64_INPUT_CHANGES=\"/full/path/play_pit.inc\"'`. Levels: Joe & Mac 2 from about frame
  3000, Pitfall from about 1860 and 2640. SMW's gets to the map but not into free play.
- **The native profile host** (`n64/profile/build.sh`, then
  `n64/profile/check_hashes.sh`) for quick exactness checks of the runtime
  on the PC. It is a tool: its run times are not N64 numbers.

## Exactness first

The reference is the **truth build**: the interpret-only build, with every
speedup under test off. A change that promises exact behaviour must leave
game state identical to it. Its flags (2026-12-31):

    make COMPACT=0 SPCDRV=0 RSPDSP=0 FESKIP=0 \
         SCENE=0 RSPBG=0 COMPOSE_RSP=0 BLUE=0

Usually the reference of the part under test is enough and runs far
faster ([BUILD_OPTIONS.md](BUILD_OPTIONS.md)), or, for a new step, the build
before it: a finished step keeps no `=0`. Name the flags of the reference
build with each result.

- `EXTRA_CFLAGS=-DN64_STATE_HASH` logs WRAM, ARAM and S-DSP output hashes
  every 60 frames (`-DN64_STATE_HASH_PERIOD=1`: every frame); compare the
  two builds' logs over the same frames (`n64/profile/state_cmp.py`).
- Check all three test games (Super Mario World, Joe & Mac 2, Pitfall).
- Where a check could pass by accident, plant an error and show the check
  catches it (`PLANT=n` / `SNESRECOMP_PLANT` in the torture test, `n64/tools/cpu_torture.sh`, and
  similar).

An HLE change is not exact by design: say what differs and where it was
checked.

## Speed

- Report **ms a frame** over a stated frame window (for example SMW frames
  360-2400), per game, and which ares clock: `ares_run.sh` uses the
  console-calibrated one when ares has the patch and writes which it used
  to `OUTDIR/timing.txt` ([ARES_TIMING.md](ARES_TIMING.md)). Numbers from the
  two clocks are not comparable, nor are those from before and after 2026-12-30:
  ares now counts all instruction-cache misses (0.2 to 0.6 ms a frame more in
  play, 11 in Pitfall's loading).
- Compare builds over **the same frames**, using medians, and give the
  window. A table that compares different windows has to say so.
- Close results: run again, swapping which build runs first. Code layout
  alone can move small results (`BRINGUP_NOTES.md`, "Code layout dominates
  small comparisons").
- Where the time goes: `make PROFILE=1 PROFILE_START=<frame>
  PROFILE_FRAMES=<n>` samples PCs into the debug log;
  `n64/profile/symbolize.py <elf> <log>` maps them to functions.

## Deciding

Compare two builds window by window (the same frames of both), not by the
median of each: on 2026-12-23 the medians had the wrong sign for a change of
under 1%, and hid windows of 400 ms a frame.

A build option turns on by default only after the owner decides, with its
numbers on all three games; one that measures slower is fixed or removed
rather than left as an option (owner direction 2026-12-04, `AGENTS.md`).
Keep rejected experiments and their numbers in the design notes.
