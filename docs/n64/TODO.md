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

Only Super Mario World has been run there with the compact interpreter (2026-12-29,
the last item below; it played well, but slowly). Not run there: Joe & Mac 2 and
Pitfall with it, and what came on 2026-12-30: the sound driver's interpreter as
the default, the variables it learns, ROM paging without a switch. ROMs of the three
games with the numbers on screen (`-DN64_HW_LINE`) were made 2026-12-31, after the
layout search. The owner read some 21.6 ms for SMW there, by eye. Their `AVG` (frames 480 to 1200) in ares: SMW 20.1 ms (cpu 12.9, ppu
4.1, wait 0.0), Joe & Mac 2 17.2 (8.9, 3.2, 2.5), Pitfall 25.2 (18.6, 3.7, 0.3; two
loading windows are in it).

- **Three sessions of real play, logged on the SD card** (owner's EverDrive, 2027-01-01, build `312230d`, `HWLOG=1`;
  7,920, 14,100 and 12,480 frames). The write to a real card works: 14 to 29 ms each. ms a frame, windows of
  play only (no loads, no transitions):

  | | frame | run stage | PPU | present | waiting for the last picture |
  |---|---|---|---|---|---|
  | Super Mario World | 20.9 | 15.4 | 2.1 | 2.8 | 0.2 |
  | Pitfall | 22.1 | 16.5 | 3.2 | 1.7 | 0.4 |
  | Joe & Mac 2 | 17.9 | 11.3 | 2.3 | 2.3 | 1.7 |

  *ares is right about the CPU.* The same sessions replayed there (`hwlog.py --replay`) read the same ROM pages in every
  window compared; the run stage in play is within 2%. Frames 3600-7199, console / ares: SMW 20.9 / 20.4, Pitfall 23.3 / 22.4,
  Joe & Mac 2 18.4 / 17.6. What ares lacks is mostly the wait for the RSP and RDP to finish the last picture
  (`n64_ppu_present_sync`): Joe & Mac 2 1.3 to 2.6 ms on the console, 0.0 to 0.2 in ares. The RDP is busy
  some 7 to 10 ms a frame. What holds that picture up is not known yet.

  Slow spots, in the order they hurt:
  1. Joe & Mac 2's water, from frame 12240 to the log's end: 117 ms a frame, 95 of it PPU. Fixed since, but for the fade out
     (section 5).
  2. Lines whose sprites leave the scene: Pitfall, PPU 9 to 10 ms in stretches of 2 s (section 5).
  3. Single frames that hold a whole upload: Pitfall 540, 309, 305, 302, 239, 230 and 203 ms, SMW five of 107 to 112.
  4. SMW's circle (183 ms) and mosaic fades (PPU 36 to 41): known, section 5.

  The owner on these sessions: all three looked and sounded great, and parts felt like normal speed. That is the first
  listening to the RSP's resampler on the console, by ear in play, not against a reference.
- The USB log of ordinary builds: libdragon waits up to 100 ms for a line nobody reads.
  The console numbers of 2026-12-29 leave at most some 0.6 ms a frame for it. Compare, and
  perhaps leave it out by default.
- Whole-frame time of the default build, per game, against ares's console
  clock ([ARES_TIMING.md](ARES_TIMING.md)).
- RDP and RSP time of the scene: `p` and `t` on the status line, per-tile
  against groups of 8 (ROMs sent 2026-11-24; [WORKLOG](WORKLOG_2026-11.md),
  "PPU"), and present's `[present] waited` with `N64_PRESENT_ASYNC`.
- The audio split (against `RSPDSP=0 SPCDRV=0`): correctness and frame time
  ([RED_DESIGN.md](RED_DESIGN.md)).
- Echo prefetch: voice-major with and without `RSPDSP_VM_ECHO_SYNC`, with
  the `RSPDSP_SCREEN` test ROM ([RED_DESIGN.md](RED_DESIGN.md)).
- Listen: the RSP S-DSP against the C one; `RSPDSP_PMOD_HLE=1` against the
  exact default; the sound driver interpreted (`SPCDRV=1`).
- A long soak of the default build per game. (The register test passed 2026-11-24
  with the JIT, since removed.)
- The shaded right side of the mountains in an SMW level flickers fast on the
  console (owner, 2026-12-29). Not the composed lines below: in ares all 224
  lines of such levels are the RDP's. The shading is a checkerboard of single
  pixels, and three pictures taken apart in ares are equal there. Perhaps the
  video cable and the CRT; does it flicker while nothing moves?
- Composed lines flicker (EverDrive 2026-11-25); `N64_COMPOSE_POSTCHECK`
  and `N64_COMPOSE_WAIT` were built to find out why and never reported
  ([BRINGUP_NOTES.md](BRINGUP_NOTES.md), [HARDWARE_MAP.md](HARDWARE_MAP.md)).
- A CPU store to DMEM that is lost: cause unknown, read-back workaround in
  place (`rspq_ring_readback_bad`; [BRINGUP_NOTES.md](BRINGUP_NOTES.md),
  "Hardware freeze").
- ROM paging (always on since 2026-12-30): re-measure its +3.5 ms run
  stage ([BRINGUP_NOTES.md](BRINGUP_NOTES.md), "ROM paging").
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

- ~~Two against three picture buffers~~ (done 2026-12-29 for SMW), with the interpreter build
  (`COMPACT=1`, `-DN64_HW_LINE`, `PICBUFS=2` and `3`): ROMs made 2026-12-29. In
  ares `AVG` reads 38.1 and 45.4 frames a second, 26.2 and 22.0 ms (cpu 12.7
  and 12.8, ppu 4.0, wait 5.3 and 1.1).
  First console run (owner's EverDrive, 2026-12-29), three buffers: `AVG` 38.7
  frames a second, 25.8 ms (cpu 13.5, ppu 4.3, wait 3.3, rdp 9.5); one `NOW`,
  frames 2460 to 2519: 39.6, 25.2 ms (12.5, 4.2, 4.0, 9.7). Two buffers: `AVG`
  31.3, 31.9 ms (13.5, 4.2, 9.4, 9.6); one `NOW` over a change of scene, 48.7,
  20.5 ms (11.5, 4.4, 1.1, 4.3). So the third buffer gives 7.4 frames a second
  on the console, 7.3 in ares. Open: which of its two waits (a free buffer, the
  RDP) the 3.3 ms left with three buffers are; the other two games.

## 2. Owner decisions

Waiting on the owner (listed 2026-12-13). Add new ones here; strike one
through with the date and the answer once decided.

- ~~The lifted sound driver (`SPCDRV=1`, since removed: [SPC_DRIVER_HLE.md](SPC_DRIVER_HLE.md))
  as the default.~~ 2026-12-23, decided: yes, with the translator kept for
  comparison (and for a driver no description can be made for). Done
  2026-12-25, with the layout made by the build.
- ~~The S-DSP front end's optimisations brought from `hle-draft`
  ([BACKPORT.md](BACKPORT.md), group 1) are slower on `main` (run stage
  SMW +1.2%, JM2 +1.6%, Pitfall +5.0%; with `FEPARK=1 FEDEFER=1` 6 to
  11%), though they were faster on the draft. Keep them and find why, or
  take them out of `main` (keeping the two chip-model fixes and the
  tooling).~~ 2026-12-17, decided: they stay on `main`; why they are
  slower there is to be looked into later (`FEPARK` and `FEDEFER` stay
  trials, off).
- ~~Tier 1 on `main`, keeping the clock ([TIER1_C.md](TIER1_C.md), "Tier 1
  on main"): exact on the three games; without the code cache faster (run
  stage SMW -16.3%, JM2 -4.9%, Pitfall -1.8%), with it slower on SMW and
  Pitfall (+8.5%, +8.0%). Whether it becomes `main`'s default, with or
  without the code cache. It needs `ROMPAGING=1` for SMW (the ROM does not
  fit whole beside it), `main`'s default being 0.~~ 2026-12-17, decided:
  Tier 1 is the default, without the code cache (`TIER1` is 1 whenever
  `T1COV` gives its coverage record; `T1CACHE=0`, `T1COLD=0`), with
  `ROMPAGING=1` by default when Tier 1 is on.
- ~~The translator's `JITXFER`, `JITMEMO`, `JITCHASH` and `JITCSLOTS=512`
  on `main` ([BACKPORT.md](BACKPORT.md), group 2): exact on the torture
  test and the three games, run stage -1.7%, -0.5%, -5.1%. Whether they
  become `main`'s defaults.~~ 2026-12-17, decided: all four are the
  defaults.

- ~~`PORTRETRY=1` as the default ([WORKLOG](WORKLOG_2026-11.md), "port
  handshake").~~ 2026-12-23, decided: yes.
- ~~`FEDEFER=1 SPCIO=1 FEPARK=1` as defaults ([DSP_FRONT_END.md](DSP_FRONT_END.md),
  "Exact parking, as built").~~ 2026-12-23, decided: yes. With the translator,
  which the default build still uses, Pitfall was 8.0% slower at first;
  found and fixed 2026-12-24 (same section): run stage in play now SMW
  -0.2%, Joe & Mac 2 -3.2%, Pitfall +0.3%.
- ~~`FESKIP=1` ([DSP_FRONT_END.md](DSP_FRONT_END.md), "Skipped voices"),
  2026-12-24: a silent voice on the driver's own variables is not read. The
  difference is accepted (Pitfall: byte $0053 of sound RAM). Pitfall -1.9%
  with the lifted driver, +0.2% with the translator; SMW and Joe & Mac 2
  skip no voice. Make it the default together with the lifted driver?~~
  2026-12-25, decided: yes, with the lifted driver. Done the same day.
- ~~Plain stores for the lifted driver's variables while nothing reads them
  (same document, "What the lifted driver's store checks cost"): at most
  -5.3%, -7.6%, -6.9% of the run stage. Build it?~~ 2026-12-25, decided:
  yes. Done the same day (`SPCPLAIN=1`, the default with the lifted driver;
  same document, "Plain stores for variables").
- ~~The driver owns its variables (same document), with a new
  `icache_pos.txt`: run stage in play SMW +0.5%, Joe & Mac 2 -0.1%, Pitfall
  -2.5% against the form of 2026-12-25. Take it with SMW's 0.5%?~~
  2026-12-27, decided: yes.
- The rule of 2026-12-04 ("a proper design becomes the default; one that
  measures slower is fixed or removed, not left as an option") against the
  options still off: `RSPDSP_PMOD_HLE` (waits on listening). Also
  the coprocessor options with no N64 consumer: `SNESRECOMP_DSP1_HLE`,
  `SNESRECOMP_SA1_TIMER_NATIVE`, `SNESRECOMP_SUPERFX_IDLE_NATIVE`.
- Pre-translation P1-P5 ([PRETRANSLATE.md](PRETRANSLATE.md)): deferred;
  Tier 1 on the `hle-draft` branch may replace it.
- Batching the per-instruction cost subtraction (CPU_REDESIGN steps 1b and
  3-4): skipped on 2026-12-03; take up or drop.
- Memory budget work: deferred by the owner (2026-10-29; that direction
  was removed from `AGENTS.md` on 2026-12-13, so whether it still stands is
  open). Waiting on it:
  SMW runs out of heap with everything on (the code cache now evicts;
  [WORKLOG](WORKLOG_2026-11.md), "The whole stack together"), code-cache
  module placement, a 1 MB JIT buffer.
- `THIRD_PARTY_ATTRIBUTION.md` names removed code (`keybinds.c`,
  `glsl_shader.c`, `snes/dsp_regs.h`, since 2026-12-30 `util.{c,h}`, `widescreen.h` and
  `snes/color_lut.{c,h}`, whose licence texts are still in
  `third_party/psxrecomp_color_lut/`; CMake targets, the CLI package tools,
  the debug server's `cx4_state`; since 2026-12-31 the wide PPU model; since 2026-12-27 also `recompiler-rs/` and
  the native analyzer), and has no section for
  `third_party/newlib`, which is built into every ROM. A licence text:
  the owner edits it.
- Documents proposed for removal or merging (2026-12-13 review):
  `RASTER_REGISTERS.md` with the raster headers no N64 code includes; the
  three coprocessor-selection notes into one. (The recompiler's notes went
  with it, 2026-12-27.)
- ~~The coverage explorer's frontier order (`COV_ORDER`, 2026-12-17). The
  default is 1: untried branch sides are tried biggest-first, by how much
  never-run code stands behind them (stopping at bytes normal runs read as
  data); 0 is address order. 600 s each, concolic on: SMW 29,230 to 41,176
  instructions (+41%), Joe & Mac 2 35,224 to 37,996 (+8%), Pitfall 10,709
  to 10,636 (its program is already fully found). Of SMW's 12,821 new
  instruction starts, 10,439 lie on bytes the address-order run's static
  pass already called code and 3 on bytes it saw read as data. Keep 1 as
  the default?~~ 2026-12-17: yes, by owner decision.
- ~~Tier 1 on `main` keeping more in RAM (2026-12-18, [TIER1_C.md](TIER1_C.md),
  "Why the code cache is slower on main"): `T1OOL=1 T1KEEP=990` (general
  accesses through one shared copy, 99% of the entries' functions kept,
  as the draft keeps) against today's `T1KEEP=950`. Exact on the three
  games; run stage SMW 33.94 -> 27.62 ms (-18.6%), JM2 17.49 -> 17.26
  (-1.3%), Pitfall 22.89 -> 21.62 (-5.5%); RAM left at start SMW 836 KB,
  JM2 660, Pitfall 1,140. Make it `main`'s default? (The code cache on
  top does not fit SMW or JM2 yet; Pitfall gains 3% more with it.)~~ 2026-12-18,
  decided: `T1OOL=1 T1KEEP=990` with the code cache and far calls
  (`T1COLD=1 T1CACHE=256 T1FAR=1`) is `main`'s default, the two stacks 64
  KB each (`STACKKB`) to make room. The cache on top, against the same
  build without it: SMW -3.2%, JM2 +1.4% (whole frame -0.8%), Pitfall
  -7.1%; state equal on the three games (SMW 236 frames, JM2 209,
  Pitfall 192).
- The project rules, reviewed 2026-12-13 (`AGENTS.md`, `MEASURING.md`):
  - ~~The truth build's flags.~~ 2026-12-30: written down
    ([MEASURING.md](MEASURING.md), "Exactness first").
  - ~~The HLE policy in another repository, unreachable from here.~~
    2026-12-13: removed from `AGENTS.md`, with the references to it; to be
    set up again if needed.
  - ~~"Optimization scope" (2026-10-28), in the desktop project's terms.~~
    2026-12-13: removed, with the directions of 2026-10-29 in it; to be
    defined again as the work goes on.
  - ~~"Publish at the end" (2026-10-29).~~ 2026-12-13: removed.
  - ~~The merge direction between `main` and `hle-draft`.~~ 2026-12-13:
    `main` is the main branch; `hle-draft` will be merged into it
    eventually. 2026-12-24, changed by the owner: it will not be; `main`
    is the primary work again, and keeps the emulated timing, for sound
    above all. `hle-draft` stays as a reference.
  - `PERMISSIONS.md` and `CONTRIBUTING.md` speak of SNESRecomp, the
    upstream project; whether the same grant covers SuperDuperFX's own code
    is a licence question for the owner.
- ~~Code in RAM, and fills and copies as one entry, in the compact interpreter
  ([CODE_SIZE.md](CODE_SIZE.md), section 4). Build them, and take loop work up
  again (put off 2026-12-11)?~~ Decided 2026-12-29: yes, code in RAM first,
  then fills and copies. Code in RAM is the interpreter build's default
  (`C8RAM=1`: SMW's run stage 0.9 ms less, Pitfall's loading 1.5 of 51 more);
  fills were built, gave 0.15 ms on one game and were removed; copies are too
  few to build. Both decided 2026-12-29.
- ~~One small loop around the compact interpreter in place of the lean and the
  big loop.~~ Decided 2026-12-29: yes, for the interpreter build only; built
  (`C8LOOP=1`, [CODE_SIZE.md](CODE_SIZE.md), section 4, "One loop").
- ~~A third picture buffer as the default ([CODE_SIZE.md](CODE_SIZE.md), section
  4, "A third picture buffer")?~~ Decided 2026-12-29: yes (`PICBUFS=3`; ares:
  SMW 36.8 to 45.9 frames a second, Joe & Mac 2 43.1 to 48.7, Pitfall 53.1 to
  54.4; the owner's console: SMW 31.3 to 38.7).
- ~~The resampling on the RSP, then the sound clock by the batch ([CODE_SIZE.md](CODE_SIZE.md),
  section 4, "What is left in the sound"): build them?~~ Decided 2026-12-31: yes, in that
  order.
- ~~`AUDIORATE=1`: keep, now that the RSP resamples?~~ Decided 2026-12-31: removed.
- ~~Two independent S-DSPs, before or after the RSP's 16 ms a picture?~~
  Decided 2026-12-29: put off, at most 0.8, 0.3 and 0 ms
  ([DSP_FRONT_END.md](DSP_FRONT_END.md), item 5).
- ~~The sound driver's pass in one go, exact ([CODE_SIZE.md](CODE_SIZE.md), section
  4): build it?~~ 2026-12-29, decided: yes. Built as `SPCRUN=1`: exact, run
  stage 0.2 to 0.6 ms shorter on the three games; the whole frame 0.15 ms
  shorter on Pitfall, the same on SMW and Joe & Mac 2, which then wait for the
  picture. ~~As the default?~~ Decided the same day: yes.
- The sound driver's register accesses made in place ([CODE_SIZE.md](CODE_SIZE.md),
  section 4, "What the drivers spend their instructions on"): next?
- ~~The sound driver interpreted, `SPCINT=1`: keep it, or out?~~ 2026-12-30,
  decided: the default, the lifted C off (`SPCINT=0`). It is 0.04 to 0.47 ms a frame
  slower in play, but can become independent of the driver, which the C cannot.
- ~~The next step of that ([CODE_SIZE.md](CODE_SIZE.md), section 4, "A driver the
  build does not know"): any driver, its wait loop found while the game runs?~~
  2026-12-30, decided: yes, and built. Play the same; Pitfall's loading 0.8 ms
  longer.
- ~~Find the driver's variables as it runs, too?~~ 2026-12-30, decided: yes, and
  built (`SPCLEARN=1`; [CODE_SIZE.md](CODE_SIZE.md), section 4, "The driver's
  variables learned while it runs"). Play is within 0.1 ms, and an interpreter
  build needs no explorer. A save for them would win nothing.
- ~~`FESKIP=1` with the learned list: keep it? It is the one thing in the sound
  that is not exact (a silent voice's end bit, Pitfall's `$53`), and now goes by
  what the interpreter has seen so far. `FESKIP=0` is exact and costs Pitfall
  3.1 ms a frame, the other two nothing.~~ 2026-12-30, decided: it stays on.
- ~~The lifted C driver and its tools (`SPCINT=0`; `spcir`, `spc2c.py`, `liftspc`,
  `auto.py`): remove them?~~ 2026-12-30, decided: yes. Done the same day, with
  `SPCHLE`, `SPCIR`, `SPCCOV`, `SPCINT` and `SPCLEARN`
  ([SPC_DRIVER_HLE.md](SPC_DRIVER_HLE.md)).
- ~~The build options, after an audit ([BUILD_OPTIONS.md](BUILD_OPTIONS.md)), four
  questions~~, all decided 2026-12-30:
  1. What is broken or out of reach: removed.
  2. ROM paging: always on.
  3. The interpreter (`COMPACT=1`) becomes the default build. Tier 1 and the JIT
     stay, for reference: there may be lessons left in them, or a way back.
  4. The `0` of the 22 finished steps: dropped. A reference is kept for each part.
- ~~After the audit of 2026-12-30 (last section): the translator, Tier 1 and the JIT
  out?~~ 2026-12-31, decided: out, all three, with Z3. The branch `tier1-jit-ref`,
  at `385aa17`, keeps them.
- ~~Which cartridges?~~ 2026-12-30, decided: LoROM only at first. HiROM and the
  others wait.
- ~~ares's left out instruction-cache misses ([ARES_TIMING.md](ARES_TIMING.md)): count
  them by default?~~ 2026-12-30, decided: yes.
- Hints for the compact interpreter ([CODE_SIZE.md](CODE_SIZE.md), section 4;
  ideas, not built): which first, and whether what a session shows may
  rearrange the handlers, and be kept in the save memory?
- ~~`PORTQ=1` ([CODE_SIZE.md](CODE_SIZE.md), section 4): a
  write to a sound port only waits in the queue. Exact on the three games'
  state. With `COMPACT=1`: Joe & Mac 2's loading 9 and 10 ms a frame shorter
  (windows 180, 240), SMW's and Pitfall's 0 to 1; play the same but Joe & Mac
  2 +0.2 ms. With Tier 1: exact, play the same, Joe & Mac 2 6 ms shorter in
  window 240, Pitfall 9 in 720. As the default?~~ 2026-12-28,
  decided: yes.
- ~~`PORTAHEAD=1` ([WORKLOG](WORKLOG_2026-11.md), "The sound CPU runs ahead"),
  2026-12-28: built and on by default on the working branch, exact; run stage
  SMW +0.2%, Joe & Mac 2 -3.6%, Pitfall -7.8%, loading 17 to 95% shorter in
  Pitfall. Keep it as `main`'s default?~~
  2026-12-28, decided: yes.
- ~~Smaller code, the next large project ([CODE_SIZE.md](CODE_SIZE.md),
  2026-12-28): the order of its section 2, and which structure of its
  section 3 to try (a budget a routine; a dense form for code that runs
  once a frame; timed reads as formulas).~~
  2026-12-28, decided: Tier 1 made smaller first (`-Os`, one time check a
  run), then the dense form, run by handlers, as the interpreter tier. The JIT
  stays beside it until counts show whether it is still needed.
  Built (the default since 2026-12-30): `COMPACT=1`, the whole game on the compact form
  (CODE_SIZE.md section 4), handlers in assembly: in play faster than Tier 1
  in all three games, slower while loading. `T1RUN` and `T1OS` are measured
  (section 5) but `T1RUN`'s state checks are not run.
- ~~Optimized assembly blocks for the compact interpreter ([CODE_SIZE.md](CODE_SIZE.md),
  section 6, 2026-12-28): made at build time for all covered code and loaded
  when a run-time counter finds them hot, or made on the console from the
  interpreter's lists?~~
  2026-12-28, decided: at build time; later the same day, the whole idea
  dropped for now, for the cache's sake.

## 3. The 65816 core

- The compact interpreter, now the default, does not keep the open-bus latch after
  a plain access ([CODE_SIZE.md](CODE_SIZE.md), section 4). The three games' state is
  the same; whether another game could read a stale one is not worked out.
- It has run only plain LoROM games. HiROM and the coprocessors have not been
  tried on it (not aimed at for now: section 2, "Which cartridges?").
- Handlers for `PLP`, `PLD` and `JML [a]`, which are single steps of the reference
  interpreter now. (~~`JSR (a,X)`~~: done 2026-12-31.)
- What the audit of 2026-12-31 found, in order ([CODE_SIZE.md](CODE_SIZE.md), section 4, "Is the CPU
  done?"): ~~sound uploads~~ (section 4; a third off, 2027-01-01), ~~DMA from the cartridge, `JSR (a,X)`~~ (done the same
  day: Pitfall's level 25.5 -> 21.3 ms a frame), then small things.
- Hints and what a session learns: section 2.
- The owner's sessions profiled (2027-01-01), five causes ([CODE_SIZE.md](CODE_SIZE.md), section 4, "Where play goes"): DMA's word loops,
  the beam's walk and SMW's single steps are built (SMW's level 1.49 ms less, Pitfall's 0.42); the sound front end's upkeep was tried and
  gained nothing. Left: register accesses (0.5 to 1 ms by estimate) and the instruction cache's misses, both to be talked through first.
- What one guest instruction costs, counted, and a plan in five steps (loop rule, registers, `JSR (a,X)`/`PLB`/`PLP`, smaller entries, the
  sound CPU's host side): [CODE_SIZE.md](CODE_SIZE.md), section 4, "What an instruction costs". Steps 1 to 3 chosen by the owner (2027-01-02); all three are built. Step 4 (2027-01-02) was built too, was not faster and is taken out. Step 5 is not designed yet.
- *An instruction across a bank's end* (its last bytes at `$xx:0000`, which in most banks is WRAM): a list takes those bytes as ROM's, and in
  fast ROM charges 6 clocks for each and not 8. Found by the compact test 2027-01-02, which leaves such places out. No game
  is known to have one; the cure is to leave it to a step.

Left from the JIT's list (the rest went with it: [CPU_REDESIGN.md](CPU_REDESIGN.md), and
this file on the branch `tier1-jit-ref`):

- The interpreter's PEA special case for `#$C2AE` (clears Y; `interp816.c`): find what
  it is for. It is title code in the shared core, as are the Star Ocean guest-PC cases
  in the bridge ([BRINGUP_NOTES.md](BRINGUP_NOTES.md)); move them out.
- Torture test (`n64/tools/cpu_torture.sh`): more seeds; the write-only latches
  (window, colour maths, mode registers) are not covered.

## 4. Sound

- The S-DSP front end made cheap instead of removed (2026-12-14): parked
  voices built (exact since 2026-12-23: section 2),
  and a five-step plan for the rest, in
  [DSP_FRONT_END.md](DSP_FRONT_END.md). It supersedes steps (1) and (2)
  of the item below: ENDX and ENVX stay answered by the front end.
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
  whole; ~~why `dsp_fe_run` costs what it does in SMW~~ (2026-12-30: 120 blocks a
  frame that sound, 9 us each: [CODE_SIZE.md](CODE_SIZE.md), section 4)
  ([SPC_TRANSLATOR.md](SPC_TRANSLATOR.md)).
- Live bytes and BBS/BBC on I/O (2026-12-07): on by default, never run on
  the three games ([SPC_TRANSLATOR.md](SPC_TRANSLATOR.md), "Live bytes").
- Pitfall's own run is not reproducible between builds after about frame
  800 ([SPC_TRANSLATOR.md](SPC_TRANSLATOR.md)): find out whether that is
  a determinism fault.
- Sound uploads: a direct way to the port, then one small loop for both CPUs are built (2027-01-01, Pitfall's upload
  frames 58.8 -> 41.0 -> 17.1 ms run stage, SMW's boot 103.6 -> 70.3 -> 25.8); skipping idle turns of any loop was tried
  and saves nothing. Left: 3 (a receiver's loop worked out in one step), only if uploads still matter:
  [CODE_SIZE.md](CODE_SIZE.md), section 4, "Sound uploads: what could be done". What was known before:
- Loading (Pitfall's, frames 600-720 and 1800-1980): what is left after
  the SPC runs ahead in a poll ([WORKLOG](WORKLOG_2026-11.md), "The sound
  CPU runs ahead"): about 350 waits a game frame, one a byte, some 2,000
  cache lines and 470 instruction misses each. The console's boot ROM loop
  (`$FFC0`), which receives the bytes, is interpreted: the translator does not
  take it (at most 6%, by lines).
- `SPCDBT_TEST` runs two APUs and does not cover the split.
- The interpreted driver's stack pushes (`PUSH`, `spc_hle.h`) do not ask the
  front end, so a voice that plays from page $01 may read a byte pushed
  after its sample. Pitfall's unused voices do now and then (493 blocks of
  244,788 in a recorded run; none in the others). No state difference seen
  (773 frames compared). Parking refuses such samples.
- Red: phase 2 scheduling and phase G beyond the scene's rectangles, deferred until
  the RSP is loaded; RSP dual-issue interleaving of the tile conversion,
  the scene command and the S-DSP mix ([RED_DESIGN.md](RED_DESIGN.md)).

## 5. Picture

See [PPU_DESIGN.md](PPU_DESIGN.md) (its status line says what is built).

- Pitfall's waterfall (its attract sequence, from about frame 4620 without input), now
  blended by the RDP, on the console: that it looks right, and the RDP's time
  ([PPU_DESIGN.md](PPU_DESIGN.md), "One background at 50%").
- SMW's circle (a window of another width on every line): up to 122 ms of present a frame. A general
  way is written down, not built, on hold since 2026-12-31 (owner: the graphics may be redesigned, the CPU first);
  its mosaic fade, 42 to 108 ms of drawing, is 10 to 35 since 2026-12-31 ([PPU_DESIGN.md](PPU_DESIGN.md), "Sprites on the
  subscreen, and what else SMW's menus cost", with an idea for each). No run without a pad
  gets there.
- Joe & Mac 2's see-through water: 117 -> 25.5 ms a frame in ares since 2027-01-01, blended by the RDP
  ([PPU_DESIGN.md](PPU_DESIGN.md), "See-through water"). On the console: that it looks right, and the RDP's time. Its short fade out is still
  composed, 100 ms of PPU stage a frame; 82% of the PPU stage there was `bg_big_row`, 16x16 tiles a pixel at a time. Idea for
  all composed lines: those rows by the tile, and a layer's row made once for both screens.
- Sprite planes on the CPU: where a front sprite of lower priority overlaps another, `obj_mask_scene` sends the line to
  `expand_obj`. Pitfall's frames 3060 to 3179: PPU 9 ms, half of it `expand_obj` and the `memset` of the planes. Joe & Mac 2 has
  stretches like it (4620, 6660, 7800-7979), not profiled.
- Two-screen colour math other than that is still composed, some 40 ms for a full
  screen: plan B2 there.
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
- Smaller: math and black TLUTs on the RSP; TMEM groups kept across commands; a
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

- The layout made by the build is the default since 2026-12-25
  ([WORKLOG](WORKLOG_2026-11.md), "The layout made by the build"). Left out
  of it: the game's own sound-driver routines, which would need a profile of
  that game (simulated, from its own trace, so at best: some 2 to 7% fewer
  run-stage misses).
- libdragon's `memset` has no place in the layout: it has no section of its own in
  the link.

- ~~Search for the positions once more when the code settles, with traces of every
  game's start, loading and play.~~ Done 2026-12-31 (`profile/layout_search.py`;
  [WORKLOG](WORKLOG_2026-11.md), "The layout searched once more"). Not after each
  change: again when much of the code has moved, or when a new game starts slowly
  (a game left out of the search had up to twice the misses in its boot).
- Split rare paths out of the big busy functions: of the 200 busiest
  functions' lines only 20 to 27% are busy in play (same place).
- In Joe & Mac 2's and Pitfall's first 60 frames the older C interpreter
  (`interp816_runOpcode`, `_interp_run_core`) runs, 18 and 31% of the code
  lines traced; in play about 1% or less. Which game code sends it there has
  not been looked at.
- Data cache: one guest-stack line against the ROM page of Pitfall's hot
  loop (1.4 ms); heap objects placed by allocation offset
  ([WORKLOG](WORKLOG_2026-11.md), "Data cache"; [BRINGUP_NOTES.md](BRINGUP_NOTES.md)).

## 8. The recompiler (host side)

Nothing open: SNESRecomp's own recompiler was removed on 2026-12-27 (owner
direction); the last commit that has it is `983fdf7`. Tier 1, which took its
place, went on 2026-12-31.

## 9. Build, tests, tools

- Tetris Attack: a BRK at boot whose handler's wait loop hits the step cap
  ([BRINGUP_NOTES.md](BRINGUP_NOTES.md)).
- libdragon's `rspq_set_syncpoint_hook` is unused since the RSP SPC was
  removed.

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

**Removed 2026-12-30** (the clean-up put off on 2026-12-18), in two steps:

- Units and tools nothing in any N64 build called: `widescreen`, `state_dump`,
  `host_paths`, `rom_image_verify`, `rom_identity`, `sha1`, `snes_overlay_draw`,
  `snes_rewind`, `rom_patch`, `execution_mode`, `host_mesh`, `host_mesh_builder`,
  `guarded_patch`, `generic_frame_driver`, `color_lut`, `util`, `cpu_trace.c`,
  their tests, and the host tools `align_scan.py`, `fp_compare.py`, `snes.py` and
  `rom_identity.py`. The six builds compared (default, JIT, Tier 1,
  `RENDER=0`, `SPCDRV=0`, all three picture options 0) have the same functions with
  the same instructions but for addresses.
- Hooks that ran every frame or every sound buffer and could not be switched on:
  `framedump`, `mod_audio`, the S-DSP capture to a file, the debug server's frame
  record. Exact on the three games (207, 307 and 187 frames, 0 differ).
  Whole frame, both steps together, in ares: play SMW 19.86 -> 19.99 ms, Joe & Mac 2
  17.53 -> 17.51, Pitfall 18.03 -> 18.08; frames up to 480 0.1 to 2.8 ms slower,
  Pitfall's loading 73.5 -> 76.3. Nothing was added there: the layout fills the gaps
  between the placed functions with other rarely run ones than before.

**Removed 2026-12-31: widescreen and HD Mode 7** (`ws_shadow`, `hd_jobs`,
`mode7_hd.h`, `mode7_reconstruct.h`, the wide forms in `ppu.c`, `ppu.h` and
`ppu_legacy.c`, and their tests). Nothing on the N64 could switch them on; the one
part that ran was the sprite motion history, a scan of 128 sprites a frame. `Ppu`
loses about 115 KB. Old and new `ppu.c` gave the same pictures, sprite flags and
state on 6,000 random register, VRAM and OAM sets of two frames each, in both
renderers. Exact on the three games (207, 264 and 187 frames, 0 differ). Whole
frame in ares: play SMW 19.19 -> 18.80 ms, Joe & Mac 2 17.40 -> 17.24, Pitfall
18.27 -> 18.06; boot 78.6 -> 80.1, 55.4 -> 56.1, 58.4 -> 57.7; Pitfall's loading
74.5 -> 75.4 (same placement lists, not searched again).

**Still in the build, from the desktop project** (what ran was looked at in the
three games, to about frame 1800, by the cache lines each function touched):

| Unit | What it is | In the default build |
|---|---|---|
| `snes_runahead.c` | run-ahead | one hook, always off |
| the wide replay in `snes/superfx.c` (`superfx_set_widescreen`) | a wider Super FX picture | linked, never ran; there is no Super FX game here to check its removal with |
| overlay capture and extra objects in `ppu.c` | drawing layers or added sprites apart, for a desktop host | never switched on; tests use them |
| `snes/ppu_legacy.c`, most of `ppu.c`'s drawing | the software picture | linked, never ran; `RENDER=0` and `RENDER=2` need it |
| `snes/dsp_shadow.c`, `snes/audio_shadow.c` | checks of the S-DSP | stubs |
| `cpu_trace.h`, `debug_server.h`, `SNESRECOMP_TRACE=1` | tracing; no code is left behind it | empty macros |
| `ppu_dma_trace.c`, `audio_trace.c` | records for the debug server | stubs |
| `RecompStackPush`, `RecompStackPop` | the run stack, for reports | run at every entry of the interpreter (the names it made there went 2026-12-31) |
| `msu1.h`, the stubs in `n64/src/n64_stubs.c` | MSU-1, stubbed off | calls kept |

## The audit after the interpreter (2026-12-30)

What the default build still has of Tier 1, the JIT and what came before them.
In ares, three games, to about frame 1800.

- ~~**The old loops round the interpreter** ran until the sound clock was set up.~~
  Done 2026-12-31: `c8_loop` runs from power-on, and the default build enters
  `_interp_run_core` only for a cartridge with a coprocessor (0 times in the three
  games, against 60 and more before, counted in the state runs). Exact (207, 307
  and 187 frames, 0 differ). Whole frame, ms, in ares: the first 120 frames Joe &
  Mac 2 86.9 -> 57.2, Pitfall 102.7 -> 57.6, Super Mario World 87.0 -> 87.7 (its
  boot is the sound upload); frames 121 to 480 33.7 -> 33.8, 40.9 -> 41.9,
  46.3 -> 44.6; play 19.80 -> 19.88, 17.51 -> 17.54, 18.08 -> 18.26.
- ~~**The SPC700's translator** (`SPCDBT=1`) was in the default build, for the boot
  ROM and uploads.~~ Removed 2026-12-31 (owner decision): 52 KB less code, 446 KB less
  RAM besides. Exact (207, 307 and 187 frames, 0 differ). Whole frame, ms, in
  ares, against the commit before: first 120 frames SMW 87.7 -> 78.8, Joe & Mac 2
  57.2 -> 55.4, Pitfall 57.6 -> 58.4; frames 121 to 480 33.8 -> 33.0, 41.9 -> 41.4,
  44.6 -> 44.6; Pitfall's loading 75.4 -> 74.5; play 19.88 -> 19.84, 17.54 -> 17.52,
  18.26 -> 18.14. **The 0.2 to 1.0 ms that `SPCDBT=0` had cost in play was where code
  and data lie**, not the interpreting: built in but never used, it cost nothing.
  `host_main` held the translator's reports; without them it was 1 KB shorter,
  and its loop over the lines came to lie on `ppu_rasterApplyLine`, which it calls
  (900 instruction misses a frame in SMW); its stack frame was 176 bytes smaller,
  which put `dma_doHdma`'s on `s_hdma_last` (1,400 data misses a frame). Moved back:
  `host_main`'s position by 6 lines, the main stack's top by 176 bytes. So a change to
  `host_main` or to its locals can cost half a millisecond by itself.
- ~~**Tier 1 and the JIT themselves** were not in the default build, but in the tree:
  some 14,000 lines with their tools, and `third_party/z3` (28 MB).~~ Removed
  2026-12-31 (owner decision); the branch `tier1-jit-ref` has them. What the interpreter
  used of `jit816.inc` is its own now: the opcode table (`opcodes816.inc`), the rules
  for hardware registers, a few variables. `COMPACT=0` is `interp816.c` alone. Exact (207,
  306 and 187 frames, 0 differ); play 19.84 -> 19.75 ms, 17.52 -> 17.57,
  18.14 -> 18.24, the size the same to 24 bytes. The interpreter's host test finds the
  code to test by itself, and leaves 24, 35 and 38 of 578 handlers untested on the
  three games, where with the explorer's records it was 93, 127 and 173. An idea that
  looks through a game's code at build time (hints: section 2) would need an
  explorer again: that branch's is the place to start.
- **The coprocessors** (SuperFX, SA-1, CX4, DSP-1, S-DD1, and a second copy of the
  65816 interpreter for the SA-1): some 64 KB of code that no LoROM game without
  one runs.
