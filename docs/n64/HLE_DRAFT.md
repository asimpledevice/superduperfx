# The HLE draft (branch `hle-draft`, from 2026-12-08)

Owner direction, 2026-12-08. The exact build emulates the SNES's clock on
the N64 and cannot reach 16.67 ms a frame that way. This branch tries the
other thing: keep what the game can observe, drop the clock.

Branches: `n64-bringup` is the exact reference and stays as it is (it was
brought up to `spc-hle-fallback` at dc4b9d2 before this branch was cut).
`hle-draft` holds everything below, behind `HLEDRAFT=1`; without the switch
the build is the reference. (2026-12-13: `main` now holds `n64-bringup`.)

## Where it stands (summary, 2026-12-13)

The sections below are a log, oldest first; this summary is kept current.
Each line points at the section that has the details.

**Built, behind `HLEDRAFT=1`:**

- A frame is a step of the game's logic; the 65816's work costs no SNES
  clock, and device time moves only by rule ("Device time by rule").
- The SPC700 runs when the game's port traffic needs it, plus a frame's
  share; the game's port writes travel as a list of messages ("The game's
  port writes as a list", "Sound time belongs to the frame").
- Translated 65816 code keeps no time ("Translated 65816 code without the
  timekeeping"); line interrupt handlers do ("Handler time").
- Mid-screen changes by line, frames starting at V-blank ("Mid-screen
  changes in the draft").
- The closed frame: drawing reads only what the hand-over took, as bands,
  with sprite flags once a band and a band's lines in one call ("The
  hand-over", "The rest of a band in one call").
- Opt-in, off by default: sprites made by the RSP (`OBJRSP=1`; slower in
  SMW by 0.7 ms a frame), and Tier 1 recompiled code (`TIER1=1`, see
  [TIER1_C.md](TIER1_C.md)).

**Exactness** (ares, attract sequences, game RAM against the exact build,
each draft frame matched in order; "Page-by-page comparison"): SMW 347 of
348 frames equal; Joe & Mac 2 900 of 901; Pitfall 391 of 896, and 503 more
differ only in the zero page (its frame counter at $90, offset because
loads take fewer frames). Pictures: closed and deferred drawing equal to
live drawing on all three games, with planted errors caught. With input
(Start every 90 frames) all three reach their first stage; those pictures
were checked by eye only.

**Speed:** not yet at 16.67 ms a frame. The latest whole-frame figures
(ares console timing, [TIER1_C.md](TIER1_C.md), "Where the frame goes"):
Joe & Mac 2 28 ms (frames 1500-1560), SMW 35 ms (1560-1620, without Tier
1), Pitfall 109 ms (1560-1620, of which the sound CPU 45.8 ms).

**Not done or not checked:**

- Sound output has never been listened to or compared.
- Sound ticks by real time, and pacing to 60 frames a second (owner
  notes, "Later").
- Not run on the console; ares only.
- Frames with NMI off and no polls end only when the game next waits; a
  translated loop that neither polls nor parks leaves only by the step cap
  ("Device time by rule", "Open").
- Unexplained: Joe & Mac 2's present step grew 1.3 ms with the band
  change; SMW's hand-over takes 2 ms where the others take under 1;
  `OBJRSP=1` is slower in SMW.
- The planner (stage S1) is designed, not built.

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

**2. Tried and taken back: the CPU's work costing no time (2026-12-08).**
Built: no clock charged by translated code or the interpreter; device time
moved only by the frame driver, by a parked game going to its deadline,
and a little at each read of a timed register or a sound port (so a loop
waiting on one ends). SMW hung in boot, at its second sound upload
($00:8085, waiting for $BBAA).

Cause, shown on the host by replaying the build's port writes into the
SPC700: the game ends the first upload, clears the four ports and writes
$FF to port 1 to ask the driver for another transfer. On the SNES about
31,000 SPC cycles of CPU work lie between the driver's start and that $FF
(the exact build: 4a627 to 5227c). With the CPU's work costing nothing
they were 65 cycles apart. The driver takes the ports it finds at its
start as old values and acts on changes, so a $FF already there is never
seen. Giving each port write a line of device time did not help: what the
driver needs is the time the game's own work took.

So the amount of work the CPU does between two things it says to the SPC
is information the SPC side depends on, and it cannot be thrown away. The
draft keeps a clock that moves with the CPU's work. What it may drop is
exactness: the clock can be coarse (a block's cost at its end, one access
speed, no refresh pauses), nothing needs to be scheduled against it inside
a frame, and the bookkeeping that exists only so that a later exact event
sees the right state (bus latch, bus address, write counts where nothing
reads them) can go. The code of this trial was reverted; step 1 stands.

**The order from here.**

3. **A coarse clock.** Charges by block, not by instruction and access;
   no refresh pause; the exactness bookkeeping out of the emitted code.
   Checked by frame alignment against the exact build, as step 1 was.
4. **Nothing scheduled inside a frame**: no beam events, the SPC caught
   up at port accesses and at the frame's end only; status polls answered
   by rule where that saves a walk of the beam.
5. **Sound by tick** (with the C driver: passes per frame, port writes in
   order between them, each write left long enough to be seen).
6. **RAM without the bus** where the translator does not already do it.

(2026-12-13: 3 was overtaken: the 65816's work costs no clock at all
("Step 1 of that order on the N64"). 4 became "Device time by rule"; the
beam walk stays. 5 is not done as written (what was built instead: "The game's
port writes as a list", "Sound time belongs to the frame"; ticks by real
time are under "Later"). 6 is not done as a step of its own; Tier 1's
proved WRAM accesses are direct ([TIER1_C.md](TIER1_C.md)).)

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
- 2026-12-16: sound's design for the draft is now
  [SOUND_PER_FRAME.md](SOUND_PER_FRAME.md) (owner decision).

## Not checked (as of step 1, 2026-12-08)

The console. Any game but SMW. Input (every run so far is the attract
sequence). The picture has not been compared with the exact build's.
Sound was not compared (it is expected to differ once frames differ).

(Later sections cover Joe & Mac 2, Pitfall, input and the picture; the
summary at the top says what is still unchecked.)

## Sound messages by order, not by time (host trial)

`tools/n64/spc_hle/harness.c --ordered N [--frame C]` replays a port trace
with its times ignored. A write goes in at once, unless that port was already
written: then the SPC700 first runs until it is polling again (a port read
repeated at the same place). With `--frame C` the SPC700 also gets C cycles
of running time per frame. Super Mario World, SPC700 interpreter, host only:

- The trace of the build that hung (step 2) now boots: all 11,988 boot-ROM
  replies equal the exact run's and the driver starts.
- "Hold until the port is read once" is not enough: the boot ROM reads port 0
  three times before acting on a block's end. This hung the same way.
- A 95,306-write play trace with `--frame 17066`: both uploads complete, no
  hold ran out, 46,229 writes were held for 2.16 M SPC cycles in all (47 per
  write). Notes started: 1,761 against 1,741 by time (the ordered run ran 1%
  longer); instruments chosen equal but for 2 of 47 writes; 3,815 of about
  20,500 S-DSP writes differ, mostly pitch and volume written a tick apart.

Not tried: the C driver, the N64, any other game, and what it sounds like.

## The frame's order (owner direction, 2026-12-08)

1. Blue runs the 65816's logic for the whole frame.
2. The SPC700's logic for the whole frame.
3. Green hands the frame's work to the RSP and Blue begins frame N+1.
4. The RSP runs the S-DSP's work for frame N.
5. The RSP runs the PPU's work for frame N.

So the CPU is on N+1 while the RSP is on N and the RDP follows it. For 3 to
5 the picture's memory (VRAM, OAM, CGRAM) needs two copies, swapped at the
frame's end, so that frame N+1's writes do not reach what the RSP is
drawing (owner's choice; the memory it costs is part of the deferred
memory-budget work). Not started.

(2026-12-13: steps 2 and 1 were done on 2026-12-08, and step 3's hand-over
(the closed frame) on 2026-12-09; the CPU still does the drawing stage
before the game's next frame. See the sections below and the summary at
the top.)

Inside the game's run the SPC700 runs only when the game makes it:

- the game reads a sound port with something written and not yet taken in:
  the SPC700 runs until it writes one of its own ports (it has answered);
- the game writes a port it has already written and the SPC700 has not
  taken in: the SPC700 runs until it is polling again;
- otherwise at the frame's end, for the frame's share (17,088 cycles) less
  what the above already took.

"Polling again": a port read repeated at the same place since the last
write went in, a wait loop on a port, or an idle pass skipped.

### Step 2 of that order on the N64 (done, 2026-12-08)

`HLEDRAFT=1`: `RtlApuWrite`, `rtl_sync_apu_to_cpu_locked` and the frame
boundary in `runner/src/common_rtl.c`; the signals in `runner/src/snes/
apu.c` and `apu_native.inc`. The 65816's clock no longer moves the SPC700
(`bridge_apu_flush` does nothing). The clock is still counted for the
65816 itself and the beam: step 1 of the order is next.

SMW in ares, no input, 75 s: both uploads complete, no hold ran out, title
screen and attract demo look right. Frame alignment against the exact
build: 396 of the 474 draft frames the exact log reaches are equal to an
exact frame, in order (step 1 alone: 432 of 513); draft frame 473 is exact
frame 551, the boot being 78 frames of clock shorter because the SPC700
answers at once. The frames with no equal were not looked at.

Three things found on the way:

- A read must stop at the answer, not at "polling again". SMW waits for the
  boot ROM's echo of the last block; run on, the driver starts and clears
  the port, and the game waits for ever.
- The engine can come to the port-read sync more than once for one read of
  the game's, so an answer stands until the game writes, or has read it
  four more times (`kDraftRereads`). That number is a guess that works for
  SMW.
- Translated SPC code reads ports with an inline load by default
  (`SPCPORT=1`); the draft turns that off so the runtime sees the reads.

Not validated: sound output (not listened to, not compared), any other
game, input, the C driver, the console.

### Step 1 of that order on the N64 (done, 2026-12-08)

The 65816's work costs no SNES clock: translated code charges nothing
(`jit816.inc`, four places) and the interpreter's steps add nothing
(`BRIDGE_CPU_CLOCKS`). Device time, which now only the beam uses, moves
when the game parks (straight to the frame's end, or to the H/V
comparator's latch if that is sooner), by a tenth of a line at each read
of a timed register ($4210-$4212, $2137, $213C/D/F) so that a loop on one
ends, and by what a DMA costs. This is the trial of step 2 above again;
it hung then only because the SPC700 was on that clock.

A requested SPC700 run now ends where the awaited thing happens
(`g_apu_draft_arm`, `g_apu_draft_stop`), not a slice later, and a wait
loop on a port is skipped one pass at a time during it.

SMW in ares, no input, 60 s, per-frame game-RAM hashes against the exact
build: 345 of the 347 draft frames the exact log reaches are equal to an
exact frame, in order. Draft frame 346 is exact frame 551: boot and
loading take 205 fewer frames, each load being one frame however long it
runs. No frame ran past its end without parking. Title screen and attract
demo look right. The exact build from this tree gives the same 14 state
hashes as before (game RAM, sound RAM, S-DSP output).

Known gaps:

- A frame that never parks and never reads a timed register has no end
  but the interpreter's step cap; translated code looping without either
  would not return. No such frame in SMW's boot or attract demo.
- A line interrupt is serviced when the parked game's device time reaches
  it and again when the field is drawn (the wart from step 1).
- With NMI off a frame ends only by the game's own polling, so sound gets
  no frame share during a long load.
- Not validated: sound output, input, any other game, the C driver, the
  console. Speed was not measured (owner: not yet).

### Joe & Mac 2 and Pitfall in the draft (2026-12-08)

Both built with `HLEDRAFT=1 ROMPAGING=1`, ares, no input, 90 s.

**Pitfall** boots and reaches its attract demo; the picture looks right at
30, 60 and 90 s. 1,228 frames in the time the exact build ran 342 (its
loading is about 300 ms a frame in the exact build). 10 frames in 1,200
ran past their end and 5 of those never parked.

**Joe & Mac 2** shows its first logo and its sound driver then crashes
(the SPC700 ends up running page 0), after which every frame waits out
two 200,000-cycle limits: about 380 ms a frame. Two causes found, one
fixed:

1. Fixed: the bridge re-synced the SPC700 after every port write, and in
   the draft that sync ran a driver pass. SMW's "four re-reads" allowance
   was a patch over the same thing and is gone.
2. Not fixed: holding an overwrite until the earlier write is taken in is
   wrong for this game twice over. It clears port 0, writes three
   parameter ports and then the command to port 0 within 29 SPC cycles:
   one message. (Handled: no hold when the SPC700 has not run since the
   earlier write.) And its loader echoes $DD and reads the game's reply 9
   cycles later; the game reads the echo and writes at once, the write is
   held, and the loader reads the old value and falls out of step.

Tried and taken back: no hold once the SPC700 has answered. Joe & Mac 2
still crashed and SMW no longer booted, which shows SMW needs the hold
(its driver must run between the end of the first upload and the $FF that
asks for the second) where Joe & Mac 2 must not have it. What tells the
two apart on the SNES is how much work the game did between the two
writes: 31,000 SPC cycles' worth in SMW, 9 in Joe & Mac 2. Order alone
does not carry that.

**Game RAM against the exact build:** neither game has a frame equal to an
exact frame after frame 1 (SMW: 346 of 347). Not looked into.

Open (owner's call): give the SPC700, at each port access, running time
for the work the 65816 has done since the last one. That needs a count of
that work; it need not be exact and nothing has to be scheduled against
it.

### The game's port writes as a list (owner's idea, done 2026-12-09)

The hold rule is gone. The 65816's writes to the four sound ports are a
list of messages (`runner/src/snes/apu.c`, `apu_draft*`):

- **The writer always appends.** A write to a port the newest message has
  not written joins that message; a second write to the same port starts
  the next. So several ports written together travel together. Only a
  full list (64) makes the writer wait.
- **The reader does not always remove.** Every read of a port returns the
  current message's value. The SPC700 moves to the next message only when
  it comes back to a port it has already read in the current one and that
  one has been current for 24 SPC cycles (`kApuDraftDwell`). A wait loop on
  a port looks each pass; an idle pass is not skipped while a message
  waits.
- The SPC700 still runs when the game reads a port (until it answers, or
  is polling with nothing left to take) and for the frame's share.
- The SPC700's own ports are as they were: one value each.

Also needed: translated SPC code ends its block after a write to one of
its ports, so a read-driven run stops at the answer (it ran a 4,096-cycle
slice on per byte of an upload before).

ares, no input, `HLEDRAFT=1`:

| | frames | list at most | list full | reads run to the limit |
|---|---|---|---|---|
| SMW, 60 s | 584 | 3 | 0 | 0 |
| Joe & Mac 2, 90 s | 1,639 | 2 | 0 | 0 |
| Pitfall, 90 s | 1,696 | 1 | 0 | 15 |

SMW: 346 of 347 comparable frames equal the exact build's, in order, as
before. Joe & Mac 2 reaches its title screen with its driver running (it
crashed under the hold rule); its loader's messages and replies are in the
exact build's order. Pitfall reaches its attract demo.

Not looked into: Pitfall's 15 reads that ran the SPC700 200,000 cycles
without an answer; why neither Joe & Mac 2's nor Pitfall's game RAM equals
an exact frame after frame 1. Not validated: sound output, input, the C
driver, the console. The dwell of 24 cycles is a tuning value: the boot
ROM re-reads a port over about 20 cycles.

## The CPU section checked against the exact build (bd9e8e0)

Method: both builds print a hash of each of the 512 pages of game RAM every
frame (`-DN64_STATE_PAGES_FROM/TO`, and `-DN64_STATE_DUMP_PAGE=n` for the
bytes of one page); each draft frame is matched to the exact frame with the
fewest differing pages, in order. ares, no input.

| Game | Draft frames compared | Equal to an exact frame | What differs |
|---|---|---|---|
| Super Mario World | 566 | 347 of the 348 the exact run reaches | one frame during boot |
| Joe & Mac 2 | 250 (the exact run's reach) | 250, the stack page set aside | bytes below the stack pointer |
| Pitfall | 701 | 385, the stack page set aside; 311 more but for one counter | a 16-bit frame counter at $90 |

- **Stack page.** Draft and exact interrupt the game at different points of
  its idle loop, so the dead bytes below the stack pointer differ. Nothing
  reads them.
- **Pitfall's counter.** The game counts frames at $90/$91. Loads take fewer
  frames in the draft (the 65816 costs no clock), so after a load the
  counter is offset by the frames saved. After the last load in the run it
  is the only byte of 128 KB that differs.
- **During loads** a draft frame holds what the exact build spreads over
  several, so those frames match no exact frame; the match resumes after.

### Sound time belongs to the frame

Pitfall found a hole. After a small first upload its sound program waits
about 3 s on its own timer while the game spins reading a port. The draft
ran the SPC700 200,000 cycles for each such read (15 reads, 3 s of sound
time inside one frame), and the game then timed out and went another way.

Rule now:

1. During a game's read, a SPC700 found waiting on one of its timers, with
   the frame's share of sound time (17,088 cycles) used, is waiting for
   time and not for the game. The read ends there.
2. A read with nothing pending runs the SPC700 only within the share.
3. Sixteen such reads in a row are the game waiting on the sound chip. It
   is parked: device time goes to the frame's end (or to where the H/V
   comparator latches) and the frame ends.

Handshakes (uploads) use no timer and are not bounded by this; they still
complete inside the frame. After: Pitfall 0 reads to the limit (was 15).

### Frames that never park

Pitfall has frames that take 9 frames of SNES clock and do not park. They
are a delay loop that counts H-blanks on $4212: about 44,000 reads of the
register for 17 frames of delay, the same 17 frames the exact build takes.
Correct, but each read moves device time a tenth of a line. Answering such
polls by rule is the next step's subject.

### With input

Start pressed every 90 frames from frame 300 (`-DN64_INPUT_SCRIPT`), 120 s
in ares: Super Mario World reaches the overworld, Joe & Mac 2 and Pitfall
their first stages. No reads to the limit, the message list never above 3.
Pictures checked by eye only; these runs have no exact counterpart because
the same frame number is a different moment of the game in the two builds.

Not checked: sound output (not listened to, not compared).

## Translated 65816 code without the timekeeping (83b8321)

With no clock to charge, translated code in the draft no longer emits:

| Was emitted | Per | Now |
|---|---|---|
| speed lookup and sum (3 instructions) | access to plain RAM or ROM | gone |
| open-bus latch (1) | same | gone |
| cartridge bus address (3) | same | gone unless the cartridge is an SA-1 |
| fixed cost, page-cross penalty | instruction | gone |
| time test | branch; instruction that cannot reach C | gone |

Kept: the write count (the wait detector tells a loop that stores from one
that waits by it), the step count, the countdown register and the test
after an instruction that can call a C bus function, since that is the only
place the clock moves.

One documented difference: after a fast access the open-bus latch is not
updated. A slow access still finds the instruction's last byte there, which
is what an absolute read of an unmapped register returns on the SNES; after
indirect addressing the value can differ.

Check: every frame's game RAM, sound RAM and DSP output hash is the same
before and after in Super Mario World (463 frames), Joe & Mac 2 (1,361) and
Pitfall (1,606). Frame run time at the same frame, per-frame hashing on:
SMW 24.1 to 22.5 ms and 35.4 to 31.1 ms; Joe & Mac 2 13.6 to 13.1 ms;
Pitfall 14.9 to 14.5 ms. The exact build's 552 reference frames re-hashed
identical after all of this section's and the next's changes.

## Device time by rule (844f8b6)

What the plan said: answer hardware polls by rule and drop the beam clock.
What turned out: a poll cannot be answered without a time. `$4212` alone
serves loops that wait for V-blank, for its end, for an H-blank edge, for
the pad read to finish, and loops that count lines; telling them apart
means decoding what the game does with the value. So one clock stays,
device time, with these rules for when it moves:

1. The 65816's work: never.
2. A parked game (a stable wait): to the frame's end, or to where the H/V
   comparator latches.
3. A game waiting on a sound chip that is waiting for time: the same.
4. A read of `$4212`: to just past the next change of its bits (a line's
   start or its H-blank's). Two reads a line serve any of those loops.
5. A read of `$4210`, `$4211`, `$2137`, `$213C/D/F`: a tenth of a line.
   (Not to the next V-blank or latch: an interrupt handler's own
   acknowledging read would then end the frame.)
6. DMA: its bytes' time.

And a frame is one pass of the beam: when the clock passes the frame's end
the frame ends, parked or not. The first draft gave an unparked game up to
8 more frames of clock, from when the 65816's work still cost clock; now
the clock running out means the game spent it waiting, and the SNES would
raise the next V-blank there too. One pass means each line's interrupt is
taken once a frame, in line order, as the lines are drawn.

Not done, and why: the beam walk itself is still how lines are drawn, HDMA
applied and the comparator latched as device time moves. It does work only
when time has moved, which is now a handful of times a frame.

Results (ares, no input): no frame runs past its clock in any of the three
games. Pitfall's H-blank-counted delay takes the exact build's 17 frames,
one for one, and its first 180 frames average 10.7 ms of run time, was
79.8. Super Mario World: the same 347 frames in order against the exact
run. Joe & Mac 2: 250 of 250 comparable frames equal.

Open:
- With NMI off and no polls (a long decompression), a frame ends only when
  the game next waits: no picture and no sound share until then.
- A translated loop that neither polls nor parks leaves only by the step
  cap.

## Mid-screen changes in the draft (status rows)

Super Mario World's status row was missing inside a level in the draft and
present in the exact build. Two faults in the draft's frame driver, neither
to do with polls:

1. **The line journal was never switched on.** The engine files each
   display register write under the line the beam stood on and the draw
   replays them line by line (`ppu_rasterBegin` and friends, ppu.c). The
   exact build's driver arms that every frame; the generic driver the draft
   uses did not, so the whole picture was drawn with the last values
   written. Now armed.
2. **Frames began at line 0, not at V-blank.** With the journal on, the
   game's V-blank handler (which blanks the screen while it uploads) was
   filed under the first visible lines: a black band at the top. A draft
   frame now runs from line 225 to line 225, so the handler runs with the
   beam in V-blank, `$4212` says so, and the pad read starts with the
   frame.

After: the level's picture matches the exact build's (by eye, one scene).
No-input runs of the three games as before; SMW the same 347 frames in
order against the exact run. `-DN64_RASTER_LOG_FROM/TO=frame` prints the
journaled writes of those frames.

## Handler time, and how polls are answered (bd1079a)

**Handler time.** Inside a line interrupt's handler the 65816's
instructions cost their clocks again; they are interpreted, since
translated code keeps no time in the draft. A handler that reaches the
line it wants by spending instructions then has its writes filed under
that line. Nowhere else does the 65816 cost clock
(`-DSNESRECOMP_HLE_DRAFT_HANDLER_TIME=0` turns it off).

**`$4212`.** The first read is answered where the beam stands; it is the
read after one that moves the beam to the next edge.

Check, Super Mario World inside a level, one frame's journal in each build:

| | Line interrupt taken | Handler's six writes |
|---|---|---|
| Exact | line 36 | line 37, positions 932 to 1202, 54 clocks apart |
| Draft | line 36 | line 37, positions 929 to 1199, 54 clocks apart |

No game we have is known to need handler time for a cycle-counted delay;
the table shows only that time is kept and lands where the exact build's
does. Cost: Pitfall about 24 interpreted handler instructions a frame, SMW
in a level about 235.

**How waits are resolved, as built.** A loop that reads a beam register is
never parked by the wait detector (such a read marks the lap as not
stable); it runs lap by lap and each read moves the beam, so it always
leaves at the right edge. Parking is for loops that read nothing volatile,
such as a wait on a byte the V-blank handler sets.

**Offer-and-test for pure waits: not built.** Polls that moved device
time, per frame: SMW 1 (5 in a level), Joe & Mac 2 about 3, Pitfall about
36 on average, nearly all in its H-blank-counted delays, which are waits
with work and cannot be shortened. None of the three has a pure wait on a
beam register to gain from it. The statistics line prints the count, so a
game that does will show.

**Controller-busy bit: left as it is.** Answering "ready" always would
hang a game that first waits for the read to begin.

## Page-by-page comparison after the frame-start, `$4212` and handler-time changes (bd1079a)

ares, no input; the stack page set aside; each draft frame matched in order
to an exact frame.

| Game | Draft frames | Equal to an exact frame | The rest |
|---|---|---|---|
| Joe & Mac 2 | 901 (to exact frame 1,129) | 900 | 1 frame during a load (zero page and one other page) |
| Pitfall | 896 (to exact frame 1,102) | 391 | 503 differ in the zero page only; 2 frames during loads differ in 2 or 3 pages |
| Super Mario World | 348 the exact run reaches | 347 | 1 frame during boot |

Pitfall's zero-page differences: the frame counter at $90 in 454 frames
(one off at the run's end), its high byte and scratch bytes $00 to $03 in
the frames around loads.

## The hand-over: the closed frame (step 3 of the frame's order, 2026-12-09)

When the game's frame ends, Green takes out of the live PPU what drawing
that field needs, and drawing reads only that (`close_frame` and
`draw_frame_rdp` in `n64/src/n64_host.c`; `ppu_close*` and `ppu_closed*` in
`runner/src/snes/ppu.c`; `n64_ppu_build_close_vram`):

- the registers and port state as the field starts;
- sprite and colour memory (OAM, CGRAM) at that moment;
- every register write that follows, in order, under the line it comes
  before. The field is walked once on the live PPU, journal and HDMA line
  by line as drawing used to, and a tap in `ppu_write_raw` notes the writes
  (6,144 at most; more are counted and dropped). HDMA is therefore resolved
  at the hand-over: drawing needs neither the DMA unit nor work RAM;
- VRAM: a second copy, brought up to date from the blocks stored to since
  the last hand-over. Drawing reads the copy (`Ppu.renderVram`), and the
  RSP's snapshot is taken from it. The marks of what changed go to the tile
  cache with the snapshot that shows them.

To draw, the closed state is put into the PPU object, the lines are drawn
with the noted writes applied before each, and the live state is put back
(about 1.3 KB each way; the sprite limits' flags, `$213E`, are carried
back). The owner's "two copies, swapped at the frame's end" is done as a
copy of what changed rather than a swap of pointers: a swap has to bring
the other copy up to date with the same blocks, so the cost is the same
and the game's side never moves. Memory: 64 KB for the VRAM copy and about
22 KB for the closed frame.

**Check** (`-DN64_CLOSED_DEFER`, with `RENDER=2 -DN64_PICTURE_HASH`): each
frame is closed and then drawn only after the game has run its next frame.
Equal pictures mean drawing read nothing the game could change. ares, no
input, against a build drawing from the live PPU (`-DN64_CLOSED_FRAME=0`):

| Game | Frames | Software picture | RDP picture against software | Game RAM |
|---|---|---|---|---|
| Super Mario World | 388 | equal | equal | equal |
| Joe & Mac 2 | 745 | equal | equal | equal |
| Pitfall | 785 | equal | equal | equal |

Planted errors are caught: the frame drawn with the live sprite table
(`-DPPU_CLOSED_BREAK_OAM`: 157, 149 and 2 frames differ) and the VRAM copy
not brought up to date (`-DN64_CLOSE_BREAK_VRAM`, SMW: 382 frames). The
deferred order is a check, not a way to run: it waits for the RSP.

Found by the check: the VRAM change marks were handed to the tile cache at
the hand-over, so a frame presented after the next hand-over took two
frames' marks and the following one none (stale tiles on the RDP only).

**What this does not do yet.** Nothing is faster. The CPU still does the
drawing stage's work (bands, palettes, windows, sprite tables, the RDP
command stream) right after the hand-over and before the game's next
frame; only what was already on the RSP (background rows, tile cache,
scene commands, the S-DSP) overlaps the game. The closed frame is what
lets each of those CPU parts move to an RSP overlay without touching the
game's side. One closed frame is kept, enough while the CPU draws it
before the next hand-over; the RSP reading it across a hand-over needs
two. Not checked: with input, a game that writes CGRAM, OAM or VRAM by
HDMA, more than 6,144 writes in a field, time cost, hardware. Pacing on
the N64's vertical interrupt is not added: no frame finishes early yet.

### The closed frame as bands, and what Green's stage costs (2026-12-09)

The hand-over's walk now makes the frame description itself
(`n64_ppu_desc.c`: bands of lines with identical registers, the CGRAM
versions, the sprite table, the VRAM copy's RDRAM address), and drawing
reads a band's registers where the band starts in place of replaying a
write list (`ppu_closedBand`). Two descriptions alternate, so a hand-over
never writes the one being drawn or presented.
`n64/include/n64_ppu_desc_layout.h` gives the offsets for RSP code and is
asserted against the C structures. Nothing on the RSP reads it yet, and it
is not yet written back from the data cache for the RSP.

Lost against the write list: OAM or VRAM written by HDMA while the picture
is drawn is flagged in the description (`N64PPU_DESC_*_CHANGED`) and not
drawn. CGRAM by HDMA is carried (versions).

Check as above (`-DN64_CLOSED_DEFER`, `RENDER=2`): Super Mario World 388
frames, Joe & Mac 2 731, Pitfall 738: software picture, RDP picture and
game RAM equal; the planted sprite-table error is caught (156, 149 and 2
frames). Memory: Super Mario World now starts with under 640 KB above the
heap (the build's own warning line); it ran.

Green's time a frame, ares, attract sequences, no input, medians in us,
builds with `-DN64_PPUSTAGE_PROF -DN64_PRESENT_PROF -DN64PPU_WHY_LOG` (the
timers themselves cost something on every line):

| | SMW | Joe & Mac 2 | Pitfall |
|---|---|---|---|
| Game's frame (Blue) | 27,700 | 13,800 | 19,750 |
| Hand-over (walk, bands, VRAM copy) | 2,050 | 890 | 830 |
| Band registers into the PPU | 320 | 200 | 180 |
| Line builder | 3,490 | 3,810 | 3,880 |
| Software PPU's state-only line | 1,870 | 2,050 | 1,890 |
| Rest of the stage | 900 | 740 | 740 |
| Issuing RDP commands | 2,670 | 1,770 | 1,790 |
| Audio pump | 970 | 920 | 890 |
| Rest of present | 580 | 690 | 260 |
| Green in all | 12,860 | 11,070 | 10,460 |

No line fell back to the software PPU in these runs. 98 to 99% of lines
are like the line above; the builder still spends about 2.6 ms a frame on
those, and about 1 ms on the one or two lines a frame it builds in full
(sprite table and sprite verdicts most of it). Against the write-list
version the stage is 0.2 to 0.4 ms shorter. Not looked into: why SMW's
hand-over is 2 ms where the others' is under 1.

### The state-only line, once a band (2026-12-09)

For a line the RDP draws, the stage called the software PPU's state-only
line (`ppu_runLineState`), about 1.9 ms a frame. What it leaves for the game
is the two sprite-limit flags (`$213E`, time over and range over); the rest
is host bookkeeping for software drawing (whether the line has sprites, the
write log's line, the widescreen history). Drawing a closed frame now asks
the same sprite evaluation once a band for the band's lines
(`ppu_closedSpriteFlags`) and makes no per-line call. Lines the software PPU
draws evaluate for themselves as before.

Check (`-DN64_CLOSED_FLAGS_CHECK`: each band both ways from clear flags):
the three games' attract sequences never set a flag, so they show nothing.
`n64/tools/ppu_test_rom.py --crowd 48` puts 48 sprites on a few lines: 254
of 256 bands set a flag, none differs; with a planted error
(`-DPPU_CLOSED_FLAGS_BREAK`) all 254 differ. Game RAM of the three games
equal to the earlier runs (390, 747 and 787 frames).

Stage time a frame, same measuring builds as above, us: Super Mario World
8,640 to 6,420; Joe & Mac 2 7,690 to 5,760; Pitfall 7,520 to 5,480.

Kept as it was: the flags are only ever set on this path, never cleared
(the line that clears them at the top of a frame is not run by hosts that
draw lines 1 to 224), in the exact build too. A game that reads them would
see them stay set.

## Sprites made by the RSP: `SceneCmd_Obj` (opt-in, `OBJRSP=1`)

First slice of moving the builder's work to the RSP. With `HLEDRAFT=1
OBJRSP=1` the RSP reads the closed frame's sprite table (544 bytes in the
frame description) and makes the sprite tile rectangles for one priority,
up to 32 rows a command. The CPU still decides which lines qualify (the
sprite verdict) and issues the commands; it no longer builds the strips.
`OBJRSP=0` keeps the CPU records and is the reference.

Checks (ares, `RENDER=2`, picture hashes against the software picture):

| Check | Result |
|---|---|
| Super Mario World, 389 frames | 0 frames differ |
| Planted error (`-DN64_OBJ_RSP_BREAK`: the two sizes swapped) | 292 of 296 logged frames differ |
| JM2, 746 frames | pictures and game RAM equal |
| Pitfall, 786 frames | pictures and game RAM equal |
| PPU test ROM, 31 scenes (101,909 sprite lines on this path) | 0 frames differ |

The jm2 run's last log window had no sprite lines on this path, so its
sprite coverage is uncertain. These checks were run at f08e269; the palette
change in 4e43d3e was only compiled and timed.

Cost (attract, medians, us a frame; OBJRSP=0 -> OBJRSP=1 at 4e43d3e):

| Game | Green's stage | Present | Sum |
|---|---|---|---|
| Super Mario World | 6,442 -> 6,683 | 4,221 -> 4,669 | +689 |
| jm2 | 5,729 -> 5,326 | 3,695 -> 3,921 | -177 |
| Pitfall | 5,523 -> 5,228 | 2,994 -> 3,166 | -123 |

One game is slower, so the default is `OBJRSP=0`. The cause in Super Mario
World is not established: it issues only about 6 sprite commands and 2-4
palette loads a frame, so the number of commands is not it. The slice removes only the strip building; the
verdict, the line lists and the command issuing stay on the CPU, and the RSP
scans the 128 sprites once per command. The gain is expected when those go
too, which is the rest of this step. Not measured on hardware.

## The rest of a band in one call (5a29896)

Splitting the line builder's time showed where it goes: 99% of a frame's
lines repeat the line above (about one line a frame is built in full), yet
each of them still went through `n64_ppu_build_line`, about 8 us a line in
ares. In the closed frame a band's registers, CGRAM and OAM are fixed, so
`n64_ppu_build_same_lines` now takes the lines after a band's first in one
call, and a row whose sprites in range are the row above's takes the row
above's sprite answer without anything being worked out (a per-row
"changed" bit, made with the sprite line masks). Mode 7, mosaic, sprite-only
colour math and sprite plane rows keep the line-by-line path.
`-DN64_BAND_LINE_BY_LINE` keeps the old loop for every line.

Cost (ares, attract, medians, us a frame; before -> after):

| Game | Green's stage | Present | Sum |
|---|---|---|---|
| Super Mario World | 6,442 -> 5,050 | 4,221 -> 4,264 | -1,349 |
| JM2 | 5,729 -> 3,356 | 3,695 -> 4,995 | -1,073 |
| Pitfall | 5,523 -> 3,523 | 2,994 -> 3,203 | -1,791 |

JM2's present step grew by 1.3 ms while its stage fell by 2.4 ms; why is
not established (the present step includes waiting, so work that used to
overlap the stage may now show there).

Checks (ares, `RENDER=2`, RDP picture against the software picture):

| Check | Result |
|---|---|
| Super Mario World, 389 frames | pictures and game RAM equal |
| JM2, 746 frames | pictures and game RAM equal |
| Pitfall, 786 frames | pictures and game RAM equal |
| PPU test ROM, all scenes | 0 frames differ (most scenes do not enter the band path) |
| Crowd test ROM (`--crowd`), 60 s | 0 frames differ |
| Planted error (`-DN64_SAME_LINES_BREAK`: every row taken as unchanged), crowd ROM, 60 s | 23 frames differ |

The planted error does not show in the three games or in the PPU test
ROM's standard scenes: there the sprite answer does not change inside a
band. Only the crowd ROM exercises the "changed" bit. Not measured on
hardware.

## The planner, stage S1: design notes (2026-12-09, not built yet)

See `docs/n64/CPU_INVENTORY.md` for the stages. Notes for writing it:

- **Mechanism.** Green queues `Plan` and then runs an `rspq` block whose
  commands the RSP wrote (`rspq_block_run` on a block header in RDRAM: the
  queue's CALL fetches the list from RDRAM after `Plan` has written it).
  The list ends with `RSPQ_CMD_RET` for the block's nesting level.
- **When.** Only a frame whose every line is an RDP line drawn wholly by
  the scene (modes 0 and 1, `scene_bg`, `obj_scene`, no plane rows, no
  compose or software line). Any other frame is issued by the CPU as
  before. Needs `OBJRSP=1` (sprites from the sprite table).
- **What S1 still takes from the CPU:** the groups of equal lines (a, b and
  the `N64PpuLine`), and the palette address for each band, palette mode and
  kind (the CPU still asks the tile overlay to make the plain ones and
  makes the math ones).
- **The RDP words the CPU path sends today** (captured with rdpq's debug
  log, SMW, one frame), which the planner's own commands must send:
  - Backdrop of a span, rows a..b: `SYNC_PIPE`; `SET_SCISSOR`
    `ed000000|x0<<12|y0`, `x1<<12|y1` (10.2 fixed point, screen
    coordinates); `SET_COMBINE fc887f10 88fdf6fb` (flat, prim);
    `SET_OTHER_MODES ef000cf0 00000200` (1-cycle); `SET_PRIM_COLOR fa000000
    RRGGBBAA`; `FILL_RECT f6000000|x1<<12|y1`, `x0<<12|y0`.
  - Start of a scene pass: `SYNC_PIPE`; the scissor again with x1 one
    subpixel unit less (copy mode's right edge is inclusive: rdpq's fixup);
    `SET_OTHER_MODES ef208000 00000001` (copy, TLUT, alpha compare).
  - Palette load: `SET_TEX_IMAGE fd100103 <address>`; `SET_TILE f5804300
    07080200`; `LOAD_TLUT f0000000 073fc000`.
  - A scene command ends with `SYNC_LOAD`, `SYNC_TILE`, `SYNC_PIPE`.
- **rdpq's shadow state** is not updated by raw words. After the list the
  CPU must set scissor and mode itself before drawing (the status line
  does; the next frame's attach and fill mode do).
- **A background command** is one word: the scene overlay's id, command 0,
  the job's RDRAM address (`SCJ_*`, 48 bytes). A sprite command: command
  2 (`SOJ_*`).

## Two VRAM copies in turn, read by the RSP as they are (3b2ed6e)

Before: the hand-over copied the changed VRAM blocks into one copy, then
`n64_bgrsp_sync_vram` wrote back all 64 KB from the data cache and had the
RSP copy all 64 KB into its snapshot, and the scene invalidated all 64 KB.
Now the closed frame keeps two copies taken in turn, each updated with the
blocks stored to in this frame and the one before, written back block by
block as copied, and handed to the RSP as they are (`n64_bgrsp_use_vram`).
The RSP's snapshot buffer is no longer allocated in the draft (SMW starts
with 696 KB free instead of 660).

Checks (ares, `RENDER=2`): pictures and game RAM equal to the live draw,
closed and deferred, on SMW (389 frames), JM2 (686/745) and Pitfall
(738/778); the planted error (`-DN64_CLOSE_BREAK_VRAM`) differs in 337,
723 and 482 frames.

Cost, medians over the same frame windows (us a frame, Green's stage plus
present): SMW 9,314 -> 8,986 (-328; the hand-over itself +140, as it now
copies two frames' blocks), JM2 8,351 -> 8,378, Pitfall 6,726 -> 6,747
(level).

Note on method: earlier tables in this file compared medians over each
run's own windows. Recomputed over matching windows, their conclusions
stand (the RSP sprite command +689 in SMW; the band path -1,349, -1,082,
-1,854). Compare over matching windows from here on.
