#!/bin/bash
# Builds the Terrific Audio Driver's sound-test ROM and a driver description
# for spc2c.py from its source (zlib licence; nothing of it is kept in this
# repository). Needs git, cargo, cc65 (ca65, ld65), python3.
#   build_rom.sh WORKDIR     -> WORKDIR/tad.sfc, WORKDIR/tad.json
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
W="$1"; [ -n "$W" ] || { echo "build_rom.sh WORKDIR"; exit 1; }
mkdir -p "$W"; W="$(cd "$W" && pwd)"
REV=2e453503ad0e16cec9af3ba23cd7a43eee23f61e      # the revision this was last checked with
if [ ! -d "$W/terrific-audio-driver" ]; then
  git clone -q https://github.com/undisbeliever/terrific-audio-driver "$W/terrific-audio-driver"
  git -C "$W/terrific-audio-driver" checkout -q $REV
fi
T="$W/terrific-audio-driver"
(cd "$T" && cargo build -q --release -p tad-compiler)
(cd "$T/audio-driver" && make -s)                               # audio-driver.bin, audio-driver.mlb
(cd "$T/audio-driver/ca65-api/tests/sound-test" && make -s)     # the ROM: a menu of songs and sound effects
cp "$T/audio-driver/ca65-api/tests/sound-test/ca65-sound-test.sfc" "$W/tad.sfc"
python3 "$HERE/tad_desc.py" "$T/audio-driver/audio-driver.bin" "$T/audio-driver/audio-driver.mlb" > "$W/tad.json"
echo "$W/tad.sfc $W/tad.json"
