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
s/daddiu left, left, -6/daddiu left, left, -5/
s/blez  left, c8a_slow/bltz  left, c8a_slow/
s/daddiu left, left, 2 \* /daddiu left, left, 1 * /
s/andi  t1, t1, 0x100/andi  t1, t1, 0x200/
s/sltiu t1, a0, 0x2001 - /sltiu t1, a0, 0x2002 - /
s/srl   t2, t2, 15$/srl   t2, t2, 14/
s/srl   cy, t1, 8$/srl   cy, t1, 7/
s/addiu wrote, wrote, 2/addiu wrote, wrote, 1/
s/addiu n4, n4, -4/addiu n4, n4, 0/
s/addiu lxp, ip, -8/addiu lxp, ip, -4/
s/bnel  t0, seg, 1f/beql  t0, seg, 1f/
s/xori  t3, a0, 0x1fff/xori  t3, a0, 0x1ffe/
s/lw    cx, 24(a0)/lw    cx, 28(a0)/
s/mtc1  a2, hPB/nop/
s/if (f->left <= 0) return c8h_leave(f);/if (f->left < 0) return c8h_leave(f);/
s/if (f->ip->h == s_c8_hx\[CH_PRE\])/if (0)/
s/s_c8_ops\[i\].k = (uint16_t)abs;/s_c8_ops[i].k = (uint16_t)(abs ^ 1);/
s/if (n0 < 11 /if (n0 < 9999 /
s/sll   t2, rX, 8/sll   t2, rX, 9/
s/sw    zero, %lo(s_lean_back + 4)/sw    t0, %lo(s_lean_back + 4)/
s/dsrlv t2, t2, t0/move  t2, zero/
s/dsrlv t2, t2, t0/srlv  t2, t2, t0/
s/srl   t1, t0, 6$/srl   t1, t0, 5/
s/fetch = n \* /fetch = 2u * /
s/(v0 & 0xff00u) | (v & 0xffu)/(v \& 0xffu)/
s/s_c8_key\[i\] != k; i++) if (!--n) return 0;/s_c8_key[i] != k; i++) if (!--n) return 0; i++;/
s/if (o == to) s_c8_left -= own;/if (o == to) s_c8_left -= op->clk;/
s/if (cr) { if (xf) m += CM_XLXC - CM_XLX; cyc++; }//
s/if (c.dk == 2) cyc++/if (0) cyc++/
s/return ((from ^ to) & 0xff0000u) || /return /
s/(w + c - 1u) \/ lap + 1u/(w + c - 1u) \/ lap + 2u/
s/(s_c8_left + c - 1) \/ lap/(s_c8_left + c - 1) \/ lap + 1/
s/lap = c + CLK(op + 1) + 6u/lap = c + CLK(op + 1)/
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
s/ \* 3u + 2u \* 8u + 6u, c8_byte/ * 3u + 1u * 8u + 6u, c8_byte/
s/f->left -= C8_SPEED(a0) + C8_SPEED(a1);/f->left -= 2u * C8_SPEED(a0) - 2u;/
s/ret = from + 2u, key/ret = from + 3u, key/
s/^    C8_EPOCH(2);$/    C8_EPOCH(1);/
s/if (s - 2u >= 0x1ffeu ||/if (/
s/ || opc == 0xabu || opc == 0xfcu ||/ || opc == 0xabu ||/
s/k = by_left < by_port ? by_left : by_port/k = by_port/
s/lap = c + CLK(op + 2) + 6u/lap = c + CLK(op + 2)/
s/(b >> 5 \& 1u) \&\& s_c8_left > (int64_t)(lap - c)/(b >> 5 \& 1u ^ 1u) \&\& s_c8_left > (int64_t)(lap - c)/
s/cpu_set_flag_C((reg \& m) >= v)/cpu_set_flag_C((reg \& m) > v)/
s/C8_SET_NZ(w ? v : v << 8);$/C8_SET_NZ(v);/
s/(w == 1 ? 1u : 3u) << (ad \& 3u) | (fetch + 6u \* w)/(w == 1 ? 1u : 3u) << (ad \& 3u) | (fetch + 6u)/
s/C8_PORT_RD(adr | (w ? C8_REG_WORD : 0)/C8_PORT_RD(adr/
s/stop |= ram \&\& (x)/stop |= false \&\& (x)/
s/if (c8_ram_same(r, r->at + d))/if (true)/
s/return t + w > a \&\& t < a + 4u \* kC8List + 4u;/return t + w > a \&\& t < a + 4u;/
s/c8_wram(key) < 0x2000u/c8_wram(key) < 0x100u/
s/\*const e = C8_RAM + r->at + r->len;/*const e = C8_RAM + r->at + r->len - 1;/
s/(fix == ~0u || c8_ram_near(key, fix, w))/(fix != ~0u \&\& c8_ram_near(key, fix, w))/
s/C8_PORT_WR(adr, v, n \* /C8_PORT_WR(adr, v, 2u * /
s/const uint32_t v = r == C8_R_A ? cpu_A() : r == C8_R_X ? cpu_X()/const uint32_t v = r == C8_R_A ? cpu_A() : r == C8_R_X ? cpu_Y()/
s/fetch + 8u + 12u, 0)/fetch + 8u + 6u, 0)/
s/(~v >> 1 & 1u))/(v >> 1 \& 1u))/
s/if (v & 0x10u) { cpu_set_X/if (0) { cpu_set_X/
s/s_c8_left -= 6;   /s_c8_left -= 0;   /
s/opc == 0x7c ? 6u : 0u), c8_byte/0u), c8_byte/
s/cpu_set_flag_V(hi >> 14/cpu_set_flag_V(hi >> 13/
s/cpu_set_flag_C(x >= v)/cpu_set_flag_C(x > v)/
s/2u : 1u) > 0x6000u) return c8h_gen/2u : 1u) > 0xff00u) return c8h_gen/
s/ || opc == 0x28u || opc == 0x6cu/ || opc == 0x6cu/
s/if (opc != 0xdcu) to |= bank;//
s/k & C8_REG_Y ? cpu_Y() : cpu_X()/cpu_X()/
s/ \&\& a != 0x2133u \&\& z != 0x2133u//
s/z < 0x4207u/z < 0x4210u/
s/C8_FETCH(key, k & C8_REG_LONG ? 4u : 3u), key/C8_FETCH(key, 3u), key/
s/define C8_FETCH(key, n) ((n) \* (((key) & 0x808000u) == 0x808000u/define C8_FETCH(key, n) ((n) * (((key) \& 0x808000u) == 0/
s/return (uint8_t \*)&ch->aAdr + 1;/return (uint8_t *)\&ch->aAdr;/
s/case 0x6: case 0x15: return &ch->size;/case 0x15: case 0x6: return \&ch->aAdr;/
s/(w ? 12u : 6u);$/6u;/
s/clk += s_c8_clk\[i + 2u\];/clk += 0;/
s/s_c8_clk\[j\] += clk;/s_c8_clk[j] += 0;/
s/if (!s_c8_clk\[j\] || c8_ends(c8_byte(s_c8_key\[j\] & 0xffffffu))) break;/if (!s_c8_clk[j]) break;/
s/OPSH STX, rX/OPSH STX, rY/
s/addiu a1, a1, 2                  /addiu a1, a1, 3                  /
s/daddiu left, left, -16 /daddiu left, left, -12 /
s/daddiu left, left, 4 /daddiu left, left, 0 /
s/bne   t1, a1, c8a_plb_c/bne   zero, zero, c8a_plb_c/
s/bne   t0, t1, c8a_plp_c/bne   zero, zero, c8a_plp_c/
s/bnez  t1, c8a_plp_c/nop/
s/^	sll   nz, nz, 9$/	sll   nz, nz, 8/
s/^	xori  t1, t1, 1$/	nop/
s/^	andi  rY, rY, 0xff$/	nop/
s/^	mtc1  a1, hDB$/	nop/
s/^	sll   cx, a0, 24$/	nop/
s/NX    sh a1, 0(a0)/NX    sb a1, 0(a0)/
s/op\[1\].k = (uint16_t)CLK(op + 2);/op[1].k = (uint16_t)(CLK(op + 2) + 2u);/
s/c->k = (uint16_t)(c8_rel(op) - c - 1);/;/
s/c\[1\].k = 0;  /;/
s/o\[1\].h = (C8H)CLK(t); }/o[1].h = (C8H)(CLK(t) + 2u); }/
s/{ m = CM_SL; lit = C8_K(C8_RAM + wo); }/{ m = CM_S; v = wo; }/
s/{ m = CM_LX; lit = ad; }/{ m = CM_XRX; v = abs; }/
s/^	 mfc1 t2, hDB$/	 li   t2, 0x7e/
s/^	mfc1  a2, hDB$/	li    a2, 0x7e/
s/^	lhu   a1, 2(ip)  /	lhu   a1, 0(ip)  /
s/^	mfc1  t3, hPB$/	li    t3, 0/
s/lbu   t1, KEYS_LO + 1(t2)/lbu   t1, KEYS_LO(t2)/
s/lw    a1, KEYS_LO - 4(a1)/lw    a1, KEYS_LO(a1)/
s/lw   t0, CLKS_LO(t0)/lw   t0, CLKS_LO + 4(t0)/
s/^	addiu ip, ip, 4$/	nop/
s/sltiu t0, n4, 44/sltiu t0, n4, 0/
s/if (C8_IS2(s_c8_key\[i\])) continue;/;/
s/s_c8_key\[i\] = C8_KEY2 | s_c8_clk\[i + 1u\];/s_c8_key[i] = C8_KEY2 | (s_c8_clk[i + 1u] + 2u);/
s/s_c8_key\[s_c8_n - 1u\] = 0;//
P
wait; cat "$T"/*.txt; ! grep -q MISSED "$T"/*.txt; bad=$?
rm -rf -- "${T:?}"; exit $bad
