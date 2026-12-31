# SuperDuperFX

SuperDuperFX turns Super Nintendo games into Nintendo 64 programs. The
build packs the SNES ROM with a runtime made for the N64: the game's 65816
code is run by a small interpreter in VR4300 assembly that fits in the
instruction cache, and the rest of the SNES (PPU, SPC700, S-DSP, DMA) is
emulated on the N64's CPU, RSP and RDP. It began as a static recompiler; that
build (Tier 1: the game's code turned into C) is still here for reference, as
`COMPACT=0`.

It is a fork of [SNESRecomp](https://github.com/RetroPortingToolKit/snesrecomp)
that targets only the N64 (Expansion Pak required). Everything here builds an
N64 ROM, or is a tool run on a developer's machine to make one.

No ROMs or game data are included: you supply your own dump, and nothing
made from it (generated C, coverage output, screenshots) is ever committed.

## Status

In development. The test games are Super Mario World, Joe & Mac 2 and
Pitfall: The Mayan Adventure. Builds are checked in the
[ares](https://github.com/ares-emulator/ares) emulator and on real hardware
(EverDrive 64).

- **Exact build** (`main`; the default build): the emulated timing is kept,
  and every game's state is checked frame by frame against a reference
  build (one accepted difference: a byte of Pitfall's sound RAM). No test
  game runs at full speed yet: a full-speed NTSC frame is 16.7 ms.
- **The HLE draft** (the `hle-draft` branch, `HLEDRAFT=1`; kept for
  reference, not developed further): game logic runs as one step a frame and
  sound-port traffic is handled as messages, without the emulated timing.
  Its notes are in `docs/n64/HLE_DRAFT.md` on that branch. What it taught
  that stays exact came to `main` in December ([`BACKPORT.md`](docs/n64/BACKPORT.md)).

Average frame times in play, 2026-12-30, in ares with its
console-calibrated clock (ares does not time the RDP):

| | CPU emulation | Drawing | Display | Whole frame |
|---|---:|---:|---:|---:|
| Super Mario World | 13.9 ms | 4.6 | 1.9 | **20.4 ms** |
| Joe & Mac 2 | 10.1 ms | 4.5 | 3.2 | **17.8 ms** |
| Pitfall | 14.9 ms | 4.1 | 1.7 | **20.7 ms** |

Pitfall's without its loading (65.6 ms, measured earlier that day). Its waterfall scene
takes 25.4 ms, down from 93.2, now that the RDP blends it
([`PPU_DESIGN.md`](docs/n64/PPU_DESIGN.md), "One background at 50%").

On the console, only Super Mario World has been run with the interpreter: 25.8 ms
a frame (38.7 frames a second) on the owner's EverDrive on 2026-12-29, against
22.0 for the same ROM in ares. What was built on 2026-12-30 (the sound driver's
interpreter as the default) has not been on the console yet, nor listened to.

CPU emulation by part (the game's code, sound, the rest), as of 2026-12-29, is in
[`CODE_SIZE.md`](docs/n64/CODE_SIZE.md), section 4 ("The run stage again:
an audit").

What changed most in December 2026:

- **The game's code interpreted** (the default since 2026-12-30): a compact
  interpreter in assembly ([`CODE_SIZE.md`](docs/n64/CODE_SIZE.md), section 4).
  The recompiled code was fast by itself, but so large that the 16 KB
  instruction cache kept missing. Against it, same source and frames, the
  whole frame in play went from 31.0 to 21.9 ms in Super Mario World, 23.9 to
  21.7 in Joe & Mac 2 and 26.8 to 20.5 in Pitfall.
- **65816 routines as C** (Tier 1, the default before it; `COMPACT=0`): the
  build finds the game's code itself, lifts it to C and loads it through a code
  cache ([`TIER1_C.md`](docs/n64/TIER1_C.md)).
- **The sound driver interpreted** by a small interpreter in assembly, with
  cycle counting ([`CODE_SIZE.md`](docs/n64/CODE_SIZE.md), section 4). It runs
  any driver, its main loop and variables found as the game runs, so the
  default build needs no explorer. The SPC700 emulator stays
  for the boot, a driver's start-up and long transfers. Before it the driver was
  converted to C; that is gone
  ([`SPC_DRIVER_HLE.md`](docs/n64/SPC_DRIVER_HLE.md)).
- **A cheaper S-DSP front end**: it runs late, silent voices are parked, and
  the driver's stores to its own variables are plain memory writes while
  nothing can read them ([`DSP_FRONT_END.md`](docs/n64/DSP_FRONT_END.md)).
- **A code layout made by each build**, which keeps the runtime's hot
  functions at fixed places in the instruction cache.
- **Three picture buffers**: the CPU waits less for the RDP. On the console
  Super Mario World went from 31.3 to 38.7 frames a second.
- **Fewer build options**: finished steps are plain code, and one reference build
  is kept for each part ([`BUILD_OPTIONS.md`](docs/n64/BUILD_OPTIONS.md)).

The open work, by area, is in [`docs/n64/TODO.md`](docs/n64/TODO.md).

## How it works

- **The interpreter** (`runner/src/snes/compact816.inc`, `compact816_core.S`):
  runs the game's code on the console, each instruction decoded once into an
  entry of 8 bytes and kept.
- **Tier 1** (`tools/n64/`; only with `COMPACT=0`): for a plain LoROM game, an explorer runs the ROM
  on your PC to find its 65816 code, which is lifted to C. What was not found, or
  cannot be lifted, is translated on the console (the JIT) or interpreted.
  Other cartridges (HiROM, SA-1, Super FX and so on) run only through the JIT
  and the interpreter.
- **Runtime** (`runner/src/`): the SNES hardware model the game's code runs
  against: memory map, PPU, APU, DMA, coprocessors (Super FX, SA-1, Cx4, DSP-1,
  S-DD1), and the interpreter.
- **N64 host** (`n64/`): boot, video, audio and input on libdragon; the RDP
  renderer; RSP microcode for the S-DSP (`rspdsp/`) and BG line building
  (`rspbg/`); the SPC700 translator; ROM paging; Tier 1's code cache.
- **libdragon** (`third_party/libdragon/`): SuperDuperFX's own copy of the N64
  library, built by the N64 Makefiles.

## Building

You need the `mips64-elf` GCC toolchain (libdragon's toolchain package), a
host C compiler and Python 3. Point `N64_INST` at the toolchain:

```bash
export N64_INST=/opt/libdragon
```

Build the N64 ROM for a game from its ROM alone (from the repository root):

```bash
make -C n64 ROM=<your .sfc>
```

This is how the three test games are built, with no game configuration. Only
LoROM games are aimed at for now. The first build also builds libdragon and the project's newlib (a few minutes; newlib's
source is downloaded once from sourceware.org).

`COMPACT=0` builds with Tier 1 instead, for reference. For a plain LoROM game
its first build looks for the game's code for 15 minutes (`T1COVSECS=900`)
and keeps what it found in `~/.cache/superduperfx/coverage`, outside the
repository, for later builds.

SNESRecomp's own recompiler (a ROM plus hand-written `bank*.cfg` files in, C
out; `GEN_DIR`, `CODECACHE`) was removed on 2026-12-27, since Tier 1 needs no
configuration and replaced it. The last commit that has it is `983fdf7`.

The build options and their defaults are listed, with a comment each, in
[`n64/Makefile`](n64/Makefile); the design notes below explain them, and
[`docs/n64/BRINGUP_NOTES.md`](docs/n64/BRINGUP_NOTES.md) covers the
toolchain and the first options.

### Starting on a new machine or in a new session

1. **Get the ROMs from the owner** and keep them outside the repository. The
   first 16 digits of their SHA-1, which name their code records, are
   `6b47bb75d16514b6` (Super Mario World), `14d4911403854bf0` (Joe & Mac 2)
   and `b8e36f4afdfc0040` (Pitfall), all USA versions.
2. **For Tier 1 builds (`COMPACT=0`) only:** if the owner also gives you the
   saved code records (`superduperfx-coverage.tar.gz`), unpack them into the build's cache, and
   the 15-minute search is skipped:

   ```bash
   mkdir -p ~/.cache/superduperfx
   tar -C ~/.cache/superduperfx -xzf superduperfx-coverage.tar.gz
   ```

   A full build then takes about 2 to 8 minutes on four cores.
   Without them, the first build of each game makes its own. Two searches
   seldom find exactly the same code, so compare timings only between builds
   made from the same record. The records are made from the ROMs: never
   commit them.
3. **Check that ares starts.** It is built for the CPU it was compiled on; if
   it stops with "illegal instruction", rebuild it as in
   [`TESTING.md`](docs/n64/TESTING.md), section 1.
4. **Keep build output, logs and traces outside the repository.** Most of
   them are made from the ROMs.
5. **Work on a branch of your own** when another session is also changing the
   code, and move `main` only when the owner says so.

When measuring, compare the same frames of both runs, on all three games.
Moving code in the instruction cache alone can change a frame by about 1 ms,
so a small difference is not yet a result
([`MEASURING.md`](docs/n64/MEASURING.md)).

## Testing

```bash
tests/run_c_tests.sh
python3 -m pytest
```

The first runs the emulation core's C tests on your PC in seconds; the second
runs the tools' and contract tests. The test ROMs in `n64/rspdsp/test`,
`n64/rspbg/test` and `n64/hwtest` check the RSP microcode and CPU/RSP
signalling in ares or on hardware.

Speed and exactness are measured on the N64 (ares, and hardware for hardware
questions), never on a PC. [`docs/n64/TESTING.md`](docs/n64/TESTING.md) is
the how-to: getting and patching ares, building, running a ROM headless,
comparing state hashes and frame times. [`docs/n64/MEASURING.md`](docs/n64/MEASURING.md)
is the method: what counts as exact, how speed is compared, how a change is
decided.

## Documents

Start with [`AGENTS.md`](AGENTS.md) (project direction, branches, rules),
[`docs/n64/TODO.md`](docs/n64/TODO.md) (open work; section 2 lists what
waits on the owner) and [`docs/n64/TESTING.md`](docs/n64/TESTING.md).

N64 design and measurement, in [`docs/n64/`](docs/n64/):

| Document | Contents |
|---|---|
| [`TESTING.md`](docs/n64/TESTING.md) | ares setup and every check, step by step |
| [`MEASURING.md`](docs/n64/MEASURING.md) | how speed and exactness are measured |
| [`BRINGUP_NOTES.md`](docs/n64/BRINGUP_NOTES.md) | bring-up to 2026-11-25: toolchain, the first build options, the measurements behind them |
| [`WORKLOG_2026-11.md`](docs/n64/WORKLOG_2026-11.md) | the old TODO: measurements and decisions, 2026-11-13 to 12-01 |
| [`HARDWARE_MAP.md`](docs/n64/HARDWARE_MAP.md) | SNES hardware to N64 hardware, feature by feature |
| [`CPU_REDESIGN.md`](docs/n64/CPU_REDESIGN.md) | the 65816 core as a translator (the JIT, now `COMPACT=0 TIER1=0`); the steps from 2026-12-01 |
| [`TIER1_C.md`](docs/n64/TIER1_C.md) | 65816 routines as C (Tier 1, `COMPACT=0`; for reference), the code cache, and their numbers on `main` |
| [`CODE_SIZE.md`](docs/n64/CODE_SIZE.md) | what the instruction cache costs in play; ideas for smaller code and cheaper time-keeping; the compact interpreter, which runs the game's code |
| [`COVERAGE_RECOVERY.md`](docs/n64/COVERAGE_RECOVERY.md) | how the build finds a game's code: the coverage explorer |
| [`PRETRANSLATE.md`](docs/n64/PRETRANSLATE.md) | translating during recompilation |
| [`PPU_DESIGN.md`](docs/n64/PPU_DESIGN.md) | the PPU on the RSP and RDP |
| [`RED_DESIGN.md`](docs/n64/RED_DESIGN.md) | the APU on the RSP and the CPU/RSP communication model |
| [`DSP_FRONT_END.md`](docs/n64/DSP_FRONT_END.md) | the S-DSP front end on the CPU ("earless DSP"): what it costs, running late, parked voices, plain stores |
| [`BUILD_OPTIONS.md`](docs/n64/BUILD_OPTIONS.md) | the build options: the reference of each part, what else there is, what is gone |
| [`BACKPORT.md`](docs/n64/BACKPORT.md) | what came from `hle-draft` to `main` (2026-12-16), with its numbers |
| [`SPC_TRANSLATOR.md`](docs/n64/SPC_TRANSLATOR.md) | the SPC700 translator (removed 2026-12-31; history) |
| [`SPC_DRIVER_HLE.md`](docs/n64/SPC_DRIVER_HLE.md), [`SPC_DRIVER_SURVEY.md`](docs/n64/SPC_DRIVER_SURVEY.md) | the host the sound driver's interpreter runs in, and what the driver as C showed; how games deliver their driver |
| [`ARES_TIMING.md`](docs/n64/ARES_TIMING.md) | how far ares's clock can be trusted |
| [`LESSONS.md`](docs/n64/LESSONS.md) | ideas from other N64 projects |

Runtime contracts, in [`docs/`](docs/): who owns the beam and what the frame
driver does ([`FRAME_MODEL_HOSTS.md`](docs/FRAME_MODEL_HOSTS.md)) and
declared idle waits ([`IDLE_POLL.md`](docs/IDLE_POLL.md)). Coprocessor build choices are
in [`DSP1_IMPLEMENTATIONS.md`](docs/DSP1_IMPLEMENTATIONS.md),
[`SA1_TIMER_IMPLEMENTATIONS.md`](docs/SA1_TIMER_IMPLEMENTATIONS.md) and
[`SUPERFX_IDLE_IMPLEMENTATIONS.md`](docs/SUPERFX_IDLE_IMPLEMENTATIONS.md).
[`CONTRIBUTING.md`](CONTRIBUTING.md) covers contribution licensing.

## Acknowledgements

SNESRecomp did not start from scratch. Its runtime and tooling stand on prior
reverse-engineering and emulation work:

- **[snesrev](https://github.com/snesrev)** (`snesrev/zelda3`,
  `snesrev/smw`) — the C runner and surrounding ecosystem were heavily based
  on the snesrev reverse-engineered ports. The model of recompiling or porting
  CPU code to C, modeling the surrounding silicon, and validating against a
  reference emulator comes from that work. Runtime utilities, ROM verification,
  function-boundary conventions, and the default input layout were also
  adapted from it.
- The C SNES hardware core under
  [`runner/src/snes/`](runner/src/snes/) derives from
  **[LakeSnes](https://github.com/elzo-d/LakeSnes)** by elzo-d, as vendored by
  snesrev, with individual algorithms credited inline to **snes9x**.
- **[IsoFrieze/SMWDisX](https://github.com/IsoFrieze/SMWDisX)** — the Super
  Mario World disassembly used as the symbol and RAM-map basis and as a
  conformance reference. SMWDisX in turn credits mikeyk's original 2013
  disassembly and loveemu's SPC700 work.
- **[libdragon](https://github.com/DragonMinded/libdragon)** — the open-source
  N64 development library, which SuperDuperFX carries as its own copy in
  [`third_party/libdragon`](third_party/libdragon/).
- **[ares](https://github.com/ares-emulator/ares)** — the coprocessor cores
  credited in [`THIRD_PARTY_ATTRIBUTION.md`](THIRD_PARTY_ATTRIBUTION.md), and
  the N64 emulator used to test every build.

## License

For this project's code covered by the [PolyForm Noncommercial License](LICENSE),
[PERMISSIONS.md](PERMISSIONS.md) grants standing permission for voluntary
donations, sponsorships, and advertising revenue, including support for broader
development initiatives. Payment must not buy access to the software, games
built with it, or their updates, features, or game content, including early access.

Matthew Stanley has authority from the relevant copyright holders to grant
these permissions for the project's PolyForm-covered code. Third-party
components and code explicitly licensed under other terms retain those terms.

SNESRecomp's original code is licensed under the
[PolyForm Noncommercial License 1.0.0](LICENSE). Copyright © 2026 Matthew
Stanley; commercial licensing inquiries go to him at <https://1379.tech>.
Third-party components retain their own licenses as documented in
[Acknowledgements](#acknowledgements) and
[`THIRD_PARTY_ATTRIBUTION.md`](THIRD_PARTY_ATTRIBUTION.md).

**If you distribute a build:** the runner statically links code whose licenses
require the notice to travel with binaries — snesrev's zelda3/smw ports and
LakeSnes (MIT) and the ares-derived coprocessor cores (ISC). Ship
[`THIRD_PARTY_ATTRIBUTION.md`](THIRD_PARTY_ATTRIBUTION.md) with any package
that contains the runner; it carries every required notice text.
