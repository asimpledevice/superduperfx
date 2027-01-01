#!/bin/bash
# Deliberate errors in the loop that run.sh must find: plants.sh [N (9000)], JOBS (4) at a time.
H="$(cd "$(dirname "$0")" && pwd)"; T=$(mktemp -d "${TMPDIR:-/tmp}/plants.XXXXXX")
one() {
  out=$(OUT="$T/$1" MUTATE="$2" timeout "${LIMIT:-300}" "$H/run.sh" "$3" 7 2>&1); rc=$?
  f=$(printf '%s\n' "$out" | grep -o '[0-9]* failures' | head -1)
  if [ $rc = 124 ]; then echo "caught (did not end): $2"
  elif [ -n "$f" ] && [ "$f" != "0 failures" ]; then echo "caught ($f): $2"
  else echo "MISSED (exit $rc): $2"; fi
  rm -rf "${T:?}/$1"
}
i=0
while IFS= read -r m; do
  [ -n "$m" ] || continue
  i=$((i + 1)); while [ "$(jobs -rp | wc -l)" -ge "${JOBS:-4}" ]; do wait -n; done
  one $i "$m" "${1:-9000}" > "$T/$i.txt" &
done <<'P'
s/if ((int32_t)(at - edge) > 0) { edge/if ((int32_t)(at - edge) >= 0) { edge/
s/if ((int32_t)(to - edge) > 0) edge =/if ((int32_t)(to - edge) >= 0) edge =/
s/(cyc0 + 31u) & ~31u/(cyc0 + 32u) \& ~31u/
s/s->stop = true; to = from + 1u; }$/s->stop = true; to = from; }/
s/apu->cpuCyclesLeft = (uint8_t)((int32_t)(s.next - s.done) > 0/apu->cpuCyclesLeft = (uint8_t)((int32_t)(s.next - s.done) > 1/
s/\* 0x187b5f54full) >> 37/* 0x187b6000full) >> 37/
s/+ kPairK - 1u) \/ kPairK/) \/ kPairK/
s/if (phase >= 1364u) { phase -= 1364u; t += 40u; pauses++; }/if (phase > 1364u) { phase -= 1364u; t += 40u; pauses++; }/
s/if ((int32_t)phase >= 1364) {/if ((int32_t)phase >= 1404) {/
s/mask = 1u << r;/mask = 2u << r;/
s/r = (r + 1u) & 3u; v |= /r = (r + 2u) \& 3u; v |= /
s/- 40u \* (pauses - read_pauses)//
s/apu->portLastTarget = clock + (lands - cyc0)/apu->portLastTarget = clock + (lands - cyc0) + 1/
s/else if (page == 3u || spc->stopped)/else if (spc->stopped)/
s/if (pc >> 6 != page) {/if (page == ~0u) {/
s/v != a) { pc += (uint32_t)(int8_t)q\[2\]; at += 2;/v != a) { pc += (uint32_t)(int8_t)q[2]; at += 1;/
s/cyc += dl; }/}/
s/if (op != 0x91u \&\& /if (/
s/case 0x80: v = 1; cyc--;/case 0x80: v = 1;/
s/bus += dspeed << wide/bus += 8u << wide/
s/cyc += 2u \* wide; acc/cyc += wide; acc/
s/if (v) { x &= 0xffu; y &= 0xffu; }//
s/ mask = 0; break;   \/\* (each lap/ break;   \/* (each lap/
s/apu_pairSpc(apu, \&s, cy, 0);$/;/
s/n += 2u; p->reads++;/n += 1u; p->reads++;/
s/nz = (v != 0) | (v >> 15) << 8;/nz = v \& 0xffu;/
s/      page = ~0u;$//
s/if (wide \&\& (adr \& 0x1fffu) == 0x1fffu) goto out;//
s/acc = 2u + 2u \* wide/acc = 2u + wide/
s/if (!PLAIN(lo) || !PLAIN(hi)) goto other;//
s/c = r >= v; nz = (r - v) \& 0xffu;/c = r > v; nz = (r - v) \& 0xffu;/
s/distance < end - apu->cycles) to = apu->cycles + (uint32_t)distance/distance < end - apu->cycles) to = apu->cycles + (uint32_t)distance + 1/
s/^    apu->portClock += s.done - was;/    apu->portClock += s.done - was + 1;/
s/\.edge = (was + 31u)/.edge = (was + 32u)/
P
wait; for k in $(seq $i); do cat "$T/$k.txt"; done
