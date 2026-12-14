#!/bin/bash
# Build the N64 host for one ROM in a copy of the tree, then run it in ares.
#   n64/profile/build_run.sh ROM OUTDIR "MAKE ARGS" "EXTRA_CFLAGS" XDISP SECONDS
# Writes OUTDIR/build.log, OUTDIR/game.z64, OUTDIR/game.map, OUTDIR/game.elf
# (for profile/symbolize.py) and the ares run
# (stdout.log, isviewer.log, screenshot) in OUTDIR. Example:
#   n64/profile/build_run.sh smw.sfc /tmp/r_on "HLEDRAFT=1 TIER1=1 T1COV=/tmp/cov/r_smw" \
#     "-DN64_STATE_HASH -DN64_STATE_HASH_PERIOD=1" 81 40
# The copy lets several builds run at once (BUILD_DIR= does not: it breaks the
# RSP objects). Give each run that is going at the same time its own XDISP.
# Env: ARES (the ares binary, as for ares_run.sh), JOBS (make -j, default 4).
set -u
ROM=$(realpath "$1"); OUT=$(mkdir -p "$2" && realpath "$2"); ARGS=$3; CF=$4; DISP=${5:-77}; SECS=${6:-40}
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd); TOP=$(cd "$HERE/../.." && pwd)
export N64_INST=${N64_INST:-/opt/libdragon}; export PATH=$N64_INST/bin:$PATH
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
(cd "$TOP" && tar --exclude=./.git --exclude=./n64/build -cf - . | tar -xf - -C "$W")
cd "$W/n64"
# shellcheck disable=SC2086
if ! make -j"${JOBS:-4}" $ARGS "EXTRA_CFLAGS=$CF" ROM="$ROM" > "$OUT/build.log" 2>&1; then
  echo "build failed: $OUT/build.log"; tail -5 "$OUT/build.log"; exit 1
fi
cp snesrecomp_interp.z64 "$OUT/game.z64"; cp build/snesrecomp_interp.map "$OUT/game.map"; cp build/snesrecomp_interp.elf "$OUT/game.elf"
XDISP=$DISP bash "$HERE/ares_run.sh" "$OUT/game.z64" "$OUT" "$SECS" > /dev/null 2>&1
echo "done: $OUT"
