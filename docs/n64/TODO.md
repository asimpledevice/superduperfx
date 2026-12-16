# N64 TODO

Open work, one line an item, with where it is written up. Rewritten
2026-12-13 from a review of every document; the old list, with its
measurements, is [WORKLOG_2026-11.md](WORKLOG_2026-11.md), and the steps
since 2026-12-01 are in [CPU_REDESIGN.md](CPU_REDESIGN.md). How to measure:
[MEASURING.md](MEASURING.md). When an item is done, strike it through with
the date and where the result is written, or remove it.

Every number in the documents is from ares unless it says EverDrive, and
most predate ares's console-calibrated clock (the default of
`n64/profile/ares_run.sh` since 2026-12-08, [ARES_TIMING.md](ARES_TIMING.md)).
ares does not time the RDP.

## 1. On the EverDrive

The defaults of 2026-12-01 to 12-04 (hash, `DMABULK`, `BEAMSPARSE`,
`PORTKEEP`, the JIT options, `SPCDBT`, `SPCPORT`, `RSPDSP_STREAM`, `SCENE`)
have been measured only in ares. A new ROM set of the three games is the
first step for most of these.

- Whole-frame time of the default build, per game, against ares's console
  clock ([ARES_TIMING.md](ARES_TIMING.md)).
- RDP and RSP time of the scene: `p` and `t` on the status line, per-tile
  against groups of 8 (ROMs sent 2026-11-24; [WORKLOG](WORKLOG_2026-11.md),
  "PPU"), and present's `[present] waited` with `N64_PRESENT_ASYNC`.
- The audio split (`RSPDSP_STREAM`) and the SPC translator (`SPCDBT`):
  correctness and frame time against `=0` ([RED_DESIGN.md](RED_DESIGN.md),
  [SPC_TRANSLATOR.md](SPC_TRANSLATOR.md)).
- Echo prefetch: voice-major with and without `RSPDSP_VM_ECHO_SYNC`, with
  the `RSPDSP_SCREEN` test ROM ([RED_DESIGN.md](RED_DESIGN.md)).
- Listen: the RSP S-DSP against the C one; `RSPDSP_PMOD_HLE=1` against the
  exact default; SPCHLE ([SPC_DRIVER_HLE.md](SPC_DRIVER_HLE.md)).
- A long soak of `JIT816` per game (the register test passed 2026-11-24).
- Composed lines flicker (EverDrive 2026-11-25); `N64_COMPOSE_POSTCHECK`
  and `N64_COMPOSE_WAIT` were built to find out why and never reported
  ([BRINGUP_NOTES.md](BRINGUP_NOTES.md), [HARDWARE_MAP.md](HARDWARE_MAP.md)).
- A CPU store to DMEM that is lost: cause unknown, read-back workaround in
  place (`rspq_ring_readback_bad`; [BRINGUP_NOTES.md](BRINGUP_NOTES.md),
  "Hardware freeze").
- `ROMPAGING`: the default since 2026-12-14 (owner decision), still not
  run on hardware; re-measure its +3.5 ms run stage ([BRINGUP_NOTES.md](BRINGUP_NOTES.md), "ROM paging").
- hwtest v3 and redtest v2: no results recorded
  ([BRINGUP_NOTES.md](BRINGUP_NOTES.md), "Red step 1", "Red phase 1").
- Stale instruction-cache lines in both translators' flushes: only a
  console shows them ([ARES_TIMING.md](ARES_TIMING.md)).
- B2 colour maths on the RDP: facts F1, F4, F5 not established; F2/F3
  pass in ares, hardware photo pending ([PPU_DESIGN.md](PPU_DESIGN.md), "B").
- The scene's room-check retries, and the tile cache's times, have only
  hardware to run on ([PPU_DESIGN.md](PPU_DESIGN.md)).
- `SAVE=1` has never run: ares self-test, then the EverDrive; the save type
  is the owner's choice ([HARDWARE_MAP.md](HARDWARE_MAP.md) section 10).
- DSP-1 builds are LLE and need `dsp1b.rom`: whether the firmware search
  works on the console is unchecked; no test game uses DSP-1
  ([DSP1_IMPLEMENTATIONS.md](../DSP1_IMPLEMENTATIONS.md)).

## 2. Owner decisions

Waiting on the owner (listed 2026-12-13). Add new ones here; strike one
through with the date and the answer once decided.


- The rule of 2026-12-04 ("a proper design becomes the default; one that
  measures slower is fixed or removed, not left as an option") against the
  options still off: `SNESRECOMP_SPC_IDLE_SKIP` (exact, at most 0.8 ms;
  CPU_REDESIGN step 10), `RSPDSP_PREP` (faster in 2026-11, unclear under the
  split), `RSPDSP_PMOD_HLE` (waits on listening), `SPCHLE` (a trial). Also
  the coprocessor options with no N64 consumer: `SNESRECOMP_DSP1_HLE`,
  `SNESRECOMP_SA1_TIMER_NATIVE`, `SNESRECOMP_SUPERFX_IDLE_NATIVE`.
- ~~How the Tier 1 code left out of RAM is paged in.~~ 2026-12-14: a code
  cache in RAM (functions loaded into kseg0 and relocated, the JIT running
  a function while it loads), not a TLB-mapped image. Built 2026-12-14
  and made the default the same day (`T1CACHE=256`, in KB) by owner
  decision, although at that size it measured slower on two games (run
  stage: Pitfall +7.8%, SMW +6.4%, JM2 +1.7%; frame +5.0%, +4.0%, -0.3%):
  it is how the left-out code is to run, and the cache grows when RAM
  allows. `T1CACHE=0` is the reference. Open: units that hold what runs
  together (by ROM address they do not), and a size taken from the RAM
  that is free (JM2 hangs at start with 512 KB, SMW with 768).
- ~~SMW with the sound driver as C and `TIER1=1` does not boot at the
  defaults (no room for the ROM): `ROMPAGING=1` as SMW's default, or a
  lower `T1KEEP`.~~ 2026-12-14, decided: `ROMPAGING=1` is the default for
  all three games (`ROMPAGING=0`, the ROM whole in RAM, stays the
  reference). The hardware check is still owed (section 1).
- ~~Whether the sound driver as C (`SPCHLE`) becomes the default path.~~
  2026-12-13, decided: the driver lifted to C at recompile time is to be
  the default path for sound. The whole driver image is lifted (no
  hand-written description per game), the runtime does the boot ROM's
  upload itself, and the SPC700 translator stays in the build as the
  fallback (code the lift does not cover, or sound RAM that no longer
  holds the lifted image) and as the reference. No hand-written native
  player per driver. The default itself changes only with numbers on all
  three games ([MEASURING.md](MEASURING.md), "Deciding"). The work is in
  section 4.
- ~~Whether the driver through Tier 1's IR (`SPCIR`) becomes the
  default.~~ 2026-12-14, decided ("Make it default"): with `HLEDRAFT=1`
  and the coverage explorer's record of the driver (`SPCCOV=`, default
  `T1COV`), the build makes the description itself (`auto.py`) and the
  driver runs as C made through the IR with all four passes.
  `SPCDRV=0` is the SPC700, the reference. The exact build (`HLEDRAFT=0`)
  is not changed: there the C driver differs from the SPC700 in game
  memory at some frames on two games
  ([SPC_DRIVER_HLE.md](SPC_DRIVER_HLE.md)), which was told to the owner
  as open and is for the owner to say otherwise. The numbers are in
  [SPC_LIFT_IR.md](SPC_LIFT_IR.md), "The default".
- ~~Whether sound keeps the SPC700's clock in the HLE draft.~~ 2026-12-16,
  decided: no. Sound follows the draft's per-frame standard
  ([SOUND_PER_FRAME.md](SOUND_PER_FRAME.md)): the lifted driver's ticks
  are counted per frame by real time and run without a clock inside them;
  ports are a mailbox; S-DSP writes go to the back end as a list stamped
  by tick; read-backs come from what the back end last published (up to a
  frame stale); stores are plain, with sample memory made consistent at
  the frame boundary; uploads are transfers. Sound is then checked by
  listening, not against the exact reference. Built behind `SNDFRAME=1`;
  `SNDFRAME=0` stays the reference, and the SPC700 keeps its clock while
  it has the driver (the fallback).
- ~~Whether the S-DSP on the RSP has to stay sample-exact against the chip
  model.~~ 2026-12-14, decided: no. The S-DSP on the RSP ("Yellow") is to
  become a mixer of the N64's own shape: a voice at a time, a buffer at a
  time, vectors across samples, with the exact front end on the CPU as
  its control side (positions, pitch, envelopes, key ons). Sample-exact
  audio against `dsp.c` is given up for it; what the driver can read back
  (ENDX, ENVX) stays exact, from the front end. Why: the present microcode
  walks samples with the 8 voices in the vector lanes, about 880 RSP
  cycles a sample (110 a voice-sample, ares); libdragon's own mixer
  (`third_party/libdragon/src/audio/rsp_mixer.S`), which works the other
  way, states 6.25 cycles a sample for resampling and mixing a voice and
  2.3 for decoding its ADPCM. The work is in section 4.
- ~~Sound by real time rather than by logic frame (section 10): raised
  2026-12-13.~~ 2026-12-14, decided: sound ticks by real time, and the
  driver's read-backs (ENDX, ENVX, OUTX) come from the RSP's latest
  published values, not from a front end on the CPU. Sound is then no
  longer cycle-locked to the game and its hashes no longer repeat frame
  for frame: it is checked by listening and by looser comparisons. The
  work is in section 4 ("Sound without the front end").
- ~~Where the mixer's voice state lives, and how exact the driver's
  read-backs are.~~ 2026-12-15, decided: on the RSP. The mixer owns each
  voice's position, blocks, loop, envelope and ENDX and steps them a
  round at a time itself; the CPU forwards register writes with their
  samples and how far the RSP may run, and no longer describes rounds.
  By default a read of ENVX or ENDX returns what the RSP last published,
  up to a round (1 ms) old, with no wait ("B"). A flag makes them exact:
  the read waits for the RSP to reach the SPC's time ("A"). Why: the
  mixer built on the CPU's front end (step 5 of
  [YELLOW_MIXER.md](YELLOW_MIXER.md)) measured 10 to 22% slower in the
  run stage, the CPU doing per round what the old microcode did on the
  RSP; N64 games keep this bookkeeping on the CPU (SM64's
  `src/audio/synthesis.c`), but at 4 updates a frame and with nothing
  reading it back, where ours has to be chip-exact. This refines the
  2026-12-14 decision on read-backs above. The design is in
  YELLOW_MIXER.md, "Voices on the RSP".
- ~~How the driver's read-backs are answered once the voices are on the
  RSP.~~ 2026-12-15, decided later the same day, replacing the B and A
  above: by the earless DSP on the CPU, exactly, with no wait. It is
  kept as the SPC driver's model of the chip and runs only when the
  driver reads ENVX or ENDX (it catches up through the register log
  from its last state); it no longer feeds the RSP. The S-DSP is
  otherwise the RSP's, in the N64's own shape: one overlay, one run a
  frame on the normal queue ahead of the display, a voice and a buffer
  at a time; it also steps each voice chip-exactly from the register
  log, which N64 games do on the CPU. OUTX comes from the RSP, late.
  Design: [YELLOW_MIXER.md](YELLOW_MIXER.md), "Voices on the RSP".
- ~~Where the RSP's voices get the bytes they play (raised 2026-12-15).~~
  2026-12-15, decided: a selective undo ledger ("B"). The RSP runs up to
  a frame behind the driver, so a block it reads may already hold what
  the driver wrote later (Pitfall: a noise voice plays through the
  driver's variables in page 0). Every store still lands in sound RAM;
  a store into a page some voice may read before the RSP catches up also
  keeps its old byte and its sample in the ledger, and the RSP reads a
  page through the ledger when the page changed after the sample it is
  at. The pages are those the RSP publishes for its voices at each run's
  end, at their pitch, with their loop targets and directory entries,
  and those the CPU adds at a key-on write. The earless DSP's sleeping
  depends on reads alone. Rejected: the earless DSP supplying block
  bytes (it would wake for every risky store), a ledger of every store
  (700 to 1,000 a frame), and reading late (Pitfall's voice wrong).
  [YELLOW_MIXER.md](YELLOW_MIXER.md), "Voices on the RSP".
- Pre-translation P1-P5 ([PRETRANSLATE.md](PRETRANSLATE.md)): deferred;
  Tier 1 ([TIER1_C.md](TIER1_C.md), section 10) may replace it.
- Batching the per-instruction cost subtraction (CPU_REDESIGN steps 1b and
  3-4): skipped on 2026-12-03; take up or drop.
- Memory budget work: deferred by the owner (2026-10-29; that direction
  was removed from `AGENTS.md` on 2026-12-13, so whether it still stands is
  open). Waiting on it:
  SMW runs out of heap with everything on (the code cache now evicts;
  [WORKLOG](WORKLOG_2026-11.md), "The whole stack together"), code-cache
  module placement, a 1 MB JIT buffer.
- Coverage capture: `tier2_capture.c` is compiled in, but nothing turns it
  on or gets its output off the console. Build an N64 path or drop the
  capture side ([COVERAGE_FEEDBACK.md](../COVERAGE_FEEDBACK.md)).
- The dispatch helper's dead scratch (`$0086DF` and the like): the mask is
  the accepted answer, waiting for sign-off
  ([LLE_SCHEDULER.md](../LLE_SCHEDULER.md)).
- `THIRD_PARTY_ATTRIBUTION.md` names removed code (`keybinds.c`,
  `glsl_shader.c`, `snes/dsp_regs.h`, CMake targets, the CLI package tools,
  the debug server's `cx4_state`), and has no section for
  `third_party/newlib`, which is built into every ROM. A licence text:
  the owner edits it.
- Documents proposed for removal or merging (2026-12-13 review):
  `RASTER_REGISTERS.md` with the raster headers no N64 code includes;
  `CONTENT_VARIANTS.md` with the content-variant units below;
  `COVERAGE_FEEDBACK.md`'s capture half; `ABSTRACT_INTERPRETATION_GAPS.md`
  into `ANALYZER_GAPS_INVENTORY.md`; `LLE_SCHEDULER.md` split into
  `FRAME_MODEL_HOSTS.md` and `MULTI_TIER.md`, its campaigns dropped; the
  three coprocessor-selection notes into one.
- The project rules, reviewed 2026-12-13 (`AGENTS.md`, `MEASURING.md`):
  - The truth build's flags. Since the defaults changed, `make` alone is
    not the reference; write the `=0` set down once (or add one make
    switch for it) so every exactness check uses the same reference.
  - ~~The HLE policy in another repository, unreachable from here.~~
    2026-12-13: removed from `AGENTS.md`, with the references to it; to be
    set up again if needed.
  - ~~"Optimization scope" (2026-10-28), in the desktop project's terms.~~
    2026-12-13: removed, with the directions of 2026-10-29 in it; to be
    defined again as the work goes on.
  - ~~"Publish at the end" (2026-10-29).~~ 2026-12-13: removed.
  - ~~The merge direction between `main` and `hle-draft`.~~ 2026-12-13:
    `main` is the main branch; `hle-draft` will be merged into it
    eventually.
  - `PERMISSIONS.md` and `CONTRIBUTING.md` speak of SNESRecomp, the
    upstream project; whether the same grant covers SuperDuperFX's own code
    is a licence question for the owner.

## 3. The 65816 core

See [CPU_REDESIGN.md](CPU_REDESIGN.md) (its status line says what is built).

- Chaining through indirect jumps (`JSR (a,X)`, `JMP (a)`, `JMP (a,X)`,
  `JML [a]`; step 1a). `JSR (a,X)` is the most frequent transfer left in
  Pitfall.
- Step 2: lazy timed reads (`SNESRECOMP_LAZY_DEVICE_CHECK`) and one
  timeline. Steps 5 (waits by shape), 6 (layout for a 16 KB cache), 7 (the
  loop shrinks).
- Carry in a general register (blocked on steps 5 and 7); `JITDEAD` for
  memory forms.
- The opcodes still left to the interpreter (BRK, COP, RTI, WDM, STP, WAI,
  XCE, MVN/MVP, BRL, PER, PEI, PEA; [WORKLOG](WORKLOG_2026-11.md), "65816
  JIT" item 1). First find what the interpreter's PEA special case for
  `#$C2AE` (clears Y; `interp816.c`) is for: it is title code in the shared
  core, as are the Star Ocean guest-PC cases in the bridge
  ([BRINGUP_NOTES.md](BRINGUP_NOTES.md)); move them out of the shared core.
- The JIT code buffer: why 768 KB with 32,768 entries hangs before the
  first frame; whether a reference collection's used mark drops blocks
  reached only by chaining (read from the code, not measured); the ring's
  longest pause.
- Compiled C bodies are entered by a bounce; emulation mode and code in RAM
  are interpreted; rollback must save the timeline (CPU_REDESIGN section 9).
- Compiled game code density: emitter changes (block charge on a pinned
  counter, helpers without `cpu`, shared decimal/REP/SEP paths); SMW is the
  consumer ([WORKLOG](WORKLOG_2026-11.md), "Compiled game code: density").
- Torture test: more seeds; the write-only latches (window, colour maths,
  mode registers) are not covered (step 0).

## 4. Sound

- **Sound by real time, built 2026-12-16** (`SNDRT=1`, owner decision
  2026-12-14): a frame's share of sound time is the real time since the
  last frame's end (up to three frames' worth), and a driver pass's
  accesses to the S-DSP's registers, the control registers and its writes
  no longer move SPC time (only its reads of the ports and the timers'
  counters do: a loop may wait on those; without that SMW and Pitfall
  stalled). Runs on the three games with the present back end, and on SMW
  and JM2 with the voices back end; Pitfall with the voices back end
  slows to about 107 ms a frame in its loading scene (the SPC700
  interpreter, asked for up to three frames' worth). What it shows: with
  the reference's frame's worth a logic frame, the music has played at
  the game's speed (SMW, 26.5 ms frames: about 63%), and every sound time
  measured so far was for slowed music. At the right tempo, sound is
  about 33% of the CPU's time in SMW, 43% in JM2, 45% in Pitfall (present
  back end, ares). By audio time, about 5.4 and 7.2 ms of CPU for each
  sixtieth of a second of sound in SMW and JM2, as before: leaving the
  S-DSP's register accesses without time-keeping saved nothing
  measurable. The floor (the driver and the log, no back end): about 2.4
  and 2.9 ms. Open: where the rest goes; game RAM is no longer comparable
  frame for frame with real time on (by design).
- **Integration of the voices on the RSP, state on 2026-12-16**
  ([YELLOW_MIXER.md](YELLOW_MIXER.md), "Integration"): `YMIX=1 YVOX=1`.
  Stage A (rounds from the voices model on the posted log) and stage B
  (the voices microcode in the game, the earless DSP woken by reads) are
  built. Game RAM equals the present back end's on the three games. Sound
  time a frame (ares, the last builds): SMW 6.1 ms against 4.6 for the
  present back end, JM2 6.3 against 5.5, Pitfall about 19 against 7 in
  steady play (an earlier build measured SMW and JM2 level with the
  present back end: not yet understood). Stage C (the mixer's rounds
  made on the RSP, the stores into the echo ring applied by the mixer) is
  built too, and correct, but the whole frame is not faster: SMW 18.8 ms
  against 17.6 for the present back end, JM2 12.7 against 12.4, Pitfall
  about 24 against 13 (the silent back end, the floor: 14.6, 7.4, 10.8).
  The "sound" time quoted before (`spc`) leaves out what runs at frame
  ends and in the audio callback. Open: attribute the 4 to 5 ms above the
  floor (about 2 ms is the ledger, the runs, the output); the selective
  ledger; Pitfall's earless DSP and waits; a listen.
- **The mixer, state on 2026-12-15** ([YELLOW_MIXER.md](YELLOW_MIXER.md),
  steps 1 to 5): built behind `YMIX=1`, default 0. On the three games in
  ares the game RAM equals the present back end's frame by frame and the
  output level is within 0.2%; the run stage is 16 to 22% slower and the
  frame 1 to 12% slower, from CPU work at each round that is still to be
  cut (the list is at the end of step 5 there). Open: that cut; the echo
  script through the mixer on the host; pitch modulation, EDL 0 and
  voices that read the echo ring (step 6: silent for now, counted); a
  listen by the owner; the RSP's load on hardware. Not a candidate for a
  default until it is faster than the present back end on all three.
- A mixer of the N64's own shape in place of the sample-exact S-DSP
  microcode (owner decision 2026-12-14, section 2). The design and the
  order of work are in [YELLOW_MIXER.md](YELLOW_MIXER.md). Read first, in full:
  libdragon's mixer microcode and its CPU side
  (`third_party/libdragon/src/audio/rsp_mixer.S`, `mixer.c`): a command a
  voice a round (decode the voice's compressed frames, fetched by the RSP
  itself, into a window; 4-tap resample; volume ramp; add into a stereo
  buffer) and a flush. To design: BRR decoded eight samples a step by a
  predictor table, as VADPCM is (BRR's filter coefficients are whole
  numbers at VADPCM's scale of 2048: 1920, 3904 and -1920, 3680 and
  -1664); the S-DSP's Gaussian table as the resampler's; the envelope as
  ramps between the front end's exact values; echo as one pass over the
  round; noise and pitch modulation; what the front end sends a voice a
  round, and how a store into sample data a voice is playing is handled
  (the late mode's watch, `apu.c`). Then a kernel timed in ares against
  the 880 cycles a sample before the rest is built. What stays exact and
  is tested as such: the front end. What replaces the 2000-batch equality
  test for the sound itself: to be designed (closeness to `dsp.c`, and a
  listen).
- The S-DSP front end made cheap instead of removed (2026-12-14): parked
  voices built (`FEPARK=1`, a trial: needs a listen and an owner decision),
  and a five-step plan for the rest, in
  [DSP_FRONT_END.md](DSP_FRONT_END.md). It supersedes steps (1) and (2)
  of the item below: ENDX and ENVX stay answered by the front end.
- Sound without the front end (owner decision 2026-12-14, section 2).
  Measured first (2026-12-14, ares; `N64_FE_PROF`, `N64_SPCHLE_LOG`, PC
  profiles): sound is 6.4 to 7.6 ms a frame on the three games; the front
  end 2.4 to 2.7 ms in SMW and JM2 and 1.1 to 1.3 in Pitfall; in Pitfall's
  steady play about a third of the sound samples are the time-keeping
  before each I/O access of the driver (`spc_hle_sync`, the read and write
  wrappers, the register functions) and about 15% the driver's own C.
  SMW's and JM2's drivers read no ENDX, ENVX or OUTX in 120 s; Pitfall's
  reads ENVX about 7 times a frame and ENDX about once, never OUTX. To
  build, in this order: (1) the RSP S-DSP keeps every voice's position and
  reads sample data from sound RAM itself (today's untracked voices, for
  all voices), so no block queue; check first whether a driver rewrites
  sample data while it plays; (2) ENDX and ENVX reads take the newest
  entry the RSP has published; (3) the driver's passes are called when
  real time says a timer tick is due, port writes are delivered between
  passes, and an I/O access no longer moves sound time to its cycle; the
  exact path stays for hand-overs (song uploads) and as the reference.
  Then numbers on the three games.
- Song loads run on the SPC700 interpreter (2026-12-14): Pitfall's driver
  is handed over at $0000 for 1.1 to 2.0 million SPC cycles (60 to 115
  frames) three times in 100 s, JM2's once for 4.5 million; short
  hand-overs at $1900 (Pitfall) and $0C99, $0D54, $0ED3, $16A3 (JM2)
  last about a frame. Lift the loaders, or run them on the translator.
- Echo: no test game turns echo writes on, so the split's echo paths
  (read bits on the ring, diverted stores, conflicts) have not run in a
  game; find one. Echo-conflict voices are silenced, not exact. Echo
  buffers at $0000 or past $FFFF in stream mode ([RED_DESIGN.md](RED_DESIGN.md)).
- SPC instructions still interpreted (CPU_REDESIGN step 9): port access
  through abs+X, SETP/CLRP, code on lines it stores into, IPL ROM reads
  through a pointer, PSW push/pop, TCALL/PCALL, BRK/RETI; Pitfall's loading
  scene runs 1,700 instructions a frame from the direct page ($003C-$0059),
  below where the translator works.
- Translated SPC code: keep blocks off the cache lines of the helpers they
  call (step 8b); density items of about 2% each; the buffer still flushes
  whole; why `dsp_fe_run` costs what it does in SMW
  ([SPC_TRANSLATOR.md](SPC_TRANSLATOR.md)).
- Live bytes and BBS/BBC on I/O (2026-12-07): on by default, never run on
  the three games ([SPC_TRANSLATOR.md](SPC_TRANSLATOR.md), "Live bytes").
- Pitfall's own run is not reproducible between builds after about frame
  800 ([SPC_TRANSLATOR.md](SPC_TRANSLATOR.md)): find out whether that is
  a determinism fault.
- Pitfall's loading scene: the SPC is caught up 5,900 times a frame, a cycle
  or two each ([WORKLOG](WORKLOG_2026-11.md), "port handshake").
- `SPCDBT_TEST` runs two APUs and does not cover the split.
- The lifted driver as the default path (owner decision 2026-12-13,
  section 2): lift the whole settled driver image without a per-game
  description; the boot upload done by the runtime; staged loaders
  (Pitfall) lifted too; the translator as fallback and reference; then
  numbers on the three games. Done so far (2026-12-13): the coverage
  explorer records the sound CPU's instructions, jump-table targets and
  sound RAM images, runs the real S-DSP, and its record matches the full
  sound emulation on the three games (`spc_check`,
  [TESTING.md](TESTING.md), section 4); `auto.py` makes the driver
  description from that record, and on the host the C made from it is
  the same as the SPC700 on the three games over 7200 frames
  ([SPC_DRIVER_HLE.md](SPC_DRIVER_HLE.md), "Descriptions made
  automatically"). On N64 in ares it runs on the three games
  (`SPCHLE_IMAGE=`): sound 1 to 3 ms a frame cheaper at the median
  under the HLE draft; on the exact build Joe & Mac 2 equals the
  translator in WRAM and S-DSP output, SMW and Pitfall differ in WRAM
  at some frames and are equal again later. Next: those WRAM
  differences, Pitfall's heavy windows (its mean is worse), the
  hand-overs, the boot upload by the runtime. No default changes
  without the owner. Seen in 60 s trial runs: SMW's most-run
  instruction is the timer 0 read at $0549, the wait `smw.json` names;
  Joe & Mac 2's and Pitfall's most-run instructions are work loops, and
  Pitfall's main loop polls port 2 with no timer wait; Pitfall runs two
  instructions that rewrite their own operands ($003C, $1A93).
- SPCHLE: descriptions for Pitfall and Joe & Mac 2; SMW past frame 600;
  save states; a stricter form for drivers that depend on port timing
  ([SPC_DRIVER_HLE.md](SPC_DRIVER_HLE.md)). Capturing the whole driver at
  recompile time ([SPC_DRIVER_SURVEY.md](SPC_DRIVER_SURVEY.md)).
- Red: phase 2 scheduling and phase G beyond `SCENE_RSP`, deferred until
  the RSP is loaded; RSP dual-issue interleaving of the tile conversion,
  the scene command and the S-DSP mix ([RED_DESIGN.md](RED_DESIGN.md)).

## 5. Picture

See [PPU_DESIGN.md](PPU_DESIGN.md) (its status line says what is built).

- Never wait on the RDP: double-buffered tile caches and TLUTs (`rdpq_fence`
  is still there), frame pacing in Green, an RDP watchdog; step 5 (Green as
  the closer only).
- The 256-wide framebuffer (step 2; the display is still 320x240).
- Software lines left: SMW's world-map lines with palette 4-7 sprites, the
  title's opening and the mosaic fades; mode 4 direct colour with a palette
  number; modes 2-6 and mode 7's EXTBG, direct colour and mosaic.
- Layer colour maths: subtract, halving, a colour window and the OBJ
  palette 0-3 exemption are coded but no game shows them (write a
  generated-scene check); maths against a composed subscreen; clip-to-black
  coverage.
- Mid-frame VRAM or OAM changes: BG layers draw from one VRAM snapshot a
  frame with no check; an HDMA write to VRAM in the visible frame reaches BG
  lines already deferred.
- Sprite fallback lines (range or time over, priority overlap): an exact
  answer on the RDP.
- Smaller: math and black TLUTs on the RSP; one tilemap walk for both
  priorities; TMEM groups kept across commands; quiet lines in one call; a
  backdrop-only CGRAM change without a new palette set; the combiner
  multiply for fades and the point-sampled mosaic.
- Interlace and mode 5 run at about 1.8 s a frame; the test-ROM sweep was
  never compared with a real SNES or a reference emulator.

## 6. The rest of the SNES

From [HARDWARE_MAP.md](HARDWARE_MAP.md) section 10 and its rows.

- HDMA's pause of the CPU is not charged.
- Block moves (MVN/MVP), the WRAM port and DMA to it go a byte at a time;
  a host-side test of random DMA set-ups through both DMA paths.
- `WriteRegWord` to $2118 ignores the VRAM remap and the stamps.
- The FastROM $420D write has not been seen in a run; overscan on the RDP
  path is unchecked; the BRK, COP, reset and ABORT paths are unread.
- Pitfall has no `[ppumem]` reference.
- A register test ROM covering every row of sections 3-5 (torture `--io`
  covers part).
- Out of scope: multitap, mouse, Super Scope, PAL.

## 7. Caches and layout

- Retrain the layout: not retrained since step 1b (SMW +0.2 ms from
  placement); profile both SPC configurations; make the kernel's layout
  deterministic ([CPU_REDESIGN.md](CPU_REDESIGN.md),
  [SPC_TRANSLATOR.md](SPC_TRANSLATOR.md), [BRINGUP_NOTES.md](BRINGUP_NOTES.md)).
  How: [WORKLOG](WORKLOG_2026-11.md), "Instruction-cache layout".
- Data cache: one guest-stack line against the ROM page of Pitfall's hot
  loop (1.4 ms); heap objects placed by allocation offset
  ([WORKLOG](WORKLOG_2026-11.md), "Data cache"; [BRINGUP_NOTES.md](BRINGUP_NOTES.md)).

## 8. The recompiler (host side)

- Audit Joe & Mac 2 and Pitfall for what the decoder does not model (RTI
  inside a function, repeated XCE, unbalanced PHP/PLP) and for
  `_emit_dispatch`'s assumption of SMW's trampoline (SEP #$30); both were
  checked for SMW only ([ABSTRACT_INTERPRETATION_GAPS.md](../ABSTRACT_INTERPRETATION_GAPS.md)).
- The entries of [ANALYZER_GAPS_INVENTORY.md](../ANALYZER_GAPS_INVENTORY.md)
  still OPEN or PARTIAL (D register, PLB, JSL bank, indexed bank carry,
  generic indirect jumps, phantom entries, wrapper lint); H7 and H8 name
  functions that no longer exist, so their state is unknown. Is a `p_stack`
  depth of 8 enough?
- Native exit proofs (#110): native analysis keeps fallbacks Python proves
  ([NATIVE_EXIT_PROOF_TRIAGE.md](../NATIVE_EXIT_PROOF_TRIAGE.md)); needs the
  Metal Marines inputs.
- [LLE_FIRST_ANALYSIS.md](../LLE_FIRST_ANALYSIS.md)'s acceptance list names
  the desktop game set; re-base it on the three N64 test games.

## 9. Build, tests, tools

- Build options documented only in `n64/Makefile`'s comments:
  `PORTNOWALK`, `JITKB`, `INTERPREGS`.
- `CODECACHE_ASYNC`: a non-local return gap (GameMode08_FileSelect ->
  HandleMenuCursor returns twice); the deny gate has the same gap
  ([BRINGUP_NOTES.md](BRINGUP_NOTES.md), "Code cache: background loading").
- Tetris Attack: a BRK at boot whose handler's wait loop hits the step cap
  ([BRINGUP_NOTES.md](BRINGUP_NOTES.md)).
- libdragon's `rspq_set_syncpoint_hook` is unused since the RSP SPC was
  removed.

## 10. The HLE draft and Tier 1 (this branch, `HLEDRAFT=1`, `TIER1=1`)

See [HLE_DRAFT.md](HLE_DRAFT.md), [TIER1_C.md](TIER1_C.md),
[CPU_INVENTORY.md](CPU_INVENTORY.md), [COVERAGE_RECOVERY.md](COVERAGE_RECOVERY.md).
How to check: [TESTING.md](TESTING.md).

- Not at 16.67 ms a frame (measurement builds, 2026-12-12: JM2 28 ms, SMW
  35 ms, Pitfall 109 ms); not run on the console; the sound never listened
  to or compared.
- Sound by real time: decided 2026-12-14 (section 2; the work is in
  section 4). Throttling to 60 fps: still a design for the owner.
- A frame with NMI off and no polls ends only when the game next waits; a
  translated loop that neither polls nor parks leaves only by the step cap.
- A line interrupt may be serviced twice (step 1's "known gaps"); check
  whether "device time by rule" closed it.
- The closed frame: unchecked with input, with HDMA writes to CGRAM, OAM or
  VRAM (flagged, not drawn), past 6,144 writes a field; the RSP needs two
  closed frames to read across a hand-over; the frame description is not
  written back from the data cache for the RSP.
- The frame's order steps 4-5: the RSP runs the S-DSP and the PPU for frame
  N while the CPU runs N+1. Not done; the CPU still draws first.
- Unexplained: JM2's present step +1.3 ms with the band change; SMW's
  hand-over at 2 to 2.5 ms against under 1 ms in the others; the audio
  pump's 930 us; the game run split into 65816, SPC700 and I/O.
- `OBJRSP=1` is slower in SMW (+689 us, cause unknown) and is still an
  option: fix or remove (the rule of 2026-12-04). Planner stages S1 to S3
  (S3 needs an answer for lines whose sprites the RDP cannot order).
- Tier 1: slower windows in all three games (causes unmeasured; layout
  work waits for the owner); the stuck-run budget counts transfers, not
  instructions; `T1KEEP` below 990 untried; about 11% of keys do not lift
  (calls, returns, jumps, BRL, interrupts, block moves, mode switches);
  Pitfall's 650 cycles an instruction; profiles stopped at a fixed frame
  rather than a fixed wall time; longer runs and other games.
- Tier 1 levers not taken yet: lazy flags in the JIT's form, inline WRAM,
  regions that stop at true entries (`ent.bin` is written, nothing reads
  it), routine-sized functions; a shared facts table the JIT reads.
- Routine-sized Tier 1 units (TIER1_C.md, "Routines from the coverage
  record"; research/LIFTING_PRIOR_WORK.md): the count is done, the builder
  and emitter are not. Measured since ("What runs, and what it costs"):
  a size matter, not a speed one; Tier 1's own code is about 7% of
  Pitfall's samples. Unlooked at: `bridge_lean_run`'s 8.4% there; a
  profile of JM2 and SMW with Tier 1 (the build stops at start). Entries only where something outside enters; the
  entry test once; registers local across the routine; the event test on
  the register path only (to be checked against the reference).
- All covered Tier 1 code is compiled (`T1COLD=1`, `build/t1/t1_cold.o`;
  TIER1_C.md, "The code left out of RAM") but the part `T1KEEP` leaves
  out is not linked or loaded: cut it out of the unit, link it against the
  program, put it in the cartridge, page it in (section 2).
- Memory, deferred with the budget work: a code cache for Tier 1 (SMW wants
  800 KB to 1 MB), precompiled code against the JIT cache, the 512 KB JIT
  buffer waiting for placement that keeps chained blocks apart.
- Loop passes (pass 9): deferred 2026-12-11; re-run the loop census on
  longer play first. Coverage: a `recompiler-rs` static baseline,
  comparison with what the N64 build runs, ground truth for JM2 and Pitfall.
- The S-DSP overlay queue in the draft is not reviewed (CPU_INVENTORY A3).
- [TESTING.md](TESTING.md) lists three functions reported as moved in every
  build of this branch (`cart_read`, `bridge_bus_read_word.part.0`,
  `jit_translate`): refresh the placement baseline.

## Desktop code (2026-12-13)

**Removed:** the units the N64 build never compiled under any option
(`mod_runtime.cpp`, `snes_text_xlate.cpp`, `data_pack.cpp`,
`content_pack.c`, `content_patch.c`, `snes/msu1.c`), their compiled-out
hooks (`SNESRECOMP_ENABLE_MODS`) and tests, the Windows PowerShell test
scripts (the tests only they ran now run in `tests/run_c_tests.sh`), the
desktop project scaffolder (`snesrecomp_cli.py build`), the desktop
benchmark tools, and the desktop-era notes. The N64 build links the same
functions at the same addresses and sizes as before (synthetic PPU test
ROM, default options; checked again after `n64-bringup` was merged).

**Still compiled into the N64 build, and possibly desktop-only.** Removing
any of these changes the N64 build's code, so each needs the three games
run against the reference ([MEASURING.md](MEASURING.md)) first. Most are discarded by the
linker in the default interpreter-only build, but some may be used by
build options or generated code; check before removing.

| Unit | What it is | In the default N64 link |
|---|---|---|
| `widescreen.c`, `snes/ws_shadow.c` | widescreen | hooks in `ppu.c` and `common_rtl.c` kept; the rest discarded |
| `snes/hd_jobs.c`, `snes/mode7_hd.h` | HD Mode 7 sampling | partly kept |
| `snes_rewind.c`, `snes_runahead.c` | rewind, run-ahead | run-ahead hook kept |
| `snes_overlay_draw.c` | on-screen panels for a desktop host | discarded |
| `framedump.c`, `state_dump.c` | per-frame dumps for offline tools | discarded |
| `host_mesh.c`, `host_mesh_builder.c` | mesh blobs ("N64MESHB"; check what uses them) | discarded |
| `content_variant.c`, `variant_selector.c`, `program_module.c`, `rom_patch.c`, `guarded_patch.c` | content variants and patches | `program_module.c` partly kept |
| `mod_audio.c` | mixer for mod audio | partly kept |
| `snes/color_lut.c` | screen colour models | discarded |
| `msu1.h`, the stubs in `n64/src/n64_stubs.c` | MSU-1 interface, stubbed off | calls kept |
| `SNESRECOMP_DSP_MIX_IMPL=NATIVE` | alternative mixer, never selected by `n64/Makefile` | not built |
| `tools/sdk_*.py`, `regen_project.*`, `--json-progress` | the desktop launcher's generate contract | host tools |

