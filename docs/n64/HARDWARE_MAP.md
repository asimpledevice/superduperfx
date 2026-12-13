# SNES hardware to N64 hardware, feature by feature

Started 2026-11-30 (owner direction: plan from the SNES hardware outward,
not from a game ROM outward; base hardware first, expansion chips later,
compiled-code cost later; the 65816 side first).

Every thing the base SNES can do gets a row: what the N64 does in its
place, how the access has to be timed, where it stands, and what is left.
Games are test consumers and tell us which rows are hot; they do not decide
which rows exist.

Status (2026-12-13): the rows below are as of 2026-11-30 and 2026-12-01.
Since then, on by default: bulk general DMA to VRAM, OAM and CGRAM
(`DMABULK=1`, 2026-12-01); register accesses from translated blocks
through register-only bus functions that keep the slice when they cannot
move an event (`JITREG=1`, `JITIOKEEP=1`, 2026-12-01/02; see
[CPU_REDESIGN.md](CPU_REDESIGN.md) steps 2 and 3). Rows still reading
"generic path" for those cases are older than that.

## How to read it

**Timing class** -- what an access needs from the rest of the machine at
the moment it happens. This is the column that decides cost.

| Class | Meaning | What it should cost on the N64 |
|---|---|---|
| **L** latch | A write that only changes what is drawn or played later | Store the value with the beam position; stay in the compiled block |
| **C** compute | A pure function of values the CPU already wrote | Inline arithmetic |
| **T** timed read | A read whose value depends on the clock (beam, SPC, pad shift) | Bring that one clock up to date, read, stay in the block |
| **X** control | Changes when the next event is due (interrupts, timers, transfers) | Recompute the next event; the only class that ends a block |
| **B** bulk | Moves many bytes in one go | One copy and one dirty range, not a register access per byte |
| **A** async | Happens to the CPU at a clock value | One compare against the next event at block boundaries |

**Status**

- **native**: an N64 mechanism does the work (RDP, RSP, inline code).
- **exact, generic path**: correct, but every access goes through the
  generic bus function, catches the beam up and ends its block.
- **partial**: some cases native, the rest fall back (named in the row).
- **not audited**: I have not read the code path for this row yet. These
  are to be filled in, not assumed.

What "generic path" costs today (Joe & Mac 2 / Pitfall, 2026-11-29,
instrumented builds, so shares more than absolutes): register accesses and
DMA 4-7 ms a frame, the loop around the blocks 4.5-5.5 ms (Pitfall leaves a
block 540 times a frame, about 10 us a trip), against about 1 ms for the
4,000 game instructions themselves.

## 1. The 65816

| SNES feature | N64 counterpart | Class | Status | Left to do |
|---|---|---|---|---|
| Instructions, native mode, 8/16-bit A and X/Y | Translated blocks (JIT, per game at run time) or compiled C (per game at build time); interpreter as the reference | - | native; interpreter for JSR (a,X) and code in RAM | Compiled-code cost is deferred (dead flags, pinned registers) |
| Emulation mode (E=1) | Interpreter only | - | exact, interpreted | Fine unless a game lives there; count it |
| Decimal mode | In the flag model (D kept in P) | - | native | - |
| Flags | Lazy N/Z, C and V in FPU registers | - | native | Dead-flag elimination (deferred) |
| Block moves (MVN/MVP) | Interpreter only: one byte an execution, the instruction repeating itself (`pc -= 3`); the lean loop takes a trip a byte | B | exact, a byte at a time | One copy with the cycle charge, like DMA, when no interrupt falls inside; count its use first |
| WAI, STP | Wait detector and replay skip idle time exactly | A | native | - |
| Cycle timing (6/8/12 master clocks an access) | Charged per instruction; the beam and SPC run from it | - | native | - |
| NMI | Scheduled at the beam's vblank edge | A | native | - |
| IRQ (H/V timer) | Scheduled from the timer registers | A | native | - |
| BRK, COP, reset, ABORT | not audited | A | not audited | Low priority: rare |
| Idle loops and polls | Wait replay; port-poll replay for SPC handshakes | T | native | SPC catch-up inside a replayed poll is still the loading scenes' cost |

## 2. Memory map

| SNES feature | N64 counterpart | Class | Status | Left to do |
|---|---|---|---|---|
| WRAM, 128 KB | RDRAM; inline loads and stores from blocks | - | native | Unpinned in the data cache (first pages share positions with other hot data) |
| Cartridge ROM (LoROM, HiROM, mirrors) | Cart ROM through a TLB-paged window (`ROMPAGING`) or linked in | - | native | - |
| Save RAM | A block of RDRAM (`cart->ram`); nothing in `n64/src` writes it to a save device (since written: `n64_save.c` with `SAVE=1`, default 0, never run; section 10) | - | **gap**: saves are lost at power-off | Owner decision: which N64 save type (SRAM 32 KB fits most carts; FlashRAM 128 KB the rest), then write-back on change |
| Open bus | Last bus value kept by the CPU core | T | exact, generic path | Only matters for reads of unmapped addresses |
| WRAM port ($2180-$2183) | Generic bus function | L / B | exact, generic path | Inline; as a DMA target, one copy |

### Where the N64's 8 MB of RDRAM goes (draft builds, 2026-12-12)

Measured at frame 300 with `N64_MEM_REPORT` and an allocation trace, SMW
(cartridge in RAM) and Joe & Mac 2 (paged, `ROMPAGING=1`; Pitfall the same
as JM2), today's draft defaults. KB.

| | SMW | JM2 |
|---|---|---|
| Program code (text, read-only data) | 1,208 | 1,208 |
| Static data | 2,879 | 2,879 |
| Heap in use | 3,031 | 2,708 |
| Heap holes (SMW: the freed ROM loading buffer) | 393 | 20 |
| Free above the heap | 680 | 1,376 |

Static data:

| | KB |
|---|---|
| 65816 translator: code buffer 384, entry table 256, the rest 172 | 812 |
| Stacks: the host's and the blue thread's, 256 each | 512 |
| SPC700 translator (code, blocks, pages) | 406 |
| PPU and picture | 303 |
| S-DSP on the RSP (slots 170, sample ring 64, shadow 32) | 267 |
| WRAM | 128 |
| APU | 96 |
| A debug trace buffer (`recomp_apuram_trace_tick`, env-gated, never on) | 64 |
| Everything else | about 190 |

Heap:

| | SMW | JM2 |
|---|---|---|
| PPU frame descriptions (a frame record and 12 planes) | 782 | 782 |
| Cartridge ROM (SMW whole; JM2 a 192 KB window) | 512 | 192 |
| Tile cache (RSP) | 451 | 451 |
| N64 frame buffers (2 x 320 x 240 x 16 bit) | 300 | 300 |
| 32-bit SNES picture (`s_pixels`; whether RENDER=1 needs it is not checked) | 224 | 224 |
| PPU, APU and S-DSP state | 374 | 374 |
| VRAM copies (closed frames) | 128 | 128 |
| libdragon (audio, RSP queue) | 156 | 156 |
| RSP overlays' buffers (scene, compositor, BG) | 89 | 89 |

## 3. CPU-side registers ($4016, $4200-$421F)

| Register | What it does | Class | Status | Left to do |
|---|---|---|---|---|
| $4200 NMITIMEN | Enables NMI, H/V IRQ, auto-joypad | X | exact, generic path | Keep as control; nothing else should be |
| $4201 WRIO | I/O port; bit 7 latches the beam counters | L (T when it latches) | exact, generic path | Inline unless the latch edge occurs |
| $4202-$4203 multiplier | 8x8 multiply into $4216-17 | C | exact, generic path | Inline: one multiply |
| $4204-$4206 divider | 16/8 divide into $4214-17 | C | exact, generic path | Inline: one divide |
| $4207-$420A H/V timer targets | When the IRQ fires | X | exact, generic path | Control; recompute the next event |
| $420B MDMAEN | Starts general DMA | B + X | exact, generic path, a byte at a time (to VRAM, OAM, CGRAM: one loop since 2026-12-01, `DMABULK=1`) | Section 4 |
| $420C HDMAEN | Arms HDMA channels for the frame | X | exact, generic path | Section 4 |
| $420D MEMSEL | FastROM access speed | L | native: `WriteReg` (the layer above the register file, which every path's `cpu_write8` goes through) keeps the bit in `g_memsel`; the interpreter's region speed, the compiled code's charge (`g_code_speed`) and the JIT (which drops its blocks when the bit changes) all follow it (checked 2026-11-30 by reading the code; Joe & Mac 2, Pitfall and Tetris Attack declare FastROM in their headers, but the write itself has not been logged in a run) | Stay in the block (the JIT must still drop its blocks) |
| $4210 RDNMI | NMI flag, cleared on read | T | exact, generic path | Derive from the beam clock; stay in the block |
| $4211 TIMEUP | IRQ flag, cleared on read | T | exact, generic path | Same |
| $4212 HVBJOY | vblank, hblank, auto-joypad busy | T | exact, generic path | Same; the most polled register in boot and wait loops |
| $4213 RDIO | Reads back $4201 | C | exact, generic path | Inline |
| $4214-$4217 results | Multiplier and divider results | C | exact, generic path | Inline |
| $4218-$421F auto-joypad data | Pad state latched once a frame | C | exact, generic path | Inline loads (valid while not busy) |
| $4016-$4017 manual pad port | Strobe and serial read | T | exact, generic path | Rare outside boot; leave generic |

## 4. DMA and HDMA ($4300-$437F)

| SNES feature | N64 counterpart | Class | Status | Left to do |
|---|---|---|---|---|
| Channel registers | Plain state | L | exact, generic path | Inline stores |
| General DMA to VRAM ($2118/19) | Per byte: a PPU register write with its stamp, write log and raster-journal call (from work RAM or a plain cartridge: one loop, `DMABULK=1`, default since 2026-12-01) | B | exact, slow (bulk: exact) | One copy into VRAM, one dirty range for the tile cache, one journal note |
| General DMA to OAM ($2104) | Per byte, as above (bulk as above since 2026-12-01) | B | exact, slow (bulk: exact) | One copy of the sprite table |
| General DMA to CGRAM ($2122) | Per byte, as above (bulk as above since 2026-12-01) | B | exact, slow (bulk: exact) | One copy, one palette-dirty mark |
| General DMA to WRAM ($2180) and from the B bus | Per byte | B | exact, slow | One copy |
| DMA to the sound ports | Per byte, each a port write | T | exact, generic path | Leave generic: rare |
| DMA's CPU halt (8 master clocks a byte) | Charged before the transfer | - | native | - |
| HDMA, per-line register writes | Applied by the beam at each line; recorded in the raster journal | L | native (journal) | The per-line cost on the CPU is part of the PPU stage |
| HDMA's CPU pause (about 18 master clocks a line plus 8 a byte while any channel is on) | Not charged: the transfer takes no guest time (snes.c says so beside the DMA charge) | - | **gap** (timing) | Charge it at the transfer, as general DMA is; an accuracy item, measured against a reference before and after |
| HDMA indirect tables, mid-frame enable | Journal records $420C with its line | X | native | - |

## 5. PPU registers ($2100-$213F)

Every write already lands in the raster journal with its line
(`ppu_rasterRecord`), so the picture side is hardware-first today. What is
missing is that the CPU side does not know these are latches.

| Registers | What they do | Class | Status | Left to do |
|---|---|---|---|---|
| $2100 brightness and blanking | Fade, forced blank | L | native (brightness in the palettes, TLUTs; a combiner multiply with minute fade differences was accepted 2026-11-25 but is not built) | Stay in the block |
| $2101, $2102-$2104 sprite size, OAM address and data | Sprite table | L | native | Stay in the block |
| $2105-$210C modes, mosaic, tilemap and tile bases | Background set-up | L | native | Stay in the block |
| $210D-$2114 scroll (write twice) | Scroll | L | native | Stay in the block |
| $2115-$2119 VRAM address and data | Tile and map uploads | L | native (tile cache with dirty tracking) | Stay in the block; bulk through DMA (section 4) |
| $211A-$2120 Mode 7 matrix | Rotation and scaling | L | native (line sampling on the CPU, `mode7_row`; the RSP is not used for it) | Stay in the block |
| $2121-$2122 CGRAM | Palette | L | native (TLUTs) | Stay in the block |
| $2123-$212B windows | Window ranges and logic | L | native (scissors) | Stay in the block |
| $212C-$2133 screens, colour math, fixed colour, video mode | Layer enables and blending | L | partial: two-screen math is composed on the RSP, not blended by the RDP | Stay in the block |
| $2134-$2136 multiply result | Mode 7 multiplier readback | C | exact, generic path | Inline |
| $2137, $213C-$213D counter latch and readback | Beam position | T | exact, generic path | Beam clock, then read |
| $2138, $2139-$213A, $213B OAM, VRAM, CGRAM readback | Read video memory | C (after any pending bulk write) | exact, generic path | Inline loads |
| $213E-$213F status | Sprite overflow flags, field, version | T | exact, generic path | Needs sprite evaluation of the lines so far: keep generic, count it |

## 6. What the PPU draws

| SNES feature | N64 counterpart | Status | Left to do |
|---|---|---|---|
| Background modes 0-6, 8x8 and 16x16 tiles | RDP textured rectangles from an RSP-built tile cache (modes 0 and 1 with 8x8 tiles, `SCENE=1`); other modes and 16x16 tiles as plane rows (`rspbg` or CPU row builders) drawn by the RDP | native | Per-line CPU work in the PPU stage (5-6 ms a frame) |
| Mode 7, EXTBG | Line sampling on the CPU (`mode7_row`), drawn by the RDP | native | The sampler on the RSP, if a game needs it |
| Offset-per-tile (modes 2, 4, 6) | CPU row builders (`bg_opt_row`, `bg_px_row`), not the scene builder | native | - |
| Sprites, 128 with size pairs, priority, 32-a-line and 34-tile limits | Tile cache and RDP; exact evaluation in software state | native; sprite expansion still on the CPU | Sprite expansion on the RSP (pending) |
| Windows | Scissors | native | - |
| Colour math, fixed colour | Folded into the palettes (`tl_math`); the RDP blender's 50% blend is exact, its add and subtract are not | partial | - |
| Colour math between the two screens | Composed a line at a time on the RSP (`rspcmp`) | native, costly lines | Hardware flicker on the EverDrive is still open |
| Mosaic | Plane rows on the CPU (`bg_mosaic_row`), exact; the point-sampled upscale (minute differences accepted 2026-11-25) is not built | native | - |
| Direct colour | Mode 7 and mode 3 native; mode 4 with a non-zero palette number is a software line | partial | - |
| Hi-res (modes 5, 6), pseudo-hires | 256-wide picture; pseudo-hires ignored, as the reference renderer does | partial by decision | Revisit only if a title needs 512 columns |
| Interlace, sprite interlace | Field rows in modes 5 and 6; sprites from planes | partial | - |
| Overscan (239 lines) | `ppu_checkOverscan` latches it per frame in the reference PPU; the RDP path not checked | partial | Check the RDP picture on an overscan frame (test ROM) |
| PAL timing (312 lines, 50 Hz) | none: 262 lines is a constant in the beam code | **gap** (NTSC only) | Out of scope unless a PAL-only title is wanted |
| Brightness | Palettes (TLUTs per brightness level); not the RDP combiner | native | - |

## 7. Sound

| SNES feature | N64 counterpart | Class | Status | Left to do |
|---|---|---|---|---|
| Four ports each way ($2140-$2143) | A queue of 65816 writes stamped in guest time; reads catch the SPC up | T | native (exact), costly | The catch-up per read is the loading scenes' cost |
| SPC700 instructions | Run-time translator on the CPU; interpreter as the reference | - | native | 45% of its code is timekeeping (an edge check every 32 cycles) |
| SPC timers | Derived from the cycle count | T | native | - |
| IPL ROM, its mapping bit | In the SPC's memory model | X | native | - |
| DSP register writes and reads | Front end on the CPU tracks voices; writes go to the S-DSP on the RSP | L (T for ENVX, OUTX, ENDX) | native | Front end entered about 180 times a frame |
| BRR decode, 8 voices, pitch, envelopes, noise | RSP microcode | - | native | - |
| Pitch modulation | Voice handed to the RSP untracked | - | native, slow path | - |
| Echo and FIR, echo buffer in sound RAM | RSP, in place in sound RAM | - | native | - |
| Output | 32 kHz to the N64's audio interface | - | native | - |

## 8. Controllers

| SNES feature | N64 counterpart | Status | Left to do |
|---|---|---|---|
| Auto-read pads | N64 pad polled once a frame (`joypad_poll`), mapped to the SNES buttons; the busy flag runs 4224 master clocks from the vblank edge, as on hardware | native | - |
| Manual serial read | Generic path | exact, generic path | - |
| Multitap, mouse, Super Scope | not audited | not audited | Out of scope until a title needs one |

## 9. What this says to build first

The picture and the sound output are already planned from the hardware
outward. The 65816's side of the register file is not: sections 3, 4 and
the CPU half of 5 are almost entirely "exact, generic path".

1. **Count** (one instrumented run a game): accesses a frame by register,
   DMA bytes by destination, block exits by cause. It turns the classes
   above into milliseconds and orders the rest.
2. **The class table in the translator and the compiled-C bus calls**: L
   and C accesses stay in the block and skip the beam catch-up; T accesses
   bring one clock up to date and stay; only X ends the block.
3. **Bulk DMA** to VRAM, OAM, CGRAM and WRAM.
4. **A register test ROM**: one case a row of sections 3-5, checked against
   the generic path, since the games do not touch every register.
5. Fill in every "not audited" row.

The generic path stays selectable as the reference for each step.

## 10. Open accuracy and coverage items

Kept in one place so they are not lost (owner, 2026-12-01). None is a
speed item. Each needs a reference measurement before and after it is
touched.

| Item | What is known | What is needed |
|---|---|---|
| HDMA's CPU pause is not charged | The transfer takes no guest time; snes.c says so beside the DMA charge. A game with HDMA on gets slightly more CPU time a frame than on hardware | Charge it at the transfer; compare frame counts of a known scene with a reference emulator before and after |
| FastROM select ($420D) not seen written in a run | The bit is kept by `WriteReg` and the interpreter, compiled code and translator all follow it (read 2026-11-30); Joe & Mac 2, Pitfall and Tetris Attack declare FastROM in their headers | One log line in a check build that the write happens and the access speed changes |
| Save RAM (`SAVE=1`) never run | `n64_save.c` and the header's save type are written; it compiles; `SAVE` defaults to 0 | The two-boot test in ares (`-DN64_SAVE_SELFTEST`), then the owner's EverDrive (whose model may copy saves to the card only on reset) |
| Pitfall has no video-memory reference | `[ppumem]` did not exist when its reference states were taken; bulk DMA, sparse beam events and the replay fix are checked on it by WRAM, ARAM and S-DSP marks only | One reference run with today's check build |
| `WriteRegWord` to $2118 ignores the VRAM address remap and the write stamps | Seen while reading the compiled-C register path (2026-11-30): a 16-bit store to $2118 writes the word at the plain address | Check against `ppu_write` with remap modes 1-3; a torture case |
| Overscan on the RDP path | Latched per frame in the reference renderer; the RDP picture not checked | A test-ROM scene |
| PAL timing | None: 262 lines is a constant in the beam code | Out of scope unless a PAL-only title is wanted |
| BRK, COP, reset, ABORT | Not read | Read the paths; rare in games |
| Multitap, mouse, Super Scope | Not read | Out of scope until a title needs one |
| Not on hardware | Every default changed on 2026-12-01 (the lookup hash, bulk DMA, sparse beam events, the replay fix) and the sound-tempo fix before it are measured in ares only; the owner's ROM set predates them | A new ROM set and a timing page |
| A 768 KB translation buffer with 32,768 table entries hangs before the first frame | Seen once (Super Mario World seed build); about 1 MB more static memory than the default; not looked into | Find out whether it is memory or the table |
