# The Terrific Audio Driver as a test driver

A homebrew SNES sound driver with its source available
(https://github.com/undisbeliever/terrific-audio-driver, zlib licence).
Its sound-test ROM is a second, legally free driver for the interpreter
(docs/n64/SPC_DRIVER_HLE.md): it is not N-SPC, polls two timers and the ports,
and rewrites its own operands. Nothing of it is kept in this repository:
`build_rom.sh` fetches and builds it. Not yet run with the interpreter (it was
last used with the driver as C, since removed).

    tools/n64/spc_hle/tad/build_rom.sh WORK          # WORK/tad.sfc
    cd n64
    make ROM=WORK/tad.sfc COMPACT=1 \
      'EXTRA_CFLAGS=-DSNESRECOMP_APU_PORT_TRACE -DN64_INPUT_LIST={250,1},{400,0x400},{520,8},{580,8},{640,0x80},{660,1}'

`N64_INPUT_LIST` is scripted input for ares: {frame, buttons}, each held
3 frames (bit 0 B, 3 Start, 4-7 Up Down Left Right, 9 X, 10 L, 11 R).
In the sound test B plays the selected song, L/R a sound effect, Start
pauses, X stops sound effects, Left/Right change the selected number.

Host check against the SPC700: `../check.sh WORK/tad.sfc TRACE WORKDIR`, with
the `PW` lines of that run.
