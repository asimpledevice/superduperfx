# N64 TODO

Open work, by area. Being rewritten on 2026-12-13 from a review of every
document; until then the old list, with its measurements, is
[WORKLOG_2026-11.md](WORKLOG_2026-11.md), and the steps since 2026-12-01 are in
[CPU_REDESIGN.md](CPU_REDESIGN.md).

## Desktop code (2026-12-13)

**Removed:** the units the N64 build never compiled under any option
(`mod_runtime.cpp`, `snes_text_xlate.cpp`, `data_pack.cpp`,
`content_pack.c`, `content_patch.c`, `snes/msu1.c`), their compiled-out
hooks (`SNESRECOMP_ENABLE_MODS`) and tests, the Windows PowerShell test
scripts (the tests only they ran now run in `tests/run_c_tests.sh`), the
desktop project scaffolder (`snesrecomp_cli.py build`), the desktop
benchmark tools, and the desktop-era notes. The N64 build links the same
functions at the same addresses and sizes as before (synthetic PPU test
ROM, default options).

**Still compiled into the N64 build, and possibly desktop-only.** Removing
any of these changes the N64 build's code, so each needs the three games
run against the reference (`MEASURING.md`) first. Most are discarded by the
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

