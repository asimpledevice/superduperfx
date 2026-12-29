#!/bin/bash
# Deliberate errors in the assembly that run.sh must find: plants.sh ROM cov.bin [N], JOBS (4) at a time.
H="$(cd "$(dirname "$0")" && pwd)"; T=$(mktemp -d "${TMPDIR:-/tmp}/plants.XXXXXX")
export CP_RAM=1 CP_FILL=1   # (their errors show only with them)
one() {
  out=$(OUT="$T/$1" MUTATE="$2" timeout "${LIMIT:-120}" "$H/run.sh" "$3" "$4" "$5" 2>&1); rc=$?
  f=$(printf '%s\n' "$out" | grep -o '[0-9]* failures' | sort -rn | head -1)   # (two parts, each with its count)
  if [ $rc = 124 ]; then echo "caught (did not end): $2"
  elif [ -n "$f" ] && [ "$f" != "0 failures" ]; then echo "caught ($f): $2"
  elif [ $rc -gt 128 ]; then echo "caught (crashed): $2"; else echo "MISSED (exit $rc): $2"; fi
}
i=0
while IFS= read -r m; do
  [ -n "$m" ] || continue
  i=$((i + 1)); while [ "$(jobs -rp | wc -l)" -ge "${JOBS:-4}" ]; do wait -n; done
  one $i "$m" "$1" "$2" "${3:-20000}" > "$T/$i.txt" &
done <<'P'
s/daddiu left, left, -6/daddiu left, left, -5/
s/blez  left, c8a_slow/bltz  left, c8a_slow/
s/daddiu left, left, 2 \* /daddiu left, left, 1 * /
s/andi  t1, t1, 0x100/andi  t1, t1, 0x200/
s/sltiu t1, a0, 0x2001 - /sltiu t1, a0, 0x2002 - /
s/srl   t2, t2, 15$/srl   t2, t2, 14/
s/srl   cy, t1, 8$/srl   cy, t1, 7/
s/addiu wrote, wrote, 2/addiu wrote, wrote, 1/
s/addiu n8, n8, -8/addiu n8, n8, 0/
s/addiu lxp, ip, -16/addiu lxp, ip, -8/
s/bnel  t0, seg, 1f/beql  t0, seg, 1f/
s/xori  t3, a0, 0x1fff/xori  t3, a0, 0x1ffe/
s/lw    cx, 24(a0)/lw    cx, 28(a0)/
s/mtc1  a2, hPB/nop/
s/if (f->left <= 0) return c8h_leave(f);/if (f->left < 0) return c8h_leave(f);/
s/if (f->ip->h == s_c8_hx\[CH_PRE\])/if (0)/
s/s_c8_ops\[i\].k = abs | /s_c8_ops[i].k = (abs ^ 1) | /
s/if (n0 < 8 /if (n0 < 9999 /
s/sll   t2, rX, 8/sll   t2, rX, 9/
s/sw    zero, 4(a2)/sw    t0, 4(a2)/
s/srlv  t2, t2, t0/move  t2, zero/
s/fetch = n \* /fetch = 2u * /
s/(v0 & 0xff00u) | (v & 0xffu)/(v \& 0xffu)/
s/(i % kC8Slow + 1u) \/ 2u/(i % kC8Slow + 2u) \/ 2u/
s/if (o == to) s_c8_left -= own;/if (o == to) s_c8_left -= op->clk;/
s/if (cr) { if (xf) m += CM_XLXC - CM_XLX; cyc++; }//
s/if (c.dk == 2) cyc++/if (0) cyc++/
s/return ((from ^ to) & 0xff0000u) || /return /
s/(w + c - 1u) \/ lap + 1u/(w + c - 1u) \/ lap + 2u/
s/(s_c8_left + c - 1) \/ lap/(s_c8_left + c - 1) \/ lap + 1/
s/lap = c + op\[1\].clk + 6u/lap = c + op[1].clk/
s/k \* (n + 1u);$/k * n;/
s/mask = c8_byte(bank | ((pc + 1u) \& 0xffffu)); if/mask = 0x80u; if/
s/on = !(v \& mask \& ~cmask) == (b == 0xf0u)/on = true/
s/> f->limit) return/> f->limit + 1u) return/
s/n = ((uint32_t)f->left + c - 1u) \/ c;/n = (uint32_t)f->left \/ c;/
s/uint32_t n = a + 1u, r = down/uint32_t n = a, r = down/
s/x &= im; y &= im; a = /a = /
s/r = down ? (y & pm) + 1u/r = down ? (y \& pm) + 2u/
s/down = opc == 0x44u/down = opc == 0x54u/
s/cpu_set_Y(y); cpu_set_DB(db);/cpu_set_Y(y);/
s/(cyclesPerOpcode\[opc\] - 5u) \* 6u/(cyclesPerOpcode[opc] - 5u) * 8u/
s/C8_EPOCH(done);/C8_EPOCH(1);/
s/by_port = (w + c - 1u) \/ lap + 1u/by_port = (w + c - 1u) \/ lap + 2u/
s/k = by_left < by_port ? (uint32_t)by_left : by_port/k = by_port/
s/f->n8 += 16u \* k;/f->n8 += 8u * k;/
s/(b >> 5 \& 1u) \&\& s_c8_left > (int64_t)(lap - c)/(b >> 5 \& 1u ^ 1u) \&\& s_c8_left > (int64_t)(lap - c)/
s/cpu_set_flag_C((reg \& m) >= v)/cpu_set_flag_C((reg \& m) > v)/
s/C8_SET_NZ(w ? v : v << 8);$/C8_SET_NZ(v);/
s/(w == 1 ? 1u : 3u) << (ad \& 3u) | (fetch + 6u \* w)/(w == 1 ? 1u : 3u) << (ad \& 3u) | (fetch + 6u)/
s/c8_reg(adr | (w ? C8_REG_WORD : 0), 0/c8_reg(adr, 0/
s/stop |= ram \&\& (x)/stop |= false \&\& (x)/
s/if (c8_ram_same(r, r->at + d))/if (true)/
s/return t + w > a \&\& t < a + 4u \* kC8List + 4u;/return t + w > a \&\& t < a + 4u;/
s/c8_wram(key) < 0x2000u/c8_wram(key) < 0x100u/
s/\*const e = C8_RAM + r->at + r->len;/*const e = C8_RAM + r->at + r->len - 1;/
s/(m != CM_S || c8_ram_near(key, v, w))/(m == CM_S \&\& c8_ram_near(key, v, w))/
s/if (k) k--;$/;/
s/else l->lo = 1; }/}/
s/(uint64_t)(k + 1u) \* l.lap/(uint64_t)k * l.lap/
s/l->lap += o\[1\]\.clk;/;/
s/C8_EPOCH(k \* l.n \* w)/C8_EPOCH(k * w)/
s/if (dir \&\& dir != d) return false;/;/
s/if (wo == ~0u || c8_wram(lo + run/if (wo == ~0u || false \&\& c8_wram(lo + run/
s/if (by != (test == 0xd0/if (false \&\& by != (test == 0xd0/
P
wait; cat "$T"/*.txt; ! grep -q MISSED "$T"/*.txt; bad=$?
rm -rf -- "${T:?}"; exit $bad
