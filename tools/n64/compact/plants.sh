#!/bin/bash
# Deliberate errors the compact interpreter's host test must find: plants.sh ROM cov.bin [N],
# JOBS (4) at a time.
H="$(cd "$(dirname "$0")" && pwd)"; T=$(mktemp -d "${TMPDIR:-/tmp}/plants.XXXXXX")
one() {
  out=$(OUT="$T/$1" MUTATE="$2" timeout "${LIMIT:-120}" "$H/run.sh" "$3" "$4" "$5" 2>&1); rc=$?
  f=$(printf '%s\n' "$out" | grep -o '[0-9]* failures' | head -1)
  if [ $rc = 124 ]; then echo "caught (did not end): $2"; elif [ $rc = 1 ] && [ -n "$f" ]; then echo "caught ($f): $2"; else echo "MISSED (exit $rc): $2"; fi
}
i=0
while IFS= read -r m; do
  [ -n "$m" ] || continue
  i=$((i + 1)); while [ "$(jobs -rp | wc -l)" -ge "${JOBS:-4}" ]; do wait -n; done
  one $i "$m" "$1" "$2" "${3:-40000}" > "$T/$i.txt" &
done <<'P'
s/^#define CROSS(r) .*/#define CROSS(r)/
s/if (!(((w_ & 0xffu) + y) & 0x100u)) left += 6;//
s/#define DUE() .*/#define DUE() (left < 0)/
s/if (o == to) s_c8_left -= own;/if (o == to) s_c8_left -= op->clk;/
s/^        n--;$//
s/before: ip--; left += ip->clk;/before: ip--;/
s/        left += CUR->clk;$//
s/        if (left <= 0) goto leave;$/        if (left < 0) goto leave;/
s/> C8_RET_LIMIT/> C8_RET_LIMIT + 1u/
s/if (cr) { if (xf) m += CM_XLXC - CM_XLX; cyc++; }//
s/#define C8_HASH(k) .*/#define C8_HASH(k) (((k) * 0x9E3779B1u) >> 16)\n#undef C8_EPOCH\n#define C8_EPOCH(n) ((void)0)/
s/if (DUE() || C8_FAST() != s_c8_memsel) {/if (DUE()) {/
s/ram\[s\] = (uint8_t)(r >> 16)/ram[s] = (uint8_t)(r >> 15)/
s/return ((from ^ to) & 0xff0000u) || /return /
s/OP16_LSR r = v >> 1; c = v & 1u/OP16_LSR r = v >> 1; c = v >> 1 \& 1u/
s/if (!xf \&\& 0)//;s/C8_SET_NZ(nz)/C8_SET_NZ(nz ? nz : 1u)/
s/if (c.dk == 2) cyc++/if (0) cyc++/
s/if (k & 0x10u) { x &= 0xffu; y &= 0xffu; }//
s/const uint32_t e = (cpu_D() + CUR->k) & 0xffffu; if (e + (W) > 0x2000u) goto gen1;/const uint32_t e = (cpu_D() + CUR->k) \& 0x1fffu;/
s/if (CUR != seg) lxp = ip - 2;//
s/if (((e) & 0x800000u) \&\& /if (0 \&\& /
P
wait; cat "$T"/*.txt; ! grep -q MISSED "$T"/*.txt; bad=$?
rm -rf -- "${T:?}"; exit $bad
