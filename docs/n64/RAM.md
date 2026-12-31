# Where the RAM goes

Measured 2026-12-31 on the default build (`6b9bfcd`) in ares with
`-DN64_MEM_REPORT` and, in a scratch build, a log of every allocation of 2 KB
or more. The three games are within 4 KB of each other: the SNES ROM is not in RAM,
so a game's size does not matter.

| | KB |
|---|---:|
| Expansion Pak RAM | 8,192 |
| Program image (code 743, constants and data 146, fixed buffers 1,949, the rest) | 2,852 |
| Allocated at start | 2,417 |
| **Free, at frame 299** | **2,904** |

So a little over a third is free, in one piece. Without the Expansion Pak (4,096 KB) about
1,200 KB would be missing; the Pak is required.

## What the big parts are

| Fixed buffers | KB |
|---|---:|
| Sound: the APU with its 64 KB of RAM, batches for the RSP, block records, output ring, ledger | 590 |
| The 65816 interpreter's decoded lists and their index | 528 |
| Picture: composed lines, palettes, frame description, raster journal, sprite records | 305 |
| SNES work RAM and PPU (with VRAM) | 200 |
| Two stacks of 64 | 128 |
| The interpreter bridge's scratch, four slots | 50 |
| Diagnostics from the desktop days (`s_pc_buckets`, `s_pc24`, `g_resume_ring`, `s_interp_scope_names`) | 57 |

| Allocated | KB |
|---|---:|
| 12 plane buffers, for lines the scene does not draw (mode 7, mosaic, composed, ...) | 714 |
| Three picture buffers | 450 |
| Decoded tiles, 2bpp and 4bpp, and the VRAM they were made from | 448 |
| The software PPU's picture, for the few lines it still draws | 224 |
| ROM pages: 24 slots of 8 | 192 |
| VRAM snapshot, frame, job lists | 222 |
| libdragon's queues and small things | some 165 |

The stacks were at most 5 KB deep each (to frame 1,799 in Pitfall; a lower
bound).

## Would more RAM make anything faster?

Tried, or measured:

- **The whole ROM in RAM instead of paged: no.** A scratch build that loads it all
  at start: play 17.49 -> 17.50 ms (SMW), 16.65 -> 16.65 (Joe & Mac 2), 16.84 -> 16.80
  (Pitfall; its loading 53.12 -> 52.75). Pages are hardly ever fetched: 50 by frame 1,200
  in SMW, 75 by 1,800 in Joe & Mac 2, 79 by 1,200 in Pitfall. Paging also takes any size of ROM.
- **More room for the decoded lists: not now.** 32,768 entries; after 1,200 frames SMW
  used 15,359, Joe & Mac 2 4,153 and Pitfall 6,360. They were emptied 1 to 3 times, all
  before frame 300. SMW's still grew, by some 2,000 in 300 frames, so a long session may
  fill them; then they are emptied and made again, a one-time cost not measured. If that
  ever shows, twice the entries would take about 400 KB.

What limits the CPU is its caches (16 KB and 8 KB), not RAM: a table that saves work
only pays if what it reads stays in the data cache.

Not tried: **which RAM bank holds what.** RDRAM is made of 1 MB banks that each keep
one row open, and the usual advice for the N64 is to keep what the RDP
writes (the picture) and what it reads (the tiles) in different banks. The free 2.9 MB
gives the room to do it. ares does not time the RDP, so it can only be judged on the
console, by the `rdp` number. (From general knowledge of the N64, not checked here.)

## What could be given back

Nothing needs it today. In order of ease: the diagnostics (57 KB), the
stacks (64 KB each against 5 used; the size is an owner decision of 2026-12-18), the PPU
core's spare copy of sprite RAM (`s_spr_copy_pool`, 9 KB, unused with the tracked PPU).
The large ones, the planes and the software picture (938 KB together), go only when no
line needs them.
