# The build options: an audit (2026-12-30)

Owner's question: which of the options in `n64/Makefile` should still be there?
Nothing here is removed yet but the sound driver's own (`SPCINT`, `SPCLEARN`,
`SPCHLE`, `SPCIR`, `SPCCOV`); the rest are questions in [TODO.md](TODO.md),
section 2.

How it was checked, at `db0df4b`: 43 settings flipped one at a time in an interpreter
build (`COMPACT=1`) and the machine code of 18 objects compared (not of all: the
backend's files, `n64_ppu_*`, are not among them); 16 combinations built whole
(Super Mario World); 12 run in ares against the state reference, one game each.

## 1. Broken: these do not work today

| Setting | What happens |
|---|---|
| `HLEDRAFT=1` | does not build on `main`; the draft lives on its branch. Only it turns on `JITXSH`, `JITCCONT`, `JITIND`, `JITBLEAN`, `JITSRUN` |
| `RSPDSP_PREP=1` | does not build with `RSPDSP_STREAM=1`, the default since 2026-12-04 |
| `CPUFPU=0` | does not build with the JIT or the interpreter build; with `JIT816=0` it stops at the check of reserved FPU registers |
| `ROMPAGING=0` | crashes at start for a 2 MB game (Joe & Mac 2 with `COMPACT=1`; Pitfall with `TIER1=0`): the ROM no longer fits whole. It is the default when neither Tier 1 nor `COMPACT=1` is on, so plain `TIER1=0` crashes |
| `PORTPOLL=0`, `APUBATCH=0`, `JITCHAIN=0`, `JITLINE=0`, `JITREG=0` | do not build with `COMPACT=1` |
| `RSPDSP=0`, `RSPDSP_STREAM=0` | build only with `SPCDRV=0` too, and `RSPDSP=0` only with `SPCDBT=0` as well; then exact |

Suggested: remove the first three with their code, `ROMPAGING` always 1.

## 2. No setting of the makefile reaches them

Macros that are 0 unless given by hand: `SNESRECOMP_SPC_IDLE_SKIP`,
`SNESRECOMP_DSP_NATIVE_MIX`, `SNESRECOMP_FE_BLOCK_COPY`, `SNESRECOMP_PARK_TO_IRQ`,
`SNESRECOMP_CPU_E_PACKED`, `SNESRECOMP_APU_FLUSH_AFTER_FRAME`, and for
coprocessors `SNESRECOMP_DSP1_HLE`, `SNESRECOMP_SA1_TIMER_NATIVE`,
`SNESRECOMP_SUPERFX_IDLE_NATIVE`. Suggested: remove, the coprocessors' when it is
sure that only LoROM games without them are to come.

The coverage explorer still records the sound CPU (`spc_cov.bin`, `spc_sites.txt`,
`spc_image_N.bin`; `spc_check.c`), which only the driver's lifter read. It goes with
the explorer, or before.

## 3. Tier 1 and the JIT

- **Tier 1's**: `TIER1`, `T1COV`, `T1COVSECS`, `T1COVCACHE`, `T1OPT`, `T1KEEP`,
  `T1OOL`, `T1OS`, `T1RUN`, `T1COLD`, `T1CACHE`, `T1UNIT`, `T1CWAIT`, `T1FAR`,
  `Z3CACHE`, `HOSTCC`.
- **The JIT's alone**: `JITBACK`, `JITXFER`, `JITCHASH`, `JITCSLOTS`, `JITDEAD`,
  `JITNZ`, `JITRING`, `JITDENSE`. Flipped, the interpreter build's code is the same to the
  byte. `JITKB` too, by its comment (not compared).
- **The JIT's by name, the interpreter's in fact**: `JITLINE`, `JITBT`,
  `JITMEMO`, `JITIOKEEP`, `JITREG`, `JITCHAIN`, `JIT816`, `INTERPREGS`. They change its code or
  it does not build without them, so they need another name, not removal.

All of it can go only once the interpreter is the default build. `COMPACT` is
still 0, "an experiment". Suggested: decide that first, with new numbers against
Tier 1 on the three games. If yes, the first two lists go with Tier 1's tools and the
Z3 copy, and the third becomes plain code.

## 4. Finished steps whose `0` is an old way

Each is exact and the default:
`BEAMSPARSE`, `PORTKEEP`, `PORTNOWALK`, `PORTPOLL`, `PORTRETRY`, `PORTAHEAD`,
`PORTQ`, `APUBATCH`, `APUFLUSH`, `DMABULK`, `SPCPORT`, `SPCIO`, `SPCRUN`, `FEDEFER`,
`FEPARK`, `FEVARS`, `C8LOOP`, `C8RAM`, `SCENE_RSP`, `RSPDSP_STREAM` (with `RSPDSP_BLOCKS`,
`RSPDSP_ECHO_IN_PLACE`), `RSPDSP_VM` (its 0 silences voices, a stopgap), `LAYOUT`.

The rule so far is that `0` stays as the reference of each default. The cost is
two ways through the same code at each, combinations nobody builds (section 1), and
text to read. Suggested: a reference for each **part**, not each step (section 5),
and these made plain code, a few at a time, each group checked on the three games.

## 5. Keep

- **References of a whole part**, each run for this audit and exact where compared:
  `SPCDRV=0` (the SPC700), `SPCDBT=0` (its interpreter), `RSPDSP=0` (the S-DSP in
  C), `SCENE=0 RSPBG=0 COMPOSE_RSP=0` (the picture from the CPU; game state only
  compared, no picture), `BLUE=0` (one stack). `RENDER=0` and `2` (the software
  picture, and the comparison) build; not run.
- **Checks and measuring**: `SPCPLAIN=2`, `SPCDBT_TEST`, `APUTIME`, `PROFILE*`,
  `STATUSLINE`, `PLACEMENT_STRICT`, `AUTOVARINIT`, `EXTRA_CFLAGS`.
- **A result that differs**: `FESKIP` (decided 2026-12-30: on; 0 is exact).
- **Sizes and files**: `STACKKB`, `PICBUFS`, `ROMPAGE_SLOTS`, `ICACHE_ORDER`,
  `ICACHE_POS`, `DCACHE_POS`.
- **Waiting for something**: `AUDIORATE=1` and `RSPDSP_PMOD_HLE=1` (to be listened
  to), `RSPDSP_VM_ECHO_SYNC=1` (to be compared on the console), `SAVE=1` (never run).
