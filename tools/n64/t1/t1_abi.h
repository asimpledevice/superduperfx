/* The host ABI for C from t1c (tools/n64/t1/c_test.c builds against it).
 *
 * int fn(T1Cpu *cpu) runs from its entry region with the guest state in
 * *cpu and returns how it left: 0 a region's end, 1 a taken branch exit,
 * 2 a failed guard (pc is the instruction to run elsewhere), 3 the budget
 * ran out, 4 the event fell due (T1_DUE) in an instruction that made a
 * general access (T1_RD, T1_WR): the C leaves where that instruction ends,
 * as translated code does. pc, the registers and flags are written back;
 * insns and cycles are added to; last is the pc24 of the last instruction
 * run (when one was). The semantics are those of this driver over lift816_eval:
 *
 *   for (r = entry;;) {
 *     res = lift816_eval(r, ...);            (insns, cycles added)
 *     if (res.how == 2) return 2;
 *     if (it left at a jump whose target is not a constant) return 0;
 *     r = the set's region for (bank of r : pc, M, X), else return res.how;
 *     if (--budget < 0) return 3;
 *   }
 */
#ifndef T1_ABI_H
#define T1_ABI_H
#include <stdint.h>

typedef struct T1Cpu {
  uint16_t a, x, y, s, d;
  uint8_t db, pb;
  uint8_t n, v, mf, xf, df, i, z, c;   /* 0 or 1 */
  uint16_t pc;
  uint32_t insns, cycles;
  int32_t budget;
  uint32_t depth;   /* native calls in progress (OPT_NATIVE_CALL) */
  uint32_t last;    /* pc24 of the last instruction run (the lean loop's wait-loop detection) */
} T1Cpu;

/* a program's table (t1prog): key word (pc24 | (M << 1 | X) << 24), sorted */
typedef int (*T1Fn)(T1Cpu *cpu, int entry);
typedef struct { uint32_t key; T1Fn fn; int entry; } T1Entry;

uint8_t t1_host_rd(uint32_t adr24);
void t1_host_wr(uint32_t adr24, uint8_t v);
void t1_host_wram_bad(uint32_t adr);
uint8_t t1_host_rdr(uint32_t adr24);   /* a read t1opt classed ROM (the host checks it) */
int t1_host_due(void);                 /* the event is due (tested after an instruction with a general access) */
/* the run's call records and return limit (the lean loop's; see t1c.c) */
void t1_host_call(uint32_t s_after, int lng, uint32_t ret_pc24, uint32_t target);
void t1_host_ret(uint32_t s_before, int lng);
int t1_host_ret_stop(uint32_t s_before, int lng);

/* The registers: on the host, fields of *cpu. N and Z, and M, X, D and I,
 * are written together, as the N64 runtime keeps them (T1_OUT_NZ8/16: from
 * a result of that width, N its top bit and Z its being 0). */
#define T1_IN_a() cpu->a
#define T1_IN_x() cpu->x
#define T1_IN_y() cpu->y
#define T1_IN_s() cpu->s
#define T1_IN_d() cpu->d
#define T1_IN_db() cpu->db
#define T1_IN_pb() cpu->pb
#define T1_IN_n() cpu->n
#define T1_IN_v() cpu->v
#define T1_IN_mf() cpu->mf
#define T1_IN_xf() cpu->xf
#define T1_IN_df() cpu->df
#define T1_IN_i() cpu->i
#define T1_IN_z() cpu->z
#define T1_IN_c() cpu->c
#define T1_OUT_a(v) (cpu->a = (v))
#define T1_OUT_x(v) (cpu->x = (v))
#define T1_OUT_y(v) (cpu->y = (v))
#define T1_OUT_s(v) (cpu->s = (v))
#define T1_OUT_d(v) (cpu->d = (v))
#define T1_OUT_db(v) (cpu->db = (v))
#define T1_OUT_pb(v) (cpu->pb = (v))
#define T1_OUT_v(v_) (cpu->v = (v_))
#define T1_OUT_c(v) (cpu->c = (v))
#define T1_OUT_NZ(n_, z_) do { uint8_t n1_ = (n_) & 1, z1_ = (z_) & 1; cpu->n = n1_; cpu->z = z1_; } while (0)
#define T1_OUT_NZ8(x_) do { uint32_t x1_ = (x_); cpu->n = (x1_ >> 7) & 1; cpu->z = (x1_ & 0xffu) == 0; } while (0)
#define T1_OUT_NZ16(x_) do { uint32_t x1_ = (x_); cpu->n = (x1_ >> 15) & 1; cpu->z = (x1_ & 0xffffu) == 0; } while (0)
/* N and Z in the runtime's lazy form (OPT_LOCALS keeps them so): N is
 * r >= 0x8000, Z is (r & 0xFFFF) == 0 */
#define T1_IN_NZRAW() ((cpu->n ? 0x10000u : 0u) | (cpu->z ? 0u : 1u))
#define T1_OUT_NZRAW(r_) do { uint32_t r1_ = (r_); cpu->n = r1_ >= 0x8000u; cpu->z = (r1_ & 0xffffu) == 0; } while (0)
#define T1_OUT_P(m_, x_, d_, i_) do { uint8_t m1_ = (m_) & 1, x1_ = (x_) & 1, d1_ = (d_) & 1, i1_ = (i_) & 1; \
    cpu->mf = m1_; cpu->xf = x1_; cpu->df = d1_; cpu->i = i1_; } while (0)

/* A general read carries the open-bus latch a slow read finds: (the
 * address of its instruction's last byte << 8 | that byte); the host test
 * checks it. */
extern uint32_t t1_host_latch;
#define T1_RD(adr, l) (t1_host_latch = (l), t1_host_rd(adr))
#define T1_WR(adr, v) t1_host_wr(adr, v)
/* a general access at a constant register address (on N64 the device's own
 * call, chosen when the C is compiled) */
#define T1_RD_REG(adr, l) (t1_host_latch = (l), t1_host_rd(adr))
#define T1_WR_REG(adr, v) t1_host_wr(adr, v)
/* the two halves of a word access (kLiftOpWord): on N64 one access when the
 * bus takes the pair as one (bridge_hw_word); the host notes the pair and
 * makes the two, low byte first */
void t1_host_word(uint32_t lo, uint32_t hi);
static inline uint32_t t1_host_rd16(uint32_t lo, uint32_t hi, uint32_t l) {
  t1_host_word(lo, hi);
  const uint32_t b = T1_RD(lo, l);
  return b | (uint32_t)T1_RD(hi, l) << 8;
}
#define T1_RD16(lo, hi, l) t1_host_rd16(lo, hi, l)
#define T1_WR16(lo, hi, v) do { const uint32_t w1_ = (v); t1_host_word(lo, hi); t1_host_wr(lo, (uint8_t)w1_); t1_host_wr(hi, (uint8_t)(w1_ >> 8)); } while (0)
/* an access the lifter proved is WRAM (kLiftOpWram): the first 8 KB of any
 * bank $00-$3F or $80-$BF (a mirror of $7E:0000-$1FFF), or $7E-$7F; the
 * host only checks it */
#define T1_WRAM_OK(a) (((a) < 0x1000000u && !((a) & 0x400000u) && ((a) & 0xffffu) < 0x2000u) || ((a) >= 0x7E0000u && (a) < 0x800000u))
#define T1_RDW(a) (T1_WRAM_OK(a) ? 0 : (t1_host_wram_bad(a), 0), t1_host_rd((a) & 0xffffffu))
#define T1_RDR(adr) t1_host_rdr(adr)
/* main's clock (g_t1c_master): the time before the event, the C's to
 * lower; an access's surcharge over 6 master clocks (the host's model of
 * the region speeds) */
extern int32_t t1_left;
uint32_t t1_host_sur(uint32_t adr24);
#define T1_SUR(a) t1_host_sur(a)
#define T1_DUE() t1_host_due()
#define T1_WRW(a, v) do { if (!T1_WRAM_OK(a)) t1_host_wram_bad(a); t1_host_wr((a) & 0xffffffu, v); } while (0)
#define T1_CALL(s, lng, ret, tgt) t1_host_call(s, lng, ret, tgt)
#define T1_RET(s, lng) t1_host_ret(s, lng)
#define T1_RET_STOP(s, lng) t1_host_ret_stop(s, lng)
/* a transfer that is not forward: whether the lean loop's progress rule
 * lets it go on (the registers are stored by then); 0: the C leaves */
int t1_host_back(uint32_t target, uint16_t a, uint16_t x, uint16_t y);
#define T1_BACK(t) t1_host_back(t, cpu->a, cpu->x, cpu->y)
/* the same with the registers given (OPT_LOCALS: they are not stored yet) */
#define T1_BACKV(t, a_, x_, y_) t1_host_back(t, (uint16_t)(a_), (uint16_t)(x_), (uint16_t)(y_))

#endif
