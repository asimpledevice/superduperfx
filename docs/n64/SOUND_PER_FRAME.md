# Sound per frame (the HLE draft's sound design)

Owner decision 2026-12-16 ([TODO.md](TODO.md), section 2): sound follows
the HLE draft's per-frame standard. The draft dropped the 65816's clock for
a frame of game logic; sound drops the SPC700's clock for the driver's
ticks, counted per frame by real time. This is the design for `hle-draft`;
it is built behind `SNDFRAME=1` (with `HLEDRAFT=1`), and `SNDFRAME=0` (the
cycle-kept SPC, with `SNDRT=1` or without) stays the reference.

## Why

At the right tempo (`SNDRT=1`, 2026-12-16) sound is about a third of the
CPU's time in SMW and over 40% in JM2 and Pitfall: about 5.4 and 7.2 ms of
CPU for each sixtieth of a second of sound in SMW and JM2. The driver's own
work is a small part of that (Pitfall, measured 2026-12-14: its C about 15%
of its sound time). The rest is keeping an emulated SNES in step around the
driver: SPC time to the cycle, a model of the S-DSP run sample by sample on
the CPU for exact read-backs, bookkeeping on every store so the RSP sees
sound RAM as the SPC700 would, the boot ROM's handshakes byte by byte.

An N64 game's sound engine is called once a tick, writes a command list for
the RSP and returns. A SNES driver has the same shape: it does nothing
between its timer's ticks, and in a tick it steps the song and writes some
S-DSP registers. The music is written at the tick's resolution. So the
driver can be run as the N64 would run its own engine.

## The design

1. **A frame's ticks.** At each frame's end the runtime works out from
   real time how many of the driver's ticks are due (the timer's period,
   the fraction carried to the next frame) and runs that many passes of
   the lifted driver, one after another. No clock runs inside a pass: no
   cycle count, no catch-up before an I/O access, no stack of its own to
   stop a pass mid-way. The timer the driver waits on reads one count. A
   driver whose main loop polls (Pitfall) is run a turn at each event of
   the timers it reads, and a turn after a port changes.
2. **Time between ticks only.** Sound time (the sample count, the timers)
   moves from one tick to the next in one step. A tick's S-DSP writes are
   dated at its sample: rhythm is exact to the tick, a write's place
   inside the tick is not kept.
3. **Ports as a mailbox.** The 65816's writes go in the list they go in
   now; the driver takes them at its passes. The SPC's replies are there
   for the 65816 to read, with no sound run behind a read. A game that
   writes and waits for the reply (a read with something written and not
   yet taken) gets the next tick run early, borrowed from the frame's
   count, until it answers.
4. **S-DSP writes as a list** for the back end, stamped by tick; read-backs
   (ENVX, ENDX, OUTX) from the values the back end last published, at most
   a frame old. The S-DSP model on the CPU is not run sample by sample.
5. **Stores are plain stores.** Sample data and the echo ring are made
   consistent for the RSP at the frame boundary (the lines changed in the
   frame), not by bookkeeping on every store.
6. **Uploads are transfers.** The boot ROM's upload protocol and the
   driver's own transfer are recognised and the blocks copied by the
   runtime, not run byte by byte.

What stays: the driver's code is the lifted C as now. Code the lift does
not cover, or sound RAM that no longer holds the lifted image, is handed to
the SPC700 as now, and the SPC700 keeps the clock it needs while it has the
driver; it is given the frame's sound time back as cycles. The general path
(`SNDFRAME=0`) stays for drivers this does not fit.

## What it gives up

- Sound is no longer comparable with the exact reference, by state or
  sample: it is checked by listening (and by the game's state staying
  sane: game RAM may differ where the 65816 reads sound replies).
- An S-DSP write lands at its tick's sample, not its cycle.
- A read-back can be up to a frame stale.

## Order of work

Each step measured on the three games (whole frame, ares, the same
windows) before the next.

- **Step 1, the tick clock** (items 1 to 3).
- **Step 2, the S-DSP side** (item 4).
- **Step 3, stores** (item 5).
- **Step 4, uploads** (item 6).

## Log

(Results are added here as the steps are built.)

**Step 1, first cut (2026-12-16), slower; not kept as is.** Built:
passes with no cycle count (`HLE_CYC` empty), time moved only between the
events of the timers the driver reads, the sample edges in one step
(`apu_dspEdges`). Two corrections were needed before SMW ran:

- A port read with nothing pending that ran no sound (the ports as a
  mailbox), with the driver's next tick run early for a game that keeps
  reading: SMW never left its first frame (it reads its ports many
  thousands of times; an early tick moves sound time a timer period at
  once). Taken out; the draft's rule is back for such reads.
- A pass with no time in it cannot wait: SMW's driver runs its own block
  transfer as C inside a pass and waits on port 0, and nothing could
  answer. Now a read of a port or a timer's counter inside a pass takes 8
  cycles, and a pass stops there when the catch-up has ended (the driver's
  stack again), going on in the next.

ares, `HLEDRAFT=1 TIER1=1 FEPARK=1 FEDEFER=1`, the same frames, medians of
60-frame windows, against `SNDRT=1`:

| | frames | run stage | whole frame |
|---|---|---|---|
| SMW | 540-1680 | 22.69 -> 22.74 ms (+0.2%) | 31.40 -> 31.55 ms (+0.5%) |
| JM2 | 540-2700 | 14.62 -> 17.61 ms (+20.4%) | 31.80 -> 33.64 ms (+5.8%) |
| Pitfall | 540-1980 | 18.69 -> 31.04 ms (+66.1%) | 25.70 -> 38.49 ms (+49.8%) |

(The machine was loaded by other runs; ares's console timing does not
depend on that, but how far each run got does.) Not yet looked into. A
likely cause, not checked: a polling loop's quiet turns were skipped
before (a turn that changed nothing was not run again until something it
reads changed); here a turn runs at every count of every timer it reads.
