# The build options

What `n64/Makefile` can be asked for, and why (owner decisions of 2026-12-30, after an
audit of all of them). Each option has a comment there with its default; asking for
one that is gone stops the build.

The rule: **a reference for each whole part, not for each step.** A step that is exact and
finished becomes plain code, and its old way goes. To check a new step, compare it
with the build before it, and with the part's reference below.

## References of a whole part

| Setting | What it puts back |
|---|---|
| `COMPACT=0 TIER1=0 JIT816=0` | the 65816 run by `interp816.c`, an instruction at a time |
| `COMPACT=0 TIER1=0` | the 65816's JIT |
| `COMPACT=0` | Tier 1, the lifted C; kept for reference ([TIER1_C.md](TIER1_C.md)). `TIER1=1` or `T1COV=DIR` mean it too |
| `SPCDRV=0` | the SPC700 (`spc.c`, an instruction at a time) in place of the sound driver's interpreter |
| `RSPDSP=0 SPCDRV=0` | the S-DSP in C, run in step on the CPU (the driver's interpreter needs the RSP's) |
| `SCENE=0 RSPBG=0 COMPOSE_RSP=0` | the picture's layers built by the CPU |
| `RENDER=0`, `RENDER=2` | the software picture; the RDP's compared with it |
| `BLUE=0` | everything on one stack |

`FESKIP=0` belongs with any comparison of Pitfall's sound RAM: `FESKIP=1` is the one
default that is not exact (decided 2026-12-30).

## The rest

- **Checks and measuring**: `SPCPLAIN=2` (each plain store of the sound driver asks
  all the same), `APUTIME`,
  `PROFILE*`, `STATUSLINE`, `PLACEMENT_STRICT`, `AUTOVARINIT`, `EXTRA_CFLAGS`.
- **Sizes and files**: `STACKKB`, `PICBUFS`, `ROMPAGE_SLOTS`, `ICACHE_ORDER`,
  `ICACHE_POS`, `DCACHE_POS`.
- **Waiting for something**: `AUDIORATE=1` and `RSPDSP_PMOD_HLE=1` (to be listened
  to), `RSPDSP_VM_ECHO_SYNC=1` (to be compared on the console), `SAVE=1` (never run).
- **Tier 1's**, kept with it: `T1COV`, `T1COVSECS`, `T1COVCACHE`, `T1OPT`, `T1KEEP`,
  `T1OOL`, `T1OS`, `T1RUN`, `T1COLD`, `T1CACHE`, `T1UNIT`, `T1CWAIT`, `T1FAR`,
  `Z3CACHE`, `HOSTCC`.
- **The JIT's alone**, kept with it: `JITBACK`, `JITXFER`, `JITCHASH`, `JITCSLOTS`,
  `JITDEAD`, `JITNZ`, `JITRING`, `JITDENSE`, `JITKB`. Flipped, the interpreter build's
  code is the same to the byte (`JITKB` by its comment, not compared).
- **The JIT's by name, the interpreter's too in fact**: `JITLINE`, `JITBT`,
  `JITMEMO`, `JITIOKEEP`, `JITREG`, `JITCHAIN`, `JIT816`, `INTERPREGS`. They change its
  code, or it does not build without them (`JITCHAIN=0`, `JITLINE=0`, `JITREG=0`), so they
  need another name some day, not removal.

## Gone (2026-12-31)

- `SPCDBT`, `SPCDBT_TEST`: the SPC700's translator ([SPC_TRANSLATOR.md](SPC_TRANSLATOR.md)).
  The last commit with it is `385aa17`.

## Gone (2026-12-30)

- **Did not work**: `HLEDRAFT` (the draft lives on its branch) with `JITXSH`,
  `JITCCONT`, `JITIND`, `JITBLEAN`, `JITSRUN`; `RSPDSP_PREP`; `CPUFPU` (always 1);
  `ROMPAGING` (always 1).
- **Finished steps, now plain code**: `BEAMSPARSE`, `PORTKEEP`, `PORTNOWALK`,
  `PORTPOLL`, `PORTRETRY`, `PORTAHEAD`, `PORTQ`, `APUBATCH`, `APUFLUSH`, `DMABULK`,
  `SPCPORT`, `SPCIO`, `SPCRUN`, `FEDEFER`, `FEPARK`, `FEVARS` (now part of `SPCDRV=1`),
  `C8LOOP`, `C8RAM`, `SCENE_RSP`, `RSPDSP_STREAM`, `RSPDSP_BLOCKS`,
  `RSPDSP_ECHO_IN_PLACE`, `RSPDSP_VM`, `LAYOUT`. Older notes give measurements by
  these names; "`X=1`" there is what every build does now.
- **Macros nothing set**: `SNESRECOMP_SPC_IDLE_SKIP`, `SNESRECOMP_DSP_NATIVE_MIX`,
  `SNESRECOMP_FE_BLOCK_COPY`, `SNESRECOMP_PARK_TO_IRQ`, `SNESRECOMP_CPU_E_PACKED`,
  `SNESRECOMP_APU_FLUSH_AFTER_FRAME`. The coprocessors' (`SNESRECOMP_DSP1_HLE`,
  `SNESRECOMP_SA1_TIMER_NATIVE`, `SNESRECOMP_SUPERFX_IDLE_NATIVE`) stay: host tests use them.

Some steps keep a macro though the option is gone, because a host test runs the old way as
its reference or a part's reference build needs it off: `SNESRECOMP_FE_DEFER`,
`SNESRECOMP_FE_PARK`, `SNESRECOMP_FE_VAR_PAGES`, `SNESRECOMP_DSP_STREAM` and those under
it, and the microcode's `RSPDSP_BLOCKS` and `RSPDSP_STREAM` (`n64/rspdsp/test` runs it
without).
