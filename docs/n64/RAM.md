# Where the RAM goes

Measured 2026-12-31 on the default build (`6b9bfcd`) in ares with
`-DN64_MEM_REPORT` and, in a scratch build, a log of every allocation of 2 KB
or more. The three games were within 4 KB of each other: the SNES ROM is not in RAM,
so a game's size does not matter.

| | KB |
|---|---:|
| Expansion Pak RAM | 8,192 |
| Program image (code 743, constants and data 146, fixed buffers 1,949, the rest) | 2,852 |
| Allocated at start | 2,417 |
| **Free, at frame 299** | **2,904** |

So a little over a third is free, in one piece. Without the Expansion Pak (4,096 KB) about
1,200 KB would be missing; the Pak is required.

The table is from before the diagnostics below went the same day: the image is 2,790 KB
since, 62 less.

## What the big parts are

| Fixed buffers | KB |
|---|---:|
| Sound: the APU with its 64 KB of RAM, batches for the RSP, block records, output ring, ledger | 590 |
| The 65816 interpreter's decoded lists and their index | 528 |
| Picture: composed lines, palettes, frame description, raster journal, sprite records | 305 |
| SNES work RAM and PPU (with VRAM) | 200 |
| Two stacks of 64 | 128 |
| The interpreter bridge's scratch, four slots | 50 |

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

What limits the CPU is its caches (16 KB and 8 KB), not RAM: see the next section.

Not tried: **which RAM bank holds what.** RDRAM is made of 1 MB banks that each keep
one row open, and the usual advice for the N64 is to keep what the RDP
writes (the picture) and what it reads (the tiles) in different banks. The free 2.9 MB
gives the room to do it. ares does not time the RDP, so it can only be judged on the
console, by the `rdp` number. (From general knowledge of the N64, not checked here.)

## The data cache (2026-12-31)

**The data is pinned like the code.** Hot variables and tables have a fixed line each
(`n64/dcache_pos.txt`, packed by `profile/data_pack.py`; the small ones in
`data_order.ld`), found by the same search as the code's. Two differences: a table larger
than 8 KB covers every line whatever its place, and which part of it is read is up to the
game (its RAM, its sound RAM, its decoded code), so only small things can be kept apart.

Frames 900 to 960, `6b9bfcd`, ares (40 cycles a miss; the console 37, and 70 with a
line to write back):

| A frame | SMW | Joe & Mac 2 | Pitfall |
|---|---:|---:|---:|
| Loads and stores | 177,567 | 207,854 | 185,737 |
| Misses | 7,482 (4.2%) | 3,043 (1.5%) | 4,700 (2.5%) |
| Their time | 3.2 ms | 1.3 ms | 2.0 ms |
| Different 16-byte lines touched | 4,903 | 2,087 | 2,911 |
| Misses in a cache of 8 KB where nothing collides (fully associative, LRU) | 6,239 | 2,535 | 3,794 |
| So collisions cost, at most | 0.5 ms | 0.2 ms | 0.4 ms |

The cache holds 512 lines, and a frame touches four to ten times that. Two thirds of the misses
are as many as the different lines a frame reads or writes. **It is not thrashing; it is
reading a lot of different data once or twice.** No placement gets more than the last row (that
row is itself out of reach for a cache like the VR4300's); what is left is to touch less memory.

Largest, misses a frame (SMW / Joe & Mac 2 / Pitfall):

- the decoded lists (`s_c8_ops`): 1,751 / 170 / 481. SMW runs the most different code.
- the APU, mostly the sound CPU's 64 KB: 1,023 / 627 / 924.
- batches for the RSP (`s_slot`) and the ring of finished sound (`s_ring`): 622 / 566 / 452.
  Resampling on the RSP would take the CPU's reads of the ring away.
  The batches are written, not read: claiming their lines without fetching them first
  (`cache` op 0x0D, as the picture's rows do) could save up to 0.15, 0.13 and 0.08 ms.
  Not tried: a line claimed and not written whole would send old bytes to the RSP.
- the two stacks: 630 / 371 / 586.

## What could be given back

Done 2026-12-31: the desktop diagnostics (sampled addresses, opcode and page counters,
names for interpreter runs; the ring of resume addresses keeps 16 entries, not 1,024) and
the spare copy of sprite RAM, 62 KB together. Frame times the same (play: at most 0.05 ms
apart), state exact on the three games.

Nothing needs the rest today: the stacks (64 KB each against 5 used; the size is an owner
decision of 2026-12-18), and the planes and the software picture (938 KB), which go only
when no line needs them. Nothing large is left of Tier 1 or the JIT.
