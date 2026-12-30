#!/bin/bash
# The interpreter's hand-over to the SPC700 and back, on the host, with a
# made-up driver (make_test.py): the port replies, which show its S-DSP writes
# too, each with its SPC cycle, must be those of the SPC700 running it alone.
#   run_test.sh [WORKDIR]      (a planted error must fail: PLANT=18, X not
#   given to the SPC700)
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
W="${1:-$(mktemp -d)}"; mkdir -p "$W"
python3 "$HERE/make_test.py" "$W"
bash "$HERE/../check.sh" "$W/test.sfc" "$W/test.trace" "$W" || exit 1
lost=$(awk '/the interpreter:/ { for (i = 1; i < NF; i++) if ($(i + 1) == "hand-overs") print $i }' "$W/i.err")
[ "$lost" -ge 20 ] || { echo "handed over $lost times only"; exit 1; }
echo "same with $lost hand-overs"
