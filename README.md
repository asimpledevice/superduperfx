# SuperDuperFX

SuperDuperFX turns Super Nintendo games into Nintendo 64 programs. It is a
static recompiler: the SNES game's 65816 code becomes C, compiled for the
N64's VR4300 CPU, with the rest of the SNES (PPU, SPC700, S-DSP, DMA and the
cartridge coprocessors) emulated on the N64's CPU, RSP and RDP.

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

- **Exact build** (`main`; on this branch, `HLEDRAFT=0`): every game's
  state matches an interpret-only reference build frame by frame. Latest
  times in ares (2026-12-04, plain builds, run + PPU + present, in play):
  Super Mario World 46 ms a frame, Joe & Mac 2 31 ms, Pitfall 32 to 42 ms.
  A full-speed NTSC frame is 16.7 ms.
- **Towards full speed** (the `hle-draft` branch, `HLEDRAFT=1`): game logic
  runs as one step a frame, sound-port traffic is handled as messages, and
  65816 routines are lifted to C at recompile time (`TIER1=1`). See
  [`docs/n64/HLE_DRAFT.md`](docs/n64/HLE_DRAFT.md) and
  [`docs/n64/TIER1_C.md`](docs/n64/TIER1_C.md).

The open work, by area, is in [`docs/n64/TODO.md`](docs/n64/TODO.md).

## How it works

- **Recompiler** (`recompiler/`, `recompiler-rs/`, `tools/`): analyzes a ROM
  and emits C for its code. Code it cannot place statically runs through an
  exact interpreter at run time.
- **Runtime** (`runner/src/`): the SNES hardware model the generated code runs
  against: memory map, PPU, APU, DMA, coprocessors (Super FX, SA-1, Cx4, DSP-1,
  S-DD1), and the interpreter.
- **N64 host** (`n64/`): boot, video, audio and input on libdragon; the RDP
  renderer; RSP microcode for the S-DSP (`rspdsp/`) and BG line building
  (`rspbg/`); the SPC700 translator; ROM paging and a native code cache.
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
make -C n64 ROM=<your .sfc>                 # any of the three games
make -C n64 ROM=<your .sfc> ROMPAGING=0     # the ROM whole in RAM (Super Mario World's fits)
```

This is how the three test games are built: their 65816 code runs through
the interpreter and the JIT, with no game configuration. The first build
also builds libdragon and the project's newlib (a few minutes; newlib's
source is downloaded once from sourceware.org).

With recompiled code, generate C from the ROM and the game's analysis
config (`bank*.cfg`, kept with the game's port, not in this repository),
then build with it:

```bash
python3 snesrecomp_cli.py generate --rom <your .sfc> --cfg-dir <game config> --out-dir <generated C>
make -C n64 GEN_DIR=<generated C> GEN_INC=<game config> ROM=<your .sfc>
```

The build options and their defaults are listed, with a comment each, in
[`n64/Makefile`](n64/Makefile); the design notes below explain them, and
[`docs/n64/BRINGUP_NOTES.md`](docs/n64/BRINGUP_NOTES.md) covers the
toolchain and the first options.

## Testing

```bash
tests/run_c_tests.sh
python3 -m pytest
```

The first runs the emulation core's C tests on your PC in seconds; the second
runs the recompiler's tests. `cargo test` in `recompiler-rs/` tests the native
analyzer. On this branch `run_c_tests.sh` also runs the 65816 lifter and the
Tier 1 optimizer and C back end against the interpreter. The test ROMs in `n64/rspdsp/test`, `n64/rspdsp/preptest`,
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
| [`CPU_REDESIGN.md`](docs/n64/CPU_REDESIGN.md) | the 65816 core, translator first; the steps since 2026-12-01 |
| [`PRETRANSLATE.md`](docs/n64/PRETRANSLATE.md) | translating during recompilation |
| [`PPU_DESIGN.md`](docs/n64/PPU_DESIGN.md) | the PPU on the RSP and RDP |
| [`RED_DESIGN.md`](docs/n64/RED_DESIGN.md) | the APU on the RSP and the CPU/RSP communication model |
| [`YELLOW_MIXER.md`](docs/n64/YELLOW_MIXER.md) | design (2026-12-14): the S-DSP on the RSP as a mixer of the N64's own shape, a voice and a buffer at a time; not built yet |
| [`DSP_FRONT_END.md`](docs/n64/DSP_FRONT_END.md) | the S-DSP front end on the CPU ("earless DSP"): what it costs, parked voices, and the plan for the rest |
| [`SPC_TRANSLATOR.md`](docs/n64/SPC_TRANSLATOR.md) | the SPC700 translator (`SPCDBT`) |
| [`SPC_DRIVER_HLE.md`](docs/n64/SPC_DRIVER_HLE.md), [`SPC_DRIVER_SURVEY.md`](docs/n64/SPC_DRIVER_SURVEY.md) | the sound driver as C (a trial); how games deliver it |
| [`SPC_LIFT_IR.md`](docs/n64/SPC_LIFT_IR.md) | design: the sound driver through Tier 1's IR and passes (not built) |
| [`HLE_DRAFT.md`](docs/n64/HLE_DRAFT.md) | the HLE draft: frame-step game logic, sound as messages |
| [`SOUND_PER_FRAME.md`](docs/n64/SOUND_PER_FRAME.md) | the HLE draft's sound design: the driver's ticks per frame, no SPC clock |
| [`TIER1_C.md`](docs/n64/TIER1_C.md) | Tier 1: 65816 lifted to C at recompile time |
| [`research/LIFTING_PRIOR_WORK.md`](docs/n64/research/LIFTING_PRIOR_WORK.md) | literature search (2026-12-14): prior work on lifting machine code to C, what applies here; the researchers' notes are in `research/notes/` |
| [`LIFTING_TRANSLATOR.md`](docs/n64/LIFTING_TRANSLATOR.md) | the lifting translator's design |
| [`CPU_REGISTERS.md`](docs/n64/CPU_REGISTERS.md) | 65816 registers and flags in translated code |
| [`CPU_INVENTORY.md`](docs/n64/CPU_INVENTORY.md) | every audio and video job the CPU does in the draft |
| [`COVERAGE_RECOVERY.md`](docs/n64/COVERAGE_RECOVERY.md) | recovering code at recompile time |
| [`ARES_TIMING.md`](docs/n64/ARES_TIMING.md) | how far ares's clock can be trusted |
| [`LESSONS.md`](docs/n64/LESSONS.md) | ideas from other N64 projects |

Recompiler and runtime contracts, in [`docs/`](docs/): how native code and
the interpreter combine ([`MULTI_TIER.md`](docs/MULTI_TIER.md)), what static
analysis can and cannot prove
([`ANALYZER_GAPS_INVENTORY.md`](docs/ANALYZER_GAPS_INVENTORY.md),
[`ABSTRACT_INTERPRETATION_GAPS.md`](docs/ABSTRACT_INTERPRETATION_GAPS.md)),
and the per-game hooks a port can declare
([`HLE_FUNC.md`](docs/HLE_FUNC.md), [`ENTRY_HOOK.md`](docs/ENTRY_HOOK.md),
[`IDLE_POLL.md`](docs/IDLE_POLL.md),
[`EXIT_WIDTH_CONTRACTS.md`](docs/EXIT_WIDTH_CONTRACTS.md),
[`HIROM_ALIASES.md`](docs/HIROM_ALIASES.md)). Coprocessor build choices are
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
