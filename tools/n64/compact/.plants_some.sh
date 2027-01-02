#!/bin/bash
# Deliberate errors in the assembly that run.sh must find: plants.sh ROM [N], JOBS (4) at a time.
H="$(cd "$(dirname "$0")" && pwd)"; T=$(mktemp -d "${TMPDIR:-/tmp}/plants.XXXXXX")
one() {
  out=$(OUT="$T/$1" MUTATE="$2" timeout "${LIMIT:-120}" "$H/run.sh" "$3" "$4" 2>&1); rc=$?
  f=$(printf '%s\n' "$out" | grep -o '[0-9]* failures' | sort -rn | head -1)   # (two parts, each with its count)
  if [ $rc = 124 ]; then echo "caught (did not end): $2"
  elif [ -n "$f" ] && [ "$f" != "0 failures" ]; then echo "caught ($f): $2"
  elif [ $rc -gt 128 ]; then echo "caught (crashed): $2"; else echo "MISSED (exit $rc): $2"; fi
}
i=0
while IFS= read -r m; do
  [ -n "$m" ] || continue
  i=$((i + 1)); while [ "$(jobs -rp | wc -l)" -ge "${JOBS:-4}" ]; do wait -n; done
  one $i "$m" "$1" "${2:-20000}" > "$T/$i.txt" &
done <<'P'
s/sw    zero, %lo(s_lean_back + 4)/sw    t0, %lo(s_lean_back + 4)/
s/dsrlv t2, t2, t0/move  t2, zero/
s/dsrlv t2, t2, t0/srlv  t2, t2, t0/
s/and   t2, t2, a2//
s/srl   t1, t0, 6$/srl   t1, t0, 5/
P
wait; cat "$T"/*.txt; ! grep -q MISSED "$T"/*.txt; bad=$?
rm -rf -- "${T:?}"; exit $bad
