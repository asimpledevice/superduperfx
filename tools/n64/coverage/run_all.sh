#!/bin/bash
# Run the coverage explorer on each ROM given, BUDGET seconds each.
# usage: run_all.sh BUDGET OUTROOT ROM...
set -e
B=$1; OUT=$2; shift 2
HERE=$(cd "$(dirname "$0")" && pwd)
for rom in "$@"; do
  g=$(basename "$rom"); g=${g%.*}
  mkdir -p "$OUT/r_$g"
  "$HERE/cov" "$rom" "$OUT/r_$g" "$B" > "$OUT/r_$g/stdout.txt" 2>&1
  echo "$g done $(date +%T)"
done
