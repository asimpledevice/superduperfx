/* 65816 JIT, first version (SNESRECOMP_JIT816=1; included by interp_bridge.c).
 *
 * What it translates: a block is what the lean loop (bridge_lean_run) would
 * run without leaving -- instructions in ROM, forward, in one bank and one
 * 8 KB page, none of them a call, return, jump or halt. A block is entered
 * at any of its instructions, runs natively, and leaves:
 *   - when the clock reaches s_lean_event (after the instruction that did
 *     it, exactly where the lean loop would stop to settle);
 *   - at a branch out of the block (every backward branch: loop heads stay
 *     with the big loop and its wait detector);
 *   - before the first instruction it has no code for.
 * A branch back to an instruction of the block loops inside it, for a few
 * laps at a time. The lean loop interprets whatever a block leaves. A block is made the
 * second time its first instruction is reached.
 *
 * Exactness. A translated instruction does what interp816 does for it, to
 * the same registers (the reserved FPU registers, cpu_regs.h; this needs
 * SNESRECOMP_INTERP_REGS=1): same result and flags, same data accesses in the
 * same order through the same bus functions, and the same master clocks.
 * The opcode and operand bytes are not read at run time: they are ROM, so
 * their values and their bus speed are constants (the block is tied to the
 * page pointer and to g_memsel), and the two things the reads leave behind
 * -- the open-bus latch and the cartridge's bus address -- are stored before
 * anything that could observe them (a data access, leaving the block).
 * Clocks: an instruction costs its accesses' speeds plus 6 per internal
 * cycle, as _interp_run_core computes it.
 *
 * Not kept: the interpreter's tallies and the per-PC reports (diagnostics).
 *
 * Registers in a block: s0 = the Interp816 (for pc), s1 = instructions
 * finished, s2/s3/s6 = values that live across a bus call, s4 = this
 * instruction's master clocks so far, s5 = laps left in a loop. */

void data_cache_hit_writeback(volatile const void *, unsigned long);
void inst_cache_hit_invalidate(volatile void *, unsigned long);
extern const uint8_t cyclesPerOpcode[256];   /* interp816.c */

/* 1: the dense forms (docs/n64/TODO.md, "a dense block form"). A block made
 * with D = 0, a data bank that shows WRAM's first 8 KB below $2000 ($00-$3F,
 * $80-$BF, $7E) and plain WRAM stores -- the context is a bit of the block's
 * key, so nothing checks it at run time -- reads and writes WRAM where the
 * address is known when it is translated (direct page, abs below $2000,
 * long in $7E/$7F) with a load or a store at the host address, leaving what
 * the bus functions leave: the bus latch, the write count, the access's
 * clocks, and the cartridge's bus address where it can be seen (leaving the
 * block right after the instruction). */
#ifndef SNESRECOMP_JIT_DENSE
#define SNESRECOMP_JIT_DENSE 0
#endif
#ifndef SNESRECOMP_JIT_XFER
#define SNESRECOMP_JIT_XFER 1   /* JMP, JML, JSR, JSL, RTS, RTL in blocks */
#endif
/* 1: a full code buffer keeps the blocks that run and loses those that stopped
 * running ("The code buffer's blocks", below); 0: all at once. */
#ifndef SNESRECOMP_JIT_EVICT
#define SNESRECOMP_JIT_EVICT 1
#endif
/* The code buffer's size (KB), the last 12 of them the room a block is made
 * in. A game whose running code is larger interprets what does not fit.
 * The table of entries (one a translated instruction, 16 bytes) follows
 * the size. 384 by owner decision, 2026-12-01: 192 held the three test
 * games' timed windows, but Joe & Mac 2 past frame 3,000 runs more code
 * than that -- a collection every few frames, each freeing little, and
 * 600 instructions a frame interpreted; with 384, per frame over frames
 * 3,060-4,380 (report build): 54.4 -> 42.1 ms, finding room 0.90 -> 0.08,
 * 613 -> 87 instructions interpreted. (768 with 32,768 entries hung before
 * the first frame on an earlier day; not looked into.) */
#ifndef SNESRECOMP_JIT_CODE_KB
#define SNESRECOMP_JIT_CODE_KB 384
#endif
/* The entry table (one entry a translated instruction; a power of two).
 * SNESRECOMP_JIT_HASH_MUL=1 (the default): a multiplicative hash. The old
 * one (0, the reference) maps consecutive instructions to consecutive
 * slots, and with linear probing a lookup that misses walks the whole run:
 * 58% of the CPU phase's samples were in jit_find in a seed build of Super
 * Mario World (112.8 -> 84.4 ms a frame with the hash alone; Joe & Mac 2
 * 35.35 -> 35.45 and Pitfall play 34.20 -> 34.11, level; 2026-12-01). */
#ifndef SNESRECOMP_JIT_ENTRIES
#define SNESRECOMP_JIT_ENTRIES ((SNESRECOMP_JIT_CODE_KB > 192 ? 8192 : SNESRECOMP_JIT_CODE_KB > 96 ? 4096 : 2048) * (SNESRECOMP_JIT_DENSE ? 2 : 1))   /* (dense: a block may be entered under two keys, kJitBothCtx) */
#endif
#ifndef SNESRECOMP_JIT_HASH_MUL
#define SNESRECOMP_JIT_HASH_MUL 1
#endif
enum { kJitCodeWords = SNESRECOMP_JIT_CODE_KB * 256,
       kJitEntries = SNESRECOMP_JIT_ENTRIES, kJitMaxInsns = 32, kJitSeen = 2048,
       kJitBlockRoom = 3072,   /* words kept free for the block being made (a block of 32 long instructions) */
       kJitLaps = 8,       /* laps in a row without progress before a loop inside a block leaves for the big loop */
       kJitRunMax = 4096   /* instructions after which a loop leaves in any case */ };
/* On a 16 KB boundary: the instruction cache is 16 KB direct-mapped, so the
 * cache lines this code uses do not depend on where the linker happened to
 * put the array (it moved with every change in program size, and with it the
 * conflicts with the engine functions icache_order.ld pins). */
static uint32_t s_jit_code[kJitCodeWords] __attribute__((aligned(16384)));
static uint32_t s_jit_n;           /* words used */
static uint32_t s_jit_epilogue;    /* word index */
static uint32_t s_jit_rd8, s_jit_rd16;   /* word indexes of the shared read routines */
/* The clock in a block: JR = s_lean_event - g_master_cycles as the block
 * sees it (the time left before the event; <= 0: leave after this
 * instruction). The clock register, the coprocessors' and the SPC's
 * pending time are brought up to date from it (s_jit_syncout) before
 * anything outside the block can read them -- a C bus function, the way
 * out -- and JR is taken again from them after a C function (which may
 * move the clock, as DMA does, or the event). */
#define JR JS8
/* The HLE draft (SNESRECOMP_HLE_DRAFT): the 65816's work costs no clock, so
 * what translated code did only to keep time is not emitted --
 * JIT_TIME: an access's speed added up in s4, an instruction's fixed cost,
 *   the time tests between instructions that cannot reach C (the clock
 *   moves only inside a C bus function, and the instruction that calls one
 *   still tests after it);
 * JIT_LATCH: the open-bus latch after an access to plain RAM or ROM (a
 *   slow access still finds the instruction's last byte there, which is
 *   what an absolute read of an unmapped register returns; after indirect
 *   addressing the latch can differ from the SNES's -- a documented
 *   difference of the draft);
 * s_jit_busadr: the cartridge's bus address after such an access, which
 *   only the SA-1 looks at (kept with an SA-1 cartridge). */
#define JIT_TIME (!SNESRECOMP_HLE_DRAFT)
#define JIT_LATCH (!SNESRECOMP_HLE_DRAFT)
static bool s_jit_busadr = true;
static uint32_t s_jit_syncout;           /* word index: the subroutine (clobbers t0-t3) */
enum { JC_WR8, JC_WR16, JC_WR16R, JC_RD8, JC_RD16, JC_PTR24, JC_SOFT, JC_N };
static uint32_t s_jit_c[JC_N];           /* word indexes: the C bus functions, with the clock handed over and back */
/* Stores: a byte to plain WRAM is made here, as bridge_bus_write and
 * cpu_write8 make it when nothing watches stores (s_jit_store_ok, from
 * cpu_wram_store_plain at each run): the byte, its speed onto
 * s_interp_bus_master, the write epoch, the open-bus latch and the
 * cartridge's bus address. Anything else goes to the C function. In: a0
 * the address, a1 the byte (st16: a0/a1 the low and high addresses, a2 the
 * word, stored low byte first, or by the C function when the low address
 * is not WRAM: a hardware register pair is claimed whole). */
#ifndef SNESRECOMP_JIT_FAST_STORE
#define SNESRECOMP_JIT_FAST_STORE 1
#endif
static uint32_t s_jit_st8, s_jit_st16;
/* The way out of a block for an instruction that has a table entry: t0 =
 * its index, t1 = the block's table, t2 = the bank << 16, t5 = where to go
 * (-1 the next instruction: the event; -2 the same, at the block's end; else
 * the pc: a branch out). An entry is the instruction's pc | its last byte
 * << 16 | (its length - 1) << 24 | 1 << 26 when it made no bus access (the
 * bus latch is then its last byte's). A block ends with a thunk that loads
 * t1 and t2 and jumps here, and with its table. */
static uint32_t s_jit_xcommon;
static uint32_t s_jit_setbus;              /* word index: cart->cpuBusAddress = t6 (uses t9) */
uint32_t g_jit816_dense[2];               /* instructions translated dense, their words */
/* The words the shared routines take (every block's way in and out, its
 * reads and its stores). Blocks stay off the instruction cache's lines that
 * hold them (16 KB, direct mapped: the same word index modulo 4096), so that
 * no block can put the shared routines out of the cache. */
#ifndef SNESRECOMP_JIT_KEEP_SHARED
#define SNESRECOMP_JIT_KEEP_SHARED 1
#endif
enum { kJitICacheWords = 4096 };
static uint32_t s_jit_shared_end;
static bool jit_on_shared_lines(uint32_t w0, uint32_t w1) {
    const uint32_t o = w0 % kJitICacheWords;
    return SNESRECOMP_JIT_KEEP_SHARED && (o < s_jit_shared_end || o + (w1 - w0) > kJitICacheWords);
}
static uint8_t s_jit_store_ok;
static uint8_t s_jit_speed[kCpuFastMapPages];   /* master clocks per access, by 8 KB page (RAM and ROM pages) */
typedef struct { uint32_t key; uint32_t code; const uint8_t *pg; uint32_t n; } JitEntry;   /* n: bit 31 = the block holds ADC/SBC (binary mode only); bit 30 = ran since the last collection */
static JitEntry s_jit_ent[kJitEntries];   /* key: 0x80000000 | mx << 24 | pc24 */
static uint32_t s_jit_nent;
static uint32_t s_jit_seen[kJitSeen];     /* block starts reached once */
/* (An entry of s_jit_seen: the key = reached once; key ^ 0x40000000 = nothing
 * translatable starts there; key ^ 0x20000000 = translated at some time.
 * The last kind survives a flush, and such a block is made again the first
 * time it is reached: it earned its place already. No table of its own:
 * another 8 KB to look things up in cost Joe & Mac 2 3 ms a frame.) */
static uint8_t s_jit_memsel;
static bool s_jit_full;
static uint32_t s_jit_limit = kJitCodeWords;   /* the end of the room the code being made has */
static uint32_t s_jit_fp;                 /* a looping block's A, X, Y and write count at its last lap */
uint32_t g_jit816_prev;                   /* pc24 of the last instruction a block ran */
#ifdef N64_JIT_EXITS
extern uint32_t g_jit816_exit[3], g_jit816_exit_op[256];
#endif
uint32_t g_jit816_ended[256];
uint8_t g_jit816_xlat[256];                /* by opcode: translated at least once (which opcodes a run exercises) */             /* by opcode: translations that stopped at it (no code for it yet) */
/* SNESRECOMP_JIT_CHAIN=1 (CPU_REDESIGN step 1, first form): a block that
 * leaves by a forward branch or at its end, with time left before the event
 * and room before the step cap, jumps to the next block without going back
 * to bridge_lean_run. The next block is found in a small direct-mapped
 * table that jit816_run fills as it enters blocks itself, so only a block
 * the lean loop would have entered is entered; the tests the loop makes
 * between two blocks are made here (the key from the widths and the direct
 * page, the page's mapping, decimal mode, the cap). 0 is the reference. */
#ifndef SNESRECOMP_JIT_CHAIN
#define SNESRECOMP_JIT_CHAIN 0
#endif
/* SNESRECOMP_JIT_CHAIN_BACK=1 (with SNESRECOMP_JIT_CHAIN): an exit that is
 * not forward (a loop's head, a call or return to a lower address) chains
 * too, when the lean loop would have let it pass: bridge_lean_back_ok's
 * rule, made here on the same table (s_lean_back) -- the address is not a
 * port poll's head (s_port_head_mask, one bit a head by the address's low
 * five bits: a false match only goes the long way round), and A, X or Y
 * differ from the last arrival there, or have repeated fewer than
 * SNESRECOMP_LEAN_BACK_LAPS times. The test is the last one before the
 * jump, so an arrival is counted once: here when it chains, by the lean
 * loop when it does not. 0 is the reference (every such exit to the loop). */
#ifndef SNESRECOMP_JIT_CHAIN_BACK
#define SNESRECOMP_JIT_CHAIN_BACK 0
#endif
/* SNESRECOMP_JIT_CHAIN_XFER=1 (with SNESRECOMP_JIT_CHAIN): a block's call,
 * jump or return (JSR, JSL, JMP, JML, RTS, RTL) leaves through the chaining
 * code too, where it went straight back to the lean loop. The lean loop's
 * "last pc" rule is kept: a call's or return's target counts as forward (the
 * address below it is the last pc), a jump's is forward only within its
 * bank and above the jump; anything else meets SNESRECOMP_JIT_CHAIN_BACK's
 * progress rule, or the loop. 0 is the reference. */
#ifndef SNESRECOMP_JIT_CHAIN_XFER
#define SNESRECOMP_JIT_CHAIN_XFER 0
#endif
#if SNESRECOMP_JIT_CHAIN_XFER && !SNESRECOMP_JIT_CHAIN
#error "SNESRECOMP_JIT_CHAIN_XFER needs SNESRECOMP_JIT_CHAIN=1"
#endif
static uint32_t s_jit_xchain;              /* word index: the chaining code (t5, t8 the target, t4 the last pc, t2 the bank) */
/* SNESRECOMP_JIT_XFER_SHARED=1 (the HLE draft, with SNESRECOMP_JIT_CHAIN_XFER):
 * a call or return is two words and its constants in the block -- jal to a
 * shared routine and the words it reads through its return address -- where
 * each was about forty words inline (three byte pushes or pulls, the call
 * record, the exit). The routines do what the inline code did, in the same
 * order, and leave through the chaining code. A call's words: the target
 * (bit 31: long), the bus latch for its first push, the return pc with the
 * record's size (bits 24-25) and bit 30 "N/Z in a3", the pushed address
 * with the instruction's length above it. A return's: its bank and bit 30,
 * the bus latch. 0 is the reference (inline). */
#ifndef SNESRECOMP_JIT_XFER_SHARED
#define SNESRECOMP_JIT_XFER_SHARED 0
#endif
#if SNESRECOMP_JIT_XFER_SHARED && !(SNESRECOMP_JIT_CHAIN_XFER && SNESRECOMP_HLE_DRAFT)
#error "SNESRECOMP_JIT_XFER_SHARED needs SNESRECOMP_JIT_CHAIN_XFER and the HLE draft"
#endif
/* SNESRECOMP_JIT_BRANCH_LEAN=1 (the HLE draft): a branch forward inside its
 * block, or out of it, is the flag's test and one MIPS branch with the step
 * count in its delay slot -- the draft has no clock to test there, and the
 * reference form's not-taken jump, its taken path's count, and the "time
 * left" test before an in-block target (always true in the draft) are left
 * out. A branch back inside the block (a loop) keeps its lap test. 0 is the
 * reference. */
#ifndef SNESRECOMP_JIT_BRANCH_LEAN
#define SNESRECOMP_JIT_BRANCH_LEAN 0
#endif
/* SNESRECOMP_JIT_INDIRECT=1 (the HLE draft, with the transfers chained):
 * JSR (a,X), JMP (a), JMP (a,X) and JML [a] are translated. The target is
 * read ahead as the lean loop reads it; when it is not ROM, or has a
 * compiled body, the block leaves before the instruction and the lean loop
 * or the big loop does it as before. 0 is the reference. */
#ifndef SNESRECOMP_JIT_INDIRECT
#define SNESRECOMP_JIT_INDIRECT 0
#endif
#if SNESRECOMP_JIT_INDIRECT && !(SNESRECOMP_HLE_DRAFT && SNESRECOMP_JIT_CHAIN_XFER)
#error "SNESRECOMP_JIT_INDIRECT is for the HLE draft with SNESRECOMP_JIT_CHAIN_XFER"
#endif
/* SNESRECOMP_JIT_CALL_CONT=1 (the HLE draft, with the transfers chained):
 * a block does not end at JSR or JSL; the instructions the call returns to
 * are translated in the same block (each instruction has its own entry,
 * which the return reaches through the chaining code). One block's tail in
 * place of two, and the return lands on code already made rather than on a
 * first visit. Not after a call to a routine that takes inline arguments.
 * 0 is the reference. */
#ifndef SNESRECOMP_JIT_CALL_CONT
#define SNESRECOMP_JIT_CALL_CONT 0
#endif
#if SNESRECOMP_JIT_CALL_CONT && !(SNESRECOMP_HLE_DRAFT && SNESRECOMP_JIT_CHAIN_XFER)
#error "SNESRECOMP_JIT_CALL_CONT is for the HLE draft with SNESRECOMP_JIT_CHAIN_XFER"
#endif
#if SNESRECOMP_JIT_BRANCH_LEAN && !SNESRECOMP_HLE_DRAFT
#error "SNESRECOMP_JIT_BRANCH_LEAN is for the HLE draft"
#endif
/* SNESRECOMP_JIT_STEP_RUN=1 (the HLE draft, with SNESRECOMP_JIT_BRANCH_LEAN;
 * docs/n64/CPU_REGISTERS.md R3): the step count (s1) is added once per
 * straight run of instructions instead of after each one. A run ends at a
 * branch, a transfer, a branch target inside the block (the count is added
 * before it) and a long run's 31st instruction. Whatever leaves through the
 * shared exit adds what its instruction's run still owes, from bits 27-31
 * of the instruction's table word; a leave before an instruction ("nothing
 * run") adds the run up to it. An entry into the middle of a run starts
 * the count below zero by the part of the run it skipped: the entry keeps
 * that number (bits 12-16 of JitEntry.n), and the way in (jit816_run, a
 * third argument to the prologue) and the chaining code (the chain slot's
 * bound field, which the draft leaves 0) take it off. No code is added to
 * the block for it.
 * The count is the same at every point anything reads it (the chain's cap
 * test, a loop's lap test, the run's result). 0 is the reference. */
#ifndef SNESRECOMP_JIT_STEP_RUN
#define SNESRECOMP_JIT_STEP_RUN 0
#endif
#if SNESRECOMP_JIT_STEP_RUN && !(SNESRECOMP_HLE_DRAFT && SNESRECOMP_JIT_BRANCH_LEAN)
#error "SNESRECOMP_JIT_STEP_RUN is for the HLE draft with SNESRECOMP_JIT_BRANCH_LEAN"
#endif
/* SNESRECOMP_JIT_NZ_LEAN=1 (the HLE draft; docs/n64/CPU_REGISTERS.md R1): a
 * branch on N or Z tests the shifted or masked lazy register itself,
 * without turning it into 0 or 1 first (jit_branch_flag). 0 is the
 * reference. */
#ifndef SNESRECOMP_JIT_NZ_LEAN
#define SNESRECOMP_JIT_NZ_LEAN 0
#endif
#if SNESRECOMP_JIT_NZ_LEAN && !SNESRECOMP_HLE_DRAFT
#error "SNESRECOMP_JIT_NZ_LEAN is for the HLE draft"
#endif
/* SNESRECOMP_JIT_C_REG=1 (the HLE draft, with A, X and Y in registers;
 * docs/n64/CPU_REGISTERS.md R2): the carry lives in s4 inside blocks (the
 * draft keeps no clock, so s4, the timed form's access cost, is free), is
 * taken from its FPU register on the way in and written back with A, X and
 * Y before every C bus function and on every way out. A compare finds the
 * carry with one sltu; a branch on C tests s4. 0 is the reference. */
#ifndef SNESRECOMP_JIT_C_REG
#define SNESRECOMP_JIT_C_REG 0
#endif
#if SNESRECOMP_JIT_STEP_RUN && SNESRECOMP_JIT_SOFT_REFRESH
#error "SNESRECOMP_JIT_STEP_RUN is not for SNESRECOMP_JIT_SOFT_REFRESH"
#endif
enum { F_XSH = 184 };                      /* (stack) the return routine's word pointer */
static uint32_t s_jit_xcall, s_jit_xret[2];   /* word indexes: the shared call and return routines */
/* SNESRECOMP_JIT_CHAIN_HASH=1: the chain table's slot is the address's low
 * 16 bits folded ((pc ^ pc >> 8) & slots-1), where it was the low bits alone
 * -- blocks a multiple of 256 bytes apart (one page of code to the next)
 * shared a slot and put each other out. 0 is the reference. */
#ifndef SNESRECOMP_JIT_CHAIN_HASH
#define SNESRECOMP_JIT_CHAIN_HASH 0
#endif
#ifndef SNESRECOMP_JIT_CHAIN_SLOTS
#define SNESRECOMP_JIT_CHAIN_SLOTS 256   /* (Joe & Mac 2: 64 slots 35.00 ms, 256 34.31, 512 34.52; 35.35 without chaining) */
#endif
enum { kJitChain = SNESRECOMP_JIT_CHAIN_SLOTS };   /* a power of two; 16 bytes a slot */
typedef struct { uint32_t key, code; const uint8_t *pg; uint32_t arith; } JitChain;   /* arith: 8 (the D flag's bit) when the block holds ADC/SBC */
static JitChain s_jit_chain[kJitChain] __attribute__((aligned(16)));
static uint32_t s_jit_chain_want;         /* the key the exit code looked for and did not find: jit816_run fills the table for that
                                           * key only (a fill at every entry was a data-cache miss an entry in Pitfall's loading
                                           * scenes, whose exits are events and never chain) */
static int32_t s_jit_chain_room;          /* a block may be chained to while fewer instructions than this have run */
uint32_t g_jit816_nochain[7];              /* (N64_JIT_REPORT) not chained: the event, not forward, time due, the cap, no entry, the page, decimal */
uint32_t g_jit816_chained;                /* (statistics: N64_JIT_REPORT counts them) */
static inline void jit_chain_clear(void) { memset(s_jit_chain, 0, sizeof s_jit_chain); }
/* SNESRECOMP_JIT_SOFT_REFRESH=1 (CPU_REDESIGN step 2): a refresh line
 * falling due inside a block is charged there and the block goes on. The
 * step's end calls (bltzal) a stub of the block's, which has the clock put
 * out, asks jit_soft, and either returns into the block with the time left
 * taken again or leaves as an event. jit_soft does what the lean loop's
 * settle does when nothing but the line is due, and says no in every other
 * case, so the settle still does everything else. For the branch-and-link
 * the time left is kept one less (kJitBias): "<= 0" is then "< 0". */
#ifndef SNESRECOMP_JIT_SOFT_REFRESH
#define SNESRECOMP_JIT_SOFT_REFRESH 0
#endif
enum { kJitBias = SNESRECOMP_JIT_SOFT_REFRESH ? 1 : 0 };
static int s_jit_soft_autoq;              /* the lean run's auto_quiescent and SPC threshold, for jit_soft */
static uint64_t s_jit_soft_thresh;
uint32_t g_jit816_soft[2];                /* refresh lines charged in a block; times jit_soft said no */
uint32_t g_jit816_room_max;               /* (N64_JIT_REPORT) the longest single search for room, ticks (a collection, or the ring's hand going round) */
uint32_t g_jit816_make_part[4];           /* (N64_JIT_REPORT) of those ticks: translating, finding room (collections), copy and entries, cache writes */
#ifdef N64_JIT_REPORT
#define JIT_PART(i_, stmt_) do { uint32_t a_, b_; __asm__ volatile("mfc0 %0, $9" : "=r"(a_)); stmt_; \
        __asm__ volatile("mfc0 %0, $9" : "=r"(b_)); g_jit816_make_part[i_] += b_ - a_; \
        if ((i_) == 1 && b_ - a_ > g_jit816_room_max) g_jit816_room_max = b_ - a_; } while (0)
#else
#define JIT_PART(i_, stmt_) do { stmt_; } while (0)
#endif
uint32_t g_jit816_make[2];                /* (N64_JIT_REPORT) ticks making blocks, blocks made or refused with a translation */
uint32_t g_jit816_stats[8];               /* blocks, instructions translated, runs, instructions run, flushes or collections, refused, blocks dropped by collections, blocks kept */
/* Words emitted, by what they are for: 0 the instruction's own work, 1 its
 * step end (clock, SPC time, count, event test), 2 its exit stub (latch and
 * exit), 3 branches whole, 4 transfers whole, 5 a block's tail exit. */
uint32_t g_jit816_words[6];
/* Census (diagnostics): instructions translated and their words (work and
 * step end), by kind of operand: the addressing modes (JM_*), then 21 abs
 * below $2000 (WRAM's low mirror), 22 long in $7E/$7F, 23 pushes, 24 pulls. */
uint32_t g_jit816_cls_n[26], g_jit816_cls_w[26];
static CpuState *s_jit_cpu;
static uint32_t s_jit_ret_limit;          /* a return that leaves S above this ends the run: the big loop's (0xFFFFFFFF: none) */
static BridgeTailFrame *s_jit_tail;       /* the run's call records (tail_frames in _interp_run_core) */
static int *s_jit_tail_n;
/* What the big loop does to the records for a call it interprets and for a
 * return (its tail_frames code, same order and tests). */
static void jit_tail_call(uint32_t s_after, uint32_t size, uint32_t ret_pc24) {
    BridgeTailFrame *const tf = s_jit_tail;
    int n = *s_jit_tail_n;
#if SNESRECOMP_TAIL_FRAMES_KEEP
    while (n > 0 && tf[n - 1].s_after <= (uint16_t)s_after) n--;
#endif
    if (n == kBridgeTailFrames) {
        memmove(&tf[0], &tf[1], sizeof(BridgeTailFrame) * (kBridgeTailFrames - 1));
        n--;
    }
    tf[n].s_after = (uint16_t)s_after;
    tf[n].size = (uint8_t)size;
    tf[n].ret_pc24 = ret_pc24;
    *s_jit_tail_n = n + 1;
}
static void jit_tail_ret(uint32_t sp_before, uint32_t size) {
    const int n = *s_jit_tail_n;
    if (n > 0 && s_jit_tail[n - 1].s_after == (uint16_t)sp_before && s_jit_tail[n - 1].size == (uint8_t)size)
        *s_jit_tail_n = n - 1;
    else
        *s_jit_tail_n = 0;
}
static Interp816 *s_jit_in;
typedef uint32_t (*JitEnterFn)(void *code, Interp816 *in, uint32_t skipped);   /* skipped: SNESRECOMP_JIT_STEP_RUN */

enum { JZERO = 0, JAT = 1, JV0 = 2, JV1 = 3, JA0 = 4, JA1 = 5, JA2 = 6, JA3 = 7, JT0 = 8, JT1 = 9, JT2 = 10,
       JT3 = 11, JT4 = 12, JT5 = 13, JT6 = 14, JT7 = 15, JT8 = 24, JT9 = 25, JS0 = 16, JS1 = 17, JS2 = 18, JS3 = 19, JS4 = 20, JS5 = 21, JS6 = 22, JS7 = 23, JS8 = 30, JSP = 29, JRA = 31 };
enum { FA = 17, FX = 18, FY = 19, FS = 20, FD = 21, FDB = 22, FPB = 23, FPMX = 24, FMC = 26, FCMC = 27,
       FNZ = 28, FC = 29, FV = 30 };   /* fpu_slots.h */

static void jput(uint32_t w) {
    if (s_jit_n < s_jit_limit) s_jit_code[s_jit_n++] = w; else s_jit_full = true;
}
static void jI(int op, int rs, int rt, int imm) { jput((uint32_t)op << 26 | (uint32_t)rs << 21 | (uint32_t)rt << 16 | ((uint32_t)imm & 0xffffu)); }
static void jR(int rs, int rt, int rd, int sa, int fn) { jput((uint32_t)rs << 21 | (uint32_t)rt << 16 | (uint32_t)rd << 11 | (uint32_t)sa << 6 | (uint32_t)fn); }
#define J_ADDIU(rt, rs, imm) jI(9, rs, rt, imm)
#define J_ANDI(rt, rs, imm) jI(12, rs, rt, imm)
#define J_ORI(rt, rs, imm) jI(13, rs, rt, imm)
#define J_XORI(rt, rs, imm) jI(14, rs, rt, imm)
#define J_LUI(rt, imm) jI(15, 0, rt, imm)
#define J_SLTIU(rt, rs, imm) jI(11, rs, rt, imm)
#define J_LW(rt, off, rs) jI(35, rs, rt, off)
#define J_SW(rt, off, rs) jI(43, rs, rt, off)
#define J_LBU(rt, off, rs) jI(36, rs, rt, off)
#define J_SB(rt, off, rs) jI(40, rs, rt, off)
#define J_SH(rt, off, rs) jI(41, rs, rt, off)
#define J_LD(rt, off, rs) jI(55, rs, rt, off)
#define J_SD(rt, off, rs) jI(63, rs, rt, off)
#define J_ADDU(rd, rs, rt) jR(rs, rt, rd, 0, 0x21)
#define J_SUBU(rd, rs, rt) jR(rs, rt, rd, 0, 0x23)
#define J_DADDU(rd, rs, rt) jR(rs, rt, rd, 0, 0x2d)
#define J_DSUBU(rd, rs, rt) jR(rs, rt, rd, 0, 0x2f)
#define J_SLT(rd, rs, rt) jR(rs, rt, rd, 0, 0x2a)
#define J_AND(rd, rs, rt) jR(rs, rt, rd, 0, 0x24)
#define J_OR(rd, rs, rt) jR(rs, rt, rd, 0, 0x25)
#define J_NOR(rd, rs, rt) jR(rs, rt, rd, 0, 0x27)
#define J_XOR(rd, rs, rt) jR(rs, rt, rd, 0, 0x26)
#define J_SLTU(rd, rs, rt) jR(rs, rt, rd, 0, 0x2b)
#define J_SLL(rd, rt, sa) jR(0, rt, rd, sa, 0)
#define J_SRL(rd, rt, sa) jR(0, rt, rd, sa, 2)
#define J_MOVE(rd, rs) J_OR(rd, rs, JZERO)
#define J_NOP() jput(0)
#define J_JR(rs) jR(rs, 0, 0, 0, 8)
#define J_MFC1_RAW(rt, fs) jput(0x44000000u | (uint32_t)(rt) << 16 | (uint32_t)(fs) << 11)
#define J_MTC1_RAW(rt, fs) jput(0x44800000u | (uint32_t)(rt) << 16 | (uint32_t)(fs) << 11)
/* In a block A, X and Y are in callee-saved registers (JCA, JCX, JCY): taken
 * from their FPU registers on the way in, written back on every way out and
 * before a C function (jit_spill_axy). While s_jit_cache is set, a move from
 * or to one of the three FPU registers is a move from or to its copy. */
#ifndef SNESRECOMP_JIT_AXY_REGS
#define SNESRECOMP_JIT_AXY_REGS 1
#endif
#if SNESRECOMP_JIT_C_REG && !(SNESRECOMP_HLE_DRAFT && SNESRECOMP_JIT_AXY_REGS)
#error "SNESRECOMP_JIT_C_REG is for the HLE draft with SNESRECOMP_JIT_AXY_REGS"
#endif
#define JCA 16   /* s0 */
#define JCX 21   /* s5 */
#define JCY 22   /* s6 */
#define JCC 20   /* s4: the carry (SNESRECOMP_JIT_C_REG) */
/* SNESRECOMP_JIT_NZ_REG=1 (docs/n64/CPU_REDESIGN.md step 4): the lazy N/Z
 * value is kept in a3 in a block as A, X and Y are in theirs. Nothing the
 * translator emits uses a3; a C function may, so the copy is written to its
 * FPU register with the other three (jit_spill_axy: before every C call and
 * on every way out) and taken again wherever the clock is (jit_syncin: on
 * the way in and after every C call). The count that chose it: of the moves
 * between FPU and integer registers in the blocks two games keep, N/Z's are
 * the most (Joe & Mac 2: 1,446 of about 3,000 in 1,736 instructions).
 * 0 is the reference. */
#ifndef SNESRECOMP_JIT_NZ_REG
#define SNESRECOMP_JIT_NZ_REG 0
#endif
#define JCNZ 7   /* a3 */
/* SNESRECOMP_JIT_DEAD_FLAGS=1 (docs/n64/CPU_REDESIGN.md step 4): a flag an
 * instruction writes is not computed when nothing can read it before it
 * is written again. "Nothing can read it" is decided inside a run of
 * instructions that cannot leave the block (SNESRECOMP_JIT_BLOCK_TIME 2:
 * they make no bus access and do not test the time), so no way out and no
 * C function falls between the write and the one that replaces it; an
 * entry in the middle of the run only skips the write. Flags are taken as
 * read by any instruction not listed in jit_flag_use, and as live after
 * any instruction that can leave. s_jit_dead: the flags of the instruction
 * being translated that are dead (kJitFlag*). 0 is the reference. */
#ifndef SNESRECOMP_JIT_DEAD_FLAGS
#define SNESRECOMP_JIT_DEAD_FLAGS 1
#endif
enum { kJitFlagNZ = 1, kJitFlagC = 2, kJitFlagV = 4, kJitFlagAll = 7 };
static uint8_t s_jit_dead;
uint32_t g_jit816_deadflags[4];           /* (statistics, blocks made) N/Z, C and V writes left out; instructions that could have one */
#define JIT_C_LIVE (!(s_jit_dead & kJitFlagC))
static bool s_jit_cache;
static int jit_creg(int fs) {
    return fs == 17 ? JCA : fs == 18 ? JCX : fs == 19 ? JCY : (SNESRECOMP_JIT_NZ_REG && fs == 28) ? JCNZ :
           (SNESRECOMP_JIT_C_REG && fs == 29) ? JCC : -1;
}
static void jput(uint32_t w);
static void J_MFC1(int rt, int fs) {
    const int c = s_jit_cache ? jit_creg(fs) : -1;
    if (c >= 0) jput((uint32_t)c << 21 | (uint32_t)rt << 11 | 0x25u);   /* or rt, c, zero */
    else J_MFC1_RAW(rt, fs);
}
static void J_MTC1(int rt, int fs) {
    const int c = s_jit_cache ? jit_creg(fs) : -1;
    if (c >= 0) jput((uint32_t)rt << 21 | (uint32_t)c << 11 | 0x25u);   /* or c, rt, zero */
    else J_MTC1_RAW(rt, fs);
}
#define J_DMFC1(rt, fs) jput(0x44200000u | (uint32_t)(rt) << 16 | (uint32_t)(fs) << 11)
#define J_DMTC1(rt, fs) jput(0x44a00000u | (uint32_t)(rt) << 16 | (uint32_t)(fs) << 11)
static void jli(int t, uint32_t v) {
    if (v < 0x10000u) { J_ORI(t, JZERO, (int)v); return; }
    J_LUI(t, (int)(v >> 16));
    if (v & 0xffffu) J_ORI(t, t, (int)(v & 0xffffu));
}
static void jjal(void *fn) { jput(3u << 26 | (((uint32_t)(uintptr_t)fn >> 2) & 0x03ffffffu)); }
static void jj(uint32_t word) { jput(2u << 26 | ((((uint32_t)(uintptr_t)&s_jit_code[word]) >> 2) & 0x03ffffffu)); }
/* The address of a global, as base register JAT and a 16-bit offset. */
#ifndef SNESRECOMP_JIT_BASE_REG
#define SNESRECOMP_JIT_BASE_REG 1
#endif
static int s_jb = 1;          /* the base register the last jaddr gave (JAT or JS7) */
#define JB s_jb
static uint32_t s_jit_base;   /* what s7 holds in a block: the address of a global among those blocks use */
static int jaddr_at(const void *p) {
    const uint32_t a = (uint32_t)(uintptr_t)p;
    const int lo = (int16_t)(a & 0xffffu);
    J_LUI(JAT, (int)(((a - (uint32_t)lo) >> 16) & 0xffffu));
    s_jb = JAT;
    return lo;
}
/* The same, by the block's base register (s7 = s_jit_base, set on the way
 * in) when the global is within reach of it: no instruction at all. The
 * base to use is JB, until the next jaddr. */
static int jaddr(const void *p) {
    const int32_t d = (int32_t)((uint32_t)(uintptr_t)p - s_jit_base);
    if (SNESRECOMP_JIT_BASE_REG && s_jit_base && d >= -32768 && d <= 32767) { s_jb = JS7; return (int)d; }
    return jaddr_at(p);
}

static void jjal_code(uint32_t word) { jput(3u << 26 | ((((uint32_t)(uintptr_t)&s_jit_code[word]) >> 2) & 0x03ffffffu)); }
/* A read through the shared routines: v1 = the bus latch for a slow access
 * (the instruction's last fetched byte, its address above it), a0/a1 from
 * rlo/rhi. */
static void jit_read(bool byte, int rlo, int rhi, uint32_t last_adr, uint8_t last_byte) {
    jli(JV1, (last_adr & 0xFFFFFFu) << 8 | last_byte);
    if (!byte) J_MOVE(JA1, rhi);
    jjal_code(byte ? s_jit_rd8 : s_jit_rd16);
    J_MOVE(JA0, rlo);
}

/* Branches inside a block, to labels bound later. */
enum { kJitLabels = 160, kJitFix = 200 };
static int32_t s_jit_label[kJitLabels];
static int s_jit_nlabels;
static struct { uint32_t at; int label; } s_jit_fix[kJitFix];
static int s_jit_nfix;
static int jlabel(void) {
    if (s_jit_nlabels >= kJitLabels) { s_jit_full = true; return 0; }
    s_jit_label[s_jit_nlabels] = -1;
    return s_jit_nlabels++;
}
static void jbind(int l) { s_jit_label[l] = (int32_t)s_jit_n; }
static void jbr(int op, int rs, int rt, int l) {   /* BEQ 4, BNE 5; the caller emits the delay slot */
    if (s_jit_nfix >= kJitFix) { s_jit_full = true; return; }
    s_jit_fix[s_jit_nfix].at = s_jit_n; s_jit_fix[s_jit_nfix].label = l; s_jit_nfix++;
    jI(op, rs, rt, 0);
}
static void jfix_all(void) {
    if (s_jit_full) return;   /* (words were dropped: a branch's place may be past the room, in the next piece) */
    for (int i = 0; i < s_jit_nfix; i++) {
        const int32_t to = s_jit_label[s_jit_fix[i].label];
        if (to < 0) { s_jit_full = true; continue; }
        s_jit_code[s_jit_fix[i].at] |= (uint32_t)(to - (int32_t)s_jit_fix[i].at - 1) & 0xffffu;
    }
}

/* Bus calls from a block: the functions interp816 reaches the bus through. */
/* SNESRECOMP_JIT_IO_KEEP_EVENT=1: an access outside RAM and ROM walks the
 * beam to now and drops the cached event times (bridge_beam_catchup), so
 * the block leaves after the instruction and the lean loop settles and
 * works them out again. For a register that cannot move an event the times
 * are still right after the access: they are kept, and the block goes on.
 * Kept only when all of this holds:
 *   - both times were known before the access and are unknown after it;
 *   - the register is on the list below (jit_io_quiet);
 *   - no IRQ is latched, and the walk to now has not reached the beam's
 *     event (the same two tests as SNESRECOMP_PORT_REPLAY_KEEP_EVENT).
 * A time kept too early is harmless (the settle tests each thing that may
 * be due for itself); one kept too late would not be, which is why the
 * list names what is known not to move anything and leaves the rest out:
 *   the PPU's $2100-$213F but $2133 (overscan moves the blank's first line),
 *   writes to the sound ports (reads leave: the port-poll learner counts on
 *   a block leaving after one), the WRAM port, the multiplier and divider,
 *   reads of $4212 and $4214-$421F, and the DMA channels' registers.
 * Not on it: $4016/$4017, $4200, $4201, $4207-$420D, $4210, $4211, and
 * everything outside $2100-$437F (cartridge RAM, coprocessors).
 * 0 is the reference (every such access ends the slice). */
#ifndef SNESRECOMP_JIT_IO_KEEP_EVENT
#define SNESRECOMP_JIT_IO_KEEP_EVENT 0
#endif
uint32_t g_jit816_dense_kind[7];          /* (statistics) dense instructions translated: fixed address, its read-modify-write, indexed, indexed read-modify-write, push, pull; [6] pointers read dense (their instructions' data accesses are general) */
uint32_t g_jit816_bothctx;                /* (statistics) blocks entered under both values of the dense bit */
uint32_t g_jit816_iokeep[2];              /* (N64_JIT_REPORT) register accesses from a block: event times kept, dropped */
static inline int jit_io_quiet(uint32_t adr, int write) {
#if defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 6   /* (a deliberate error, never in a real build: every register taken as quiet) */
    (void)adr; (void)write; return 1;
#endif
    const uint32_t bank = (adr >> 16) & 0xffu, a = adr & 0xffffu;
    if (!(bank < 0x40u || (bank >= 0x80u && bank < 0xC0u))) return 0;
    if (a >= 0x2100u && a <= 0x213Fu) return a != 0x2133u;
    if (a >= 0x2140u && a <= 0x217Fu) return write;
    if (a >= 0x2180u && a <= 0x2183u) return 1;
    if (a >= 0x4202u && a <= 0x4206u) return 1;
    if (a == 0x4212u || (a >= 0x4214u && a <= 0x421Fu)) return !write;
    if (a >= 0x4300u && a <= 0x437Fu) return 1;
    return 0;
}
#if SNESRECOMP_JIT_IO_KEEP_EVENT
#define JIT_IO_BEGIN() bridge_jit_line_charge(); const uint64_t be_ = s_beam_next_event, le_ = s_lean_event
#ifdef N64_JIT_REPORT
#define JIT_IO_NOTE(k_) (g_jit816_iokeep[k_]++)
#else
#define JIT_IO_NOTE(k_) ((void)0)
#endif
#define JIT_IO_END(quiet_) do { \
        if (!s_lean_event && !s_beam_next_event && be_ && le_) { \
            if ((quiet_) && !g_snes->inIrq && g_master_cycles < be_) { s_beam_next_event = be_; s_lean_event = le_; JIT_IO_NOTE(0); } \
            else JIT_IO_NOTE(1); \
        } \
        bridge_jit_event_update(); } while (0)
#else
#define JIT_IO_BEGIN() bridge_jit_line_charge()
#define JIT_IO_END(quiet_) bridge_jit_event_update()
#endif
static uint32_t jit_rd8(uint32_t adr) {
    JIT_IO_BEGIN();
#if SNESRECOMP_JIT_REG_DIRECT
    const uint32_t v = bridge_adr_is_reg(adr) ? bridge_reg_read(s_jit_cpu, adr) : bridge_bus_read(s_jit_cpu, adr);
#else
    const uint32_t v = bridge_bus_read(s_jit_cpu, adr);
#endif
    JIT_IO_END(jit_io_quiet(adr, 0));
    return v;
}
static uint32_t jit_rd16(uint32_t lo, uint32_t hi) {
    uint16_t v;
    JIT_IO_BEGIN();
    uint32_t r;
    if (bridge_bus_read_word(s_jit_cpu, lo, hi, &v)) r = v;
    else {
        const uint32_t b = bridge_bus_read(s_jit_cpu, lo);
        r = b | (uint32_t)bridge_bus_read(s_jit_cpu, hi) << 8;
    }
    JIT_IO_END(jit_io_quiet(lo, 0) && jit_io_quiet(hi, 0));
    return r;
}
static void jit_wr8(uint32_t adr, uint32_t v) {
    JIT_IO_BEGIN();
#if SNESRECOMP_JIT_REG_DIRECT
    if (bridge_adr_is_reg(adr)) bridge_reg_write(s_jit_cpu, adr, (uint8_t)v);
    else
#endif
    bridge_bus_write(s_jit_cpu, adr, (uint8_t)v);
    JIT_IO_END(jit_io_quiet(adr, 1));
}
static void jit_wr16(uint32_t lo, uint32_t hi, uint32_t v) {
    JIT_IO_BEGIN();
    if (!bridge_bus_write_word(s_jit_cpu, lo, hi, (uint16_t)v, false)) {
        bridge_bus_write(s_jit_cpu, lo, (uint8_t)v);
        bridge_bus_write(s_jit_cpu, hi, (uint8_t)(v >> 8));
    }
    JIT_IO_END(jit_io_quiet(lo, 1) && jit_io_quiet(hi, 1));
}

static void jit_wr16r(uint32_t lo, uint32_t hi, uint32_t v) {   /* a read-modify-write's write-back: high byte first */
    JIT_IO_BEGIN();
    bridge_bus_write(s_jit_cpu, hi, (uint8_t)(v >> 8));
    bridge_bus_write(s_jit_cpu, lo, (uint8_t)v);
    JIT_IO_END(jit_io_quiet(lo, 1) && jit_io_quiet(hi, 1));
}
/* The time left has run out at a step's end (the clock is out). 1: only a
 * refresh line was due; it is charged and s_lean_event is the next event,
 * as the lean loop's settle would have left them. 0: anything else. */
static uint32_t jit_soft(void) {
    if (!s_lean_event || g_snes->inIrq || !g_refresh_charged_upto || g_refresh_phase >= 1364u ||
        g_master_cycles >= s_beam_next_event ||
        (s_jit_soft_autoq && s_lle_master_deadline && g_master_cycles >= s_lle_master_deadline) ||
        BRIDGE_APU_FLUSH_DUE(s_jit_soft_thresh)) { g_jit816_soft[1]++; return 0; }
    snes_refresh_charge_inline(g_master_cycles);
    g_coprocessor_master_cycles = g_master_cycles;
    if (!g_refresh_charged_upto || g_refresh_phase >= 1364u) { g_jit816_soft[1]++; return 0; }
    uint64_t ev = s_beam_next_event;
    const uint64_t line = g_refresh_charged_upto + (1364u - g_refresh_phase);
    if (line < ev) ev = line;
    if (s_jit_soft_autoq && s_lle_master_deadline && s_lle_master_deadline < ev) ev = s_lle_master_deadline;
    uint64_t spc_at = s_jit_soft_thresh;
#if SNESRECOMP_LLE_APU_FLUSH_READY
    if ((uint64_t)(SNESRECOMP_LLE_APU_FLUSH_READY) > spc_at && bridge_apu_guest_time_ready())
        spc_at = (uint64_t)(SNESRECOMP_LLE_APU_FLUSH_READY);
#endif
    const uint64_t spc = s_apu_pending_master >= spc_at ? 0 : g_master_cycles + (spc_at - s_apu_pending_master);
    if (spc < ev) ev = spc;
    if (g_master_cycles >= ev) { g_jit816_soft[1]++; return 0; }   /* (due with the charge made: the settle's, which finds it made) */
    s_lean_event = ev;
    g_jit816_soft[0]++;
    return 1;
}
static uint32_t jit_ptr24(uint32_t a0, uint32_t a1, uint32_t a2) {   /* [dp]: the 24-bit pointer */
    return jit_rd16(a0, a1) | jit_rd8(a2) << 16;
}

/* A block's stack frame (set up on the way in). */
enum { FRAME = 192, F_RA2 = 40, F_RA3 = 144, F_T0 = 128, F_T1 = 136, F_RA4 = 152, F_BM = 160, F_LAPS = 168, F_RMW = 176 };   /* 0-39: the called C functions' argument area; 40: a routine's return address */
/* SNESRECOMP_JIT_BLOCK_TIME (docs/n64/CPU_REDESIGN.md step 1b, parts 2 and
 * 3): a block's time, tested on the way in.
 * 2: an instruction that cannot reach C (no bus access, or a dense form at
 *    a fixed or indexed address) does not test the time after itself. What
 *    makes that safe is tested before the run of such instructions it
 *    belongs to: every instruction has a bound -- the most clocks the
 *    untested instructions from it on can take, up to the next one that
 *    tests (0 for one that tests itself), each access at its dearest (12)
 *    -- and the run is entered only with more time than that left before
 *    the event. Entered from C (jit816_run) or from another block (the
 *    chained exit), the bound is kept with the instruction's entry
 *    (JitEntry.n, bits 0-11, in units of 2 clocks) and its chain slot (the
 *    arith word, bits 4-15); entered from the instruction before, or by a
 *    branch inside the block, that instruction's own test is "more time
 *    than the bound of what follows" where it was "any time". Without the
 *    time, the block is left and the lean loop interprets up to the event.
 *    An instruction that can reach C keeps its test because a C bus
 *    function may drop the event (a register that can move one, DMA); the
 *    test then leaves. The pauses of SNESRECOMP_JIT_LAZY_REFRESH need no
 *    allowance: what a block counts down to has them taken out already.
 *    (The first form bounded the whole of the block from the instruction
 *    entered at: up to 32 instructions, so any event within a couple of
 *    thousand clocks sent the block to the interpreter -- 247 instructions
 *    a frame interpreted in Pitfall's loading where 2 were.)
 * 1: the bounds and the tests on the way in, with every instruction still
 *    testing for itself (so a wrong bound cannot show).
 * 0 is the reference. */
#ifndef SNESRECOMP_JIT_BLOCK_TIME
#define SNESRECOMP_JIT_BLOCK_TIME 2
#endif
enum { kJitBoundMask = 0xfff, kJitBoundUnit = 2, kJitAccessMax = 12 };
uint32_t g_jit816_bt[4];                  /* (statistics) entries from C turned away: no event known, the event due, within the bound; [3] of the last, the bound 0 */
#if SNESRECOMP_JIT_BLOCK_TIME && SNESRECOMP_JIT_SOFT_REFRESH
#error "SNESRECOMP_JIT_BLOCK_TIME is not for SNESRECOMP_JIT_SOFT_REFRESH (use SNESRECOMP_JIT_LAZY_REFRESH)"
#endif
#if SNESRECOMP_JIT_LAZY_REFRESH && SNESRECOMP_JIT_SOFT_REFRESH
#error "SNESRECOMP_JIT_LAZY_REFRESH replaces SNESRECOMP_JIT_SOFT_REFRESH: not both"
#endif
/* What a block counts down to: the lean loop's event, or with
 * SNESRECOMP_JIT_LAZY_REFRESH the same less the refresh pauses before it. */
#define JIT_EVENT_ADR (SNESRECOMP_JIT_LAZY_REFRESH ? (const void *)&s_jit_event : (const void *)&s_lean_event)
static void jit_syncout_body(void) {   /* (t0-t3) */
    { const int lo = jaddr(JIT_EVENT_ADR); J_LD(JT0, lo, JB); }
    J_DSUBU(JT0, JT0, JR);                 /* the clock now */
    if (kJitBias) jI(25, JT0, JT0, -kJitBias);
    J_DMFC1(JT1, FMC);
    J_DSUBU(JT2, JT0, JT1);                /* since it was last written */
    J_DMTC1(JT0, FMC);
    J_DMTC1(JT0, FCMC);
    { const int lo = jaddr(&s_apu_pending_master); J_LD(JT3, lo, JB); J_DADDU(JT3, JT3, JT2); J_SD(JT3, lo, JB); }
}
static void jit_spill_axy(void) {      /* the FPU registers from their copies */
    if (!SNESRECOMP_JIT_AXY_REGS) return;
    J_MTC1_RAW(JCA, FA); J_MTC1_RAW(JCX, FX); J_MTC1_RAW(JCY, FY);
    if (SNESRECOMP_JIT_NZ_REG) J_MTC1_RAW(JCNZ, 28);
    if (SNESRECOMP_JIT_C_REG) J_MTC1_RAW(JCC, 29);
}
static void jit_syncin(void) {         /* (t0, t1) */
    { const int lo = jaddr(JIT_EVENT_ADR); J_LD(JT0, lo, JB); }
    J_DMFC1(JT1, FMC);
    J_DSUBU(JR, JT0, JT1);
    if (kJitBias) jI(25, JR, JR, -kJitBias);   /* (daddiu) */
    if (SNESRECOMP_JIT_AXY_REGS && SNESRECOMP_JIT_NZ_REG) J_MFC1_RAW(JCNZ, 28);   /* (N/Z's copy: see SNESRECOMP_JIT_NZ_REG) */
}
#if SNESRECOMP_JIT_EVICT
static void jit_layout_reset(void);
#endif
#if SNESRECOMP_JIT_CHAIN
/* The chaining code at the end of the shared exit (see SNESRECOMP_JIT_CHAIN).
 * A function of its own, out of line: inside jit816_flush it made that
 * function outgrow its slot in the code layout. */
static __attribute__((noinline)) void jit_emit_chain(void) {
        {   /* t5: -1 the event, -2 the block's end, else the target; t8 = the next pc, t4 = this instruction's, t2 = the bank */
            const int lno = jlabel();
#ifdef N64_JIT_REPORT   /* why a block was not chained to: a label a reason, counted in g_jit816_nochain */
            int lr[7]; for (int q = 0; q < 7; q++) lr[q] = jlabel();
#define CH_NO(q) lr[q]
#else
#define CH_NO(q) lno
#endif
            J_ADDIU(JT0, JT5, 1);
            jbr(4, JT0, JZERO, CH_NO(0));                    /* the event: the lean loop's */
            J_ANDI(JT8, JT8, 0xffff);
#if !(SNESRECOMP_JIT_CHAIN_BACK && SNESRECOMP_LEAN_BACK_LAPS > 0)
            J_SLTU(JT0, JT4, JT8);
            jbr(4, JT0, JZERO, CH_NO(1));                    /* not forward: a loop head is the lean loop's to judge */
            J_NOP();
#endif
            if (kJitBias) jbr(1, JR, JZERO, CH_NO(2)); else jbr(6, JR, JZERO, CH_NO(2));   /* the event is due (blez; bltz with the bias) */
            J_NOP();
            { const int lo = jaddr_at(&s_jit_chain_room); J_LW(JT0, lo, JAT); }
            J_SLT(JT0, JS1, JT0);
            jbr(4, JT0, JZERO, CH_NO(3));                    /* the step cap is near */
            J_MFC1_RAW(JT1, FPMX);
            J_SRL(JT3, JT1, 4); J_ANDI(JT3, JT3, 3); J_SLL(JT3, JT3, 24);
            J_MFC1_RAW(JT6, FD); J_ANDI(JT6, JT6, 0xff); J_SLTU(JT6, JZERO, JT6); J_SLL(JT6, JT6, 26);
            J_OR(JT3, JT3, JT6); J_OR(JT3, JT3, JT2); J_OR(JT3, JT3, JT8);
            J_LUI(JT6, 0x8000); J_OR(JT3, JT3, JT6);   /* the next block's key */
#if SNESRECOMP_JIT_DENSE
            /* The dense forms' context, as jit816_run works it out: D = 0, plain
             * WRAM stores (as sampled when the run began), and a data bank that
             * shows WRAM's first 8 KB ($00-$3F, $80-$BF: bit 6 clear; or $7E). */
            J_MFC1_RAW(JT6, FD); J_ANDI(JT6, JT6, 0xffff); J_SLTIU(JT6, JT6, 1);
            { const int lo = jaddr_at(&s_jit_store_ok); J_LBU(JT7, lo, JAT); }
            J_SLTU(JT7, JZERO, JT7); J_AND(JT6, JT6, JT7);
            J_MFC1_RAW(JT7, FDB); J_ANDI(JT7, JT7, 0xff);
            J_ANDI(JT0, JT7, 0x40); J_SLTIU(JT0, JT0, 1);
            J_XORI(JT7, JT7, 0x7e); J_SLTIU(JT7, JT7, 1);
            J_OR(JT0, JT0, JT7); J_AND(JT6, JT6, JT0);
            J_SLL(JT6, JT6, 27); J_OR(JT3, JT3, JT6);
#endif
            if (SNESRECOMP_JIT_CHAIN_HASH) { J_SRL(JT6, JT8, 8); J_XOR(JT6, JT6, JT8); J_ANDI(JT6, JT6, kJitChain - 1); }
            else J_ANDI(JT6, JT8, kJitChain - 1);
            J_SLL(JT6, JT6, 4);
            { const int lo = jaddr_at(s_jit_chain); J_ADDU(JAT, JAT, JT6);
              J_LW(JT6, lo, JAT); J_LW(JT9, lo + 4, JAT); J_LW(JT7, lo + 8, JAT); J_LW(JT0, lo + 12, JAT);
            { const int lhit = jlabel();
              jbr(4, JT6, JT3, lhit);                         /* beq: a block the lean loop has entered at this key */
              J_OR(JT6, JT2, JT8);
              { const int lo2 = jaddr_at(&s_jit_chain_want); J_SW(JT3, lo2, JAT); }   /* not there: jit816_run is to put it there */
              jbr(4, JZERO, JZERO, CH_NO(4));
              J_NOP();
              jbind(lhit);
              if (SNESRECOMP_JIT_STEP_RUN) { J_SRL(JT3, JT0, 4); J_ANDI(JT3, JT3, 31); }   /* what the entry skips of its run (taken off below) */
#if SNESRECOMP_JIT_RING
              /* The slot's use mark (the upper half of its last word; jit_chain_harvest): the
               * block is being run from here, where no C function sees it. One store, to the
               * line just read; s7 holds a constant whose lower half is not 0 (else two). */
              if (s_jit_base & 0xffffu) J_SH(JS7, lo + 12, JAT);
              else { J_ORI(JT6, JZERO, 1); J_SH(JT6, lo + 12, JAT); J_OR(JT6, JT2, JT8); }
#endif
#if SNESRECOMP_JIT_BLOCK_TIME
              /* Time for the block from the instruction entered at: more left than its bound
               * (the slot's last word, bits 4-15, in units of 2). t3 and t5 are free here. */
              if (SNESRECOMP_JIT_STEP_RUN) J_SLT(JT5, JZERO, JR);   /* (the draft's bound is 0; t3 is kept for the entry's skip) */
              else {
              J_SRL(JT3, JT0, 4); J_ANDI(JT3, JT3, kJitBoundMask); J_SLL(JT3, JT3, 1);
              if (kJitBias) jI(9, JT3, JT3, -kJitBias);    /* (JR carries the bias) */
              J_SLT(JT5, JT3, JR);
              }
              jbr(4, JT5, JZERO, CH_NO(2));
              J_NOP();
#endif
            } }
            J_SRL(JT6, JT6, kCpuFastMapPageShift); J_SLL(JT6, JT6, 2);
            { const int lo = jaddr_at(g_cpu_fast_read_page); J_ADDU(JAT, JAT, JT6); J_LW(JT6, lo, JAT); }
            jbr(5, JT6, JT7, CH_NO(5));                      /* the page is not where the block was made from */
            J_ANDI(JT1, JT1, 8);
            J_AND(JT0, JT0, JT1);
            jbr(5, JT0, JZERO, CH_NO(6));                    /* decimal mode and ADC/SBC: the interpreter's */
#if SNESRECOMP_JIT_CHAIN_BACK && SNESRECOMP_LEAN_BACK_LAPS > 0
            J_SLTU(JT0, JT4, JT8);                           /* (the delay slot) */
            { const int lfwd = jlabel(), lsame = jlabel();
              jbr(5, JT0, JZERO, lfwd);                       /* forward */
              J_OR(JT6, JT2, JT8);                            /* the address arrived at */
#if SNESRECOMP_PORT_POLL_REPLAY
              { const int lo = jaddr_at(&s_port_head_mask); J_LW(JT0, lo, JAT); }
              jR(JT6, JT0, JT0, 0, 6);                        /* srlv t0, t0, t6 */
              J_ANDI(JT0, JT0, 1);
              jbr(5, JT0, JZERO, CH_NO(1));                   /* (maybe) a port poll's head: the big loop's */
#endif
              J_LUI(JT1, 0x9E37);
              J_ORI(JT1, JT1, 0x79B1);
              jR(JT6, JT1, 0, 0, 0x19);                       /* multu t6, t1 */
              jR(0, 0, JT1, 0, 0x12);                         /* mflo t1 */
              J_ANDI(JT0, JCA, 0xffff); J_XOR(JT1, JT1, JT0);
              J_ANDI(JT0, JCX, 0xffff); J_SLL(JT0, JT0, 8); J_XOR(JT1, JT1, JT0);
              J_ANDI(JT0, JCY, 0xffff); J_SLL(JT0, JT0, 16); J_XOR(JT1, JT1, JT0);   /* the arrival's mark, as bridge_lean_back_ok makes it */
              J_SRL(JT0, JT6, 4); J_XOR(JT0, JT0, JT6); J_ANDI(JT0, JT0, 15); J_SLL(JT0, JT0, 3);
              { const int lo = jaddr_at(s_lean_back); J_ADDU(JAT, JAT, JT0);
                J_LW(JT0, lo, JAT); J_LW(JT7, lo + 4, JAT);
                jbr(4, JT0, JT1, lsame);
                J_NOP();
                J_SW(JT1, lo, JAT);                           /* another state: progress */
                jbr(4, JZERO, JZERO, lfwd);
                J_SW(JZERO, lo + 4, JAT);
                jbind(lsame);
                J_SLTIU(JT0, JT7, SNESRECOMP_LEAN_BACK_LAPS);
                jbr(4, JT0, JZERO, CH_NO(1));                 /* the same state again and again: a wait, the big loop's to see */
                J_ADDIU(JT7, JT7, 1);
                J_SW(JT7, lo + 4, JAT); }
              jbind(lfwd); }
#endif
            J_ORI(JT0, JZERO, kJitLaps);
            J_SD(JT0, F_LAPS, JSP);
#ifdef N64_JIT_REPORT
            { const int lo = jaddr_at(&g_jit816_chained); J_LW(JT0, lo, JAT); J_ADDIU(JT0, JT0, 1); J_SW(JT0, lo, JAT); }
#endif
            J_JR(JT9);
            if (SNESRECOMP_JIT_STEP_RUN) J_SUBU(JS1, JS1, JT3); else J_NOP();
#ifdef N64_JIT_REPORT
            for (int q = 0; q < 7; q++) {
                jbind(lr[q]);
                { const int lo = jaddr_at(&g_jit816_nochain[q]); J_LW(JT0, lo, JAT); J_ADDIU(JT0, JT0, 1); J_SW(JT0, lo, JAT); }
                if (q < 6) { jbr(4, JZERO, JZERO, lno); J_NOP(); }
            }
#endif
#undef CH_NO
            jbind(lno);
        }
}
#endif
uint32_t g_jit816_nested;                 /* a block asked for while another was running (nothing is made then) */
#ifdef N64_JIT_EXITS
/* Why jit816_run ran nothing: 0 nothing translatable starts there, 1 a first
 * visit (or the first-visit table's slot taken by another address since), 2 a
 * run nested in another, 3 the buffer held (full of code that runs), 4 made
 * but no room or the translation failed, 5 another page or the room left, 6
 * decimal mode, 7 no time for the block. */
uint32_t g_jit816_why0[8];
#define JIT_WHY0(k) (g_jit816_why0[k]++)
#else
#define JIT_WHY0(k) ((void)0)
#endif
static void jit816_flush(void) {
    /* (the draft: the cartridge's bus address is kept only for the SA-1, which reads it) */
    s_jit_busadr = !SNESRECOMP_HLE_DRAFT || !g_snes || !g_snes->cart || cart_has_sa1(g_snes->cart);
    memset(s_jit_ent, 0, sizeof s_jit_ent);
    jit_chain_clear();
    for (unsigned i = 0; i < kJitSeen; i++)   /* (blocks translated before stay known) */
        if ((s_jit_seen[i] & 0x60000000u) != 0x20000000u) s_jit_seen[i] = 0;
    s_jit_nent = 0;
    s_jit_n = 0;
    s_jit_limit = kJitCodeWords;
    s_jit_nlabels = 0; s_jit_nfix = 0;   /* (the shared routines' labels: fixed at the end) */
    s_jit_full = false;
    s_jit_memsel = g_memsel;
    g_jit816_stats[4]++;
    /* The way in and out, shared by every block. */
    s_jit_base = 0;
    J_ADDIU(JSP, JSP, -FRAME);
    J_SD(JRA, 120, JSP); J_SD(JS0, 112, JSP); J_SD(JS1, 104, JSP); J_SD(JS2, 96, JSP);
    J_SD(JS3, 88, JSP); J_SD(JS4, 80, JSP); J_SD(JS5, 72, JSP); J_SD(JS6, 64, JSP); J_SD(JS7, 56, JSP);
    J_SD(JS8, 48, JSP);
    J_LUI(JS7, (int)(((uint32_t)(uintptr_t)&s_interp_bus_master >> 16) & 0xffffu));
    J_ORI(JS7, JS7, (int)((uint32_t)(uintptr_t)&s_interp_bus_master & 0xffffu));
    s_jit_base = (uint32_t)(uintptr_t)&s_interp_bus_master;   /* (from here on) */
    jit_syncin();
    J_ORI(JT0, JZERO, kJitLaps);
    J_SD(JT0, F_LAPS, JSP);
    if (SNESRECOMP_JIT_AXY_REGS) { J_MFC1_RAW(JCA, FA); J_MFC1_RAW(JCX, FX); J_MFC1_RAW(JCY, FY); }
    if (SNESRECOMP_JIT_C_REG) J_MFC1_RAW(JCC, 29);
    J_JR(JA0);
    if (SNESRECOMP_JIT_STEP_RUN) J_SUBU(JS1, JZERO, JA2);   /* (the part of the run the entry skips: see SNESRECOMP_JIT_STEP_RUN) */
    else J_MOVE(JS1, JZERO);
    s_jit_epilogue = s_jit_n;
    J_MOVE(JV0, JS1);
    J_LD(JRA, 120, JSP); J_LD(JS0, 112, JSP); J_LD(JS1, 104, JSP); J_LD(JS2, 96, JSP);
    J_LD(JS3, 88, JSP); J_LD(JS4, 80, JSP); J_LD(JS5, 72, JSP); J_LD(JS6, 64, JSP); J_LD(JS7, 56, JSP);
    J_LD(JS8, 48, JSP);
    J_JR(JRA);
    J_ADDIU(JSP, JSP, FRAME);
    /* The clock out (see JR): g_master_cycles = event - JR, the
     * coprocessors' clock with it, the SPC's pending time by the difference. */
    s_jit_syncout = s_jit_n;
    jit_syncout_body();
    J_JR(JRA);
    J_NOP();
    /* The C bus functions: the clock out before, JR again after. */
    { void *const fns[JC_N] = { (void *)jit_wr8, (void *)jit_wr16, (void *)jit_wr16r, (void *)jit_rd8, (void *)jit_rd16, (void *)jit_ptr24, (void *)jit_soft };
      for (int k = 0; k < JC_N; k++) {
        s_jit_c[k] = s_jit_n;
        J_SD(JRA, F_RA2, JSP);
        jit_syncout_body();
        jit_spill_axy();
        jjal(fns[k]);
        J_NOP();
        jit_syncin();
        J_LD(JRA, F_RA2, JSP);
        J_JR(JRA);
        J_NOP();
      } }
    /* The stores (see s_jit_st8). They use t6-t9 and at. v1 = the bus
     * latch a slow store must find (the instruction's last fetched byte, its
     * address above it; 0: leave the latch), t5 = the instruction's length,
     * from which and v1 its pc for the write log's two globals (0: leave
     * them). A fast store adds its
     * speed to s4; a slow one adds what the C function put on
     * s_interp_bus_master and leaves that as it found it. */
    for (int word = 0; word < 2; word++) {
        if (word) s_jit_st16 = s_jit_n; else s_jit_st8 = s_jit_n;
        const int lslow = jlabel(), l1 = jlabel(), l2 = jlabel();
        J_SRL(JT8, JA0, kCpuFastMapPageShift);
        { const int lo = jaddr_at(g_cpu_fast_page_kind); J_ADDU(JAT, JAT, JT8); J_LBU(JT9, lo, JAT); }
        J_ADDIU(JT9, JT9, -(int)kCpuFastMapWram);
        J_SLTIU(JT9, JT9, 2);                              /* WRAM or its low mirror */
        { const int lo = jaddr(&s_jit_store_ok); J_LBU(JT6, lo, JB); }
        J_AND(JT9, JT9, JT6);
        if (!SNESRECOMP_JIT_FAST_STORE) J_MOVE(JT9, JZERO);
        jbr(4, JT9, JZERO, lslow);
        J_NOP();
        if (!word) {
            J_SLL(JT9, JT8, 2);
            { const int lo = jaddr_at(g_cpu_fast_read_page); J_ADDU(JAT, JAT, JT9); J_LW(JT9, lo, JAT); }
            J_ANDI(JT6, JA0, 0x1fff);
            J_ADDU(JT9, JT9, JT6);
            J_SB(JA1, 0, JT9);
            if (JIT_TIME) { const int lo = jaddr_at(s_jit_speed); J_ADDU(JAT, JAT, JT8); J_LBU(JT8, lo, JAT); }
            if (JIT_TIME) J_ADDU(JS4, JS4, JT8);
            if (JIT_LATCH) { const int lo = jaddr(&g_open_bus); J_SB(JA1, lo, JB); }
            if (s_jit_busadr) {
            { const int lo = jaddr(&g_interp_bridge_write_epoch); J_LD(JT6, lo, JB); jI(25, JT6, JT6, 1); J_SD(JT6, lo, JB); }
            { const int lo = jaddr(&g_snes); J_LW(JT9, lo, JB); }
            J_LW(JT9, (int)offsetof(Snes, cart), JT9);
            J_JR(JRA);
            J_SW(JA0, (int)offsetof(Cart, cpuBusAddress), JT9);
            } else {
            const int lo = jaddr(&g_interp_bridge_write_epoch); J_LD(JT6, lo, JB); jI(25, JT6, JT6, 1);
            J_JR(JRA);
            J_SD(JT6, lo, JB);
            }
        } else {
            const int l3 = jlabel();
            J_SD(JRA, F_RA3, JSP);
            J_SD(JA1, F_T0, JSP);
            J_SD(JA2, F_T1, JSP);
            jbr(4, JT5, JZERO, l3);
            J_SRL(JT6, JV1, 8);                            /* (delay slot) the last byte's address */
            J_SUBU(JT6, JT6, JT5); J_ADDIU(JT6, JT6, 1);   /* the instruction's */
            { const int lo = jaddr(&g_interp_wlog_pc24); J_SW(JT6, lo, JB); }
            { const int lo = jaddr(&g_interp816_cur_pc); J_SW(JT6, lo, JB); }
            jbind(l3);
            J_MOVE(JT5, JZERO);
            jjal_code(s_jit_st8);
            J_MOVE(JA1, JA2);                              /* the low byte (to the low address in a0) */
            J_LD(JA0, F_T0, JSP);
            J_LD(JA1, F_T1, JSP);
            J_MOVE(JV1, JZERO);
            J_MOVE(JT5, JZERO);
            jjal_code(s_jit_st8);
            J_SRL(JA1, JA1, 8);
            J_LD(JRA, F_RA3, JSP);
            J_JR(JRA);
            J_NOP();
        }
        jbind(lslow);
        J_SD(JRA, F_RA4, JSP);
        jbr(4, JV1, JZERO, l1);
        J_NOP();
        { const int lo = jaddr(&g_open_bus); J_SB(JV1, lo, JB); }
        J_SRL(JT6, JV1, 8);
        { const int lo = jaddr(&g_snes); J_LW(JT9, lo, JB); }
        J_LW(JT9, (int)offsetof(Snes, cart), JT9);
        J_SW(JT6, (int)offsetof(Cart, cpuBusAddress), JT9);
        jbind(l1);
        jbr(4, JT5, JZERO, l2);
        J_SRL(JT6, JV1, 8);
        J_SUBU(JT6, JT6, JT5); J_ADDIU(JT6, JT6, 1);
        { const int lo = jaddr(&g_interp_wlog_pc24); J_SW(JT6, lo, JB); }
        { const int lo = jaddr(&g_interp816_cur_pc); J_SW(JT6, lo, JB); }
        jbind(l2);
        { const int lo = jaddr(&s_interp_bus_master); J_LD(JT6, lo, JB); }
        J_SD(JT6, F_BM, JSP);
        jjal_code(s_jit_c[word ? JC_WR16 : JC_WR8]);
        J_NOP();
        { const int lo = jaddr(&s_interp_bus_master); J_LD(JT6, lo, JB); J_LD(JT7, F_BM, JSP);
          if (JIT_TIME || !SNESRECOMP_JIT_C_REG) { J_DSUBU(JT6, JT6, JT7); J_ADDU(JS4, JS4, JT6); }   /* (s4 is the carry with SNESRECOMP_JIT_C_REG) */
          J_SD(JT7, lo, JB); }
        J_LD(JRA, F_RA4, JSP);
        J_JR(JRA);
        J_NOP();
    }
    /* Shared read routines. In: a0 (and a1 for a word's high byte) = the
     * address, v1 = the instruction's last fetched byte and its address
     * << 8 (the bus latch a slow access must find). Out: v0. A page of plain
     * RAM or ROM is read here, as bridge_bus_read's fast path does it: the
     * access's speed onto s4, the value into the open-bus latch, the
     * address into the cartridge's. Anything else goes to the C functions,
     * a word as a word (hardware register pairs are claimed whole). They
     * use t6-t9 and at; a C call clobbers the rest of the temporaries. */
    for (unsigned pgi = 0; pgi < kCpuFastMapPages; pgi++)
        s_jit_speed[pgi] = (uint8_t)cpu_region_speed_inline((uint32_t)pgi << kCpuFastMapPageShift);
    for (int word = 0; word < 2; word++) {
        if (word) s_jit_rd16 = s_jit_n; else s_jit_rd8 = s_jit_n;
        const uint32_t slow_br[2] = { 0, 0 }; (void)slow_br;
        uint32_t br0, br1 = 0;
        J_SRL(JT8, JA0, kCpuFastMapPageShift);
        J_SLL(JT9, JT8, 2);
        { const int lo = jaddr_at(g_cpu_fast_read_page); J_ADDU(JAT, JAT, JT9); J_LW(JT9, lo, JAT); }
        br0 = s_jit_n; jI(4, JT9, JZERO, 0);                 /* beqz: not a plain page */
        if (!word) {
            J_ANDI(JT6, JA0, 0x1fff);
            J_ADDU(JT9, JT9, JT6);
            if (!JIT_TIME && !JIT_LATCH && !s_jit_busadr) {
            J_JR(JRA);
            J_LBU(JV0, 0, JT9);
            } else {
            J_LBU(JV0, 0, JT9);
            if (JIT_TIME) { const int lo = jaddr_at(s_jit_speed); J_ADDU(JAT, JAT, JT8); J_LBU(JT8, lo, JAT); }
            if (JIT_TIME) J_ADDU(JS4, JS4, JT8);
            if (JIT_LATCH) { const int lo = jaddr(&g_open_bus); J_SB(JV0, lo, JB); }
            if (s_jit_busadr) {
            { const int lo = jaddr(&g_snes); J_LW(JT9, lo, JB); }
            J_LW(JT9, (int)offsetof(Snes, cart), JT9);
            J_JR(JRA);
            J_SW(JA0, (int)offsetof(Cart, cpuBusAddress), JT9);
            } else { J_JR(JRA); J_NOP(); }
            }
        } else {
            J_SRL(JT6, JA1, kCpuFastMapPageShift);
            J_SLL(JT7, JT6, 2);
            { const int lo = jaddr_at(g_cpu_fast_read_page); J_ADDU(JAT, JAT, JT7); J_LW(JT7, lo, JAT); }
            br1 = s_jit_n; jI(4, JT7, JZERO, 0);
            J_ANDI(JV0, JA0, 0x1fff);
            J_ADDU(JT9, JT9, JV0);
            J_LBU(JV0, 0, JT9);                              /* low byte */
            J_ANDI(JT9, JA1, 0x1fff);
            J_ADDU(JT7, JT7, JT9);
            J_LBU(JT7, 0, JT7);                              /* high byte */
            if (JIT_TIME) { const int lo = jaddr_at(s_jit_speed); J_ADDU(JT9, JAT, JT8); J_LBU(JT8, lo, JT9);
              J_ADDU(JT9, JAT, JT6); J_LBU(JT6, lo, JT9); }
            if (JIT_TIME) J_ADDU(JS4, JS4, JT8);
            if (JIT_TIME) J_ADDU(JS4, JS4, JT6);
            if (JIT_LATCH) { const int lo = jaddr(&g_open_bus); J_SB(JT7, lo, JB); }
            J_SLL(JT7, JT7, 8);
            if (s_jit_busadr) {
            J_OR(JV0, JV0, JT7);
            { const int lo = jaddr(&g_snes); J_LW(JT9, lo, JB); }
            J_LW(JT9, (int)offsetof(Snes, cart), JT9);
            J_JR(JRA);
            J_SW(JA1, (int)offsetof(Cart, cpuBusAddress), JT9);
            } else { J_JR(JRA); J_OR(JV0, JV0, JT7); }
        }
        /* slow: the latch, then the C function; its accesses' speed is in
         * s_interp_bus_master. */
        s_jit_code[br0] |= (s_jit_n - br0 - 1) & 0xffffu;
        if (word) s_jit_code[br1] |= (s_jit_n - br1 - 1) & 0xffffu;
        J_SD(JRA, F_RA2, JSP);
        { const int lo = jaddr(&g_open_bus); J_SB(JV1, lo, JB); }
        J_SRL(JT6, JV1, 8);
        { const int lo = jaddr(&g_snes); J_LW(JT9, lo, JB); }
        J_LW(JT9, (int)offsetof(Snes, cart), JT9);
        J_SW(JT6, (int)offsetof(Cart, cpuBusAddress), JT9);
        { const int lo = jaddr(&s_interp_bus_master); J_SD(JZERO, lo, JB); }
        jit_syncout_body();
        jit_spill_axy();
        jjal(word ? (void *)jit_rd16 : (void *)jit_rd8);
        J_NOP();
        jit_syncin();
        if (JIT_TIME) { const int lo = jaddr(&s_interp_bus_master); J_LD(JT8, lo, JB); }
        if (JIT_TIME) J_ADDU(JS4, JS4, JT8);
        J_LD(JRA, F_RA2, JSP);
        J_JR(JRA);
        J_NOP();
    }
    s_jit_setbus = s_jit_n;
    { const int lo = jaddr(&g_snes); J_LW(JT9, lo, JB); }
    J_LW(JT9, (int)offsetof(Snes, cart), JT9);
    J_JR(JRA);
    J_SW(JT6, (int)offsetof(Cart, cpuBusAddress), JT9);
    s_jit_xcommon = s_jit_n;
    {
        const int lnext = jlabel(), lnolatch = jlabel();
        J_SLL(JT0, JT0, 2); J_ADDU(JT1, JT1, JT0); J_LW(JT3, 0, JT1);
        if (SNESRECOMP_JIT_STEP_RUN) { J_SRL(JT6, JT3, 27); J_ADDU(JS1, JS1, JT6); }   /* what the instruction's run still owes the count */
        J_ANDI(JT4, JT3, 0xffff);                       /* the instruction's pc */
        J_SRL(JT6, JT3, 24); J_ANDI(JT6, JT6, 3);
        J_OR(JT7, JT2, JT4);
        { const int lo = jaddr(&g_jit816_prev); J_SW(JT7, lo, JB); }
        J_ADDU(JT7, JT4, JT6); J_ANDI(JT7, JT7, 0xffff);   /* its last byte's address */
        jbr(1, JT5, JZERO, lnext);                      /* bltz (regimm 0): the next instruction */
        J_ADDIU(JT8, JT7, 1);
        J_MOVE(JT8, JT5);
        jbind(lnext);
        { const int lo = jaddr(&s_jit_in); J_LW(JT9, lo, JB); }
        J_SH(JT8, (int)offsetof(Interp816, pc), JT9);
        J_SRL(JT9, JT3, 26); J_ANDI(JT9, JT9, 1);
        jbr(4, JT9, JZERO, lnolatch);
        J_NOP();
        J_SRL(JT6, JT3, 16);
        { const int lo = jaddr(&g_open_bus); J_SB(JT6, lo, JB); }
        { const int lo = jaddr(&g_snes); J_LW(JT6, lo, JB); }
        J_LW(JT6, (int)offsetof(Snes, cart), JT6);
        J_OR(JT7, JT2, JT7);
        J_SW(JT7, (int)offsetof(Cart, cpuBusAddress), JT6);
        jbind(lnolatch);
#ifdef N64_JIT_EXITS
        /* kind: t5 -1 -> 0 (the event), -2 -> 2 (the block's end), a pc -> 1 */
        { const int lpos = jlabel(), ldone = jlabel();
          jbr(1, JT5, JZERO, lpos);                     /* bltz */
          J_ORI(JT6, JZERO, 4);                         /* (a pc: index 1) */
          jbr(4, JZERO, JZERO, ldone);
          J_NOP();
          jbind(lpos);
          J_ADDIU(JT6, JT5, 1); J_SLL(JT6, JT6, 3); jR(JZERO, JT6, JT6, 0, 0x23);   /* -(t5 + 1) * 8: 0 or 8 */
          jbind(ldone);
          { const int lo = jaddr_at(g_jit816_exit); J_ADDU(JAT, JAT, JT6); J_LW(JT7, lo, JAT); J_ADDIU(JT7, JT7, 1); J_SW(JT7, lo, JAT); } }
#endif
#if SNESRECOMP_JIT_CHAIN
        s_jit_xchain = s_jit_n;
        jit_emit_chain();
#endif
        jit_spill_axy();
        jit_syncout_body();
        jj(s_jit_epilogue);
        J_NOP();
    }
#if SNESRECOMP_JIT_XFER_SHARED
    /* The shared call (see SNESRECOMP_JIT_XFER_SHARED): ra = the call's words. */
    s_jit_xcall = s_jit_n;
    {
        const int lshort = jlabel(), lhi = jlabel(), lnz1 = jlabel(), lnz2 = jlabel(), lpb = jlabel();
        J_MOVE(JS3, JRA);
        J_MFC1_RAW(JS2, FS);
        J_LW(JT0, 0, JS3);
        jbr(1, JT0, 1, lshort);                        /* bgez: not a long call */
        J_LW(JV1, 4, JS3);
        J_MFC1_RAW(JA1, FPB);                          /* pushByte(K) */
        J_LW(JT5, 12, JS3); J_SRL(JT5, JT5, 16);
        jjal_code(s_jit_st8);
        J_MOVE(JA0, JS2);
        J_ADDIU(JS2, JS2, -1); J_ANDI(JS2, JS2, 0xffff);
        J_MOVE(JV1, JZERO);
        jbr(4, JZERO, JZERO, lhi);
        J_MOVE(JT5, JZERO);
        jbind(lshort);
        J_LW(JT5, 12, JS3); J_SRL(JT5, JT5, 16);
        jbind(lhi);
        J_LW(JA1, 12, JS3); J_ANDI(JA1, JA1, 0xffff); J_SRL(JA1, JA1, 8);   /* pushWord: the high byte */
        jjal_code(s_jit_st8);
        J_MOVE(JA0, JS2);
        J_ADDIU(JS2, JS2, -1); J_ANDI(JS2, JS2, 0xffff);
        J_LW(JA1, 12, JS3); J_ANDI(JA1, JA1, 0xff);   /* the low byte */
        J_MOVE(JV1, JZERO); J_MOVE(JT5, JZERO);
        jjal_code(s_jit_st8);
        J_MOVE(JA0, JS2);
        J_ADDIU(JS2, JS2, -1); J_ANDI(JS2, JS2, 0xffff);
        J_MTC1_RAW(JS2, FS);
        J_LW(JA2, 8, JS3);                             /* the call's record */
        J_SRL(JA1, JA2, 24); J_ANDI(JA1, JA1, 3);
        J_SRL(JT0, JA2, 30); J_ANDI(JT0, JT0, 1);
        jbr(4, JT0, JZERO, lnz1); J_NOP();
        J_MTC1_RAW(JCNZ, 28);
        jbind(lnz1);
        J_LUI(JT1, 0x00ff); J_ORI(JT1, JT1, 0xffff); J_AND(JA2, JA2, JT1);
        jjal(jit_tail_call);
        J_MOVE(JA0, JS2);
        J_LW(JT0, 8, JS3); J_SRL(JT0, JT0, 30); J_ANDI(JT0, JT0, 1);
        jbr(4, JT0, JZERO, lnz2); J_NOP();
        J_MFC1_RAW(JCNZ, 28);
        jbind(lnz2);
        J_LW(JT0, 0, JS3);
        J_SRL(JT2, JT0, 16); J_ANDI(JT2, JT2, 0xff);   /* the target's bank */
        jbr(1, JT0, 1, lpb);                           /* bgez: K stays */
        J_NOP();
        J_MTC1_RAW(JT2, FPB);
        jbind(lpb);
        J_SLL(JT2, JT2, 16);
        J_ADDIU(JS1, JS1, 1);
#ifdef N64_JIT_EXITS
        { const int lo = jaddr(&g_jit816_exit[1]); J_LW(JT1, lo, JB); J_ADDIU(JT1, JT1, 1); J_SW(JT1, lo, JB); }
#endif
        J_ANDI(JT8, JT0, 0xffff);
        { const int lo = jaddr(&s_jit_in); J_LW(JT1, lo, JB); }
        J_SH(JT8, (int)offsetof(Interp816, pc), JT1);
        J_ADDIU(JT4, JT8, -1); J_ANDI(JT4, JT4, 0xffff);
        J_OR(JT1, JT4, JT2);
        { const int lo = jaddr(&g_jit816_prev); J_SW(JT1, lo, JB); }
        jj(s_jit_xchain);
        J_MOVE(JT5, JT8);
    }
    /* The shared returns, short and long: s2 = S (as the block read it), ra = the return's words. */
    for (int l = 0; l < 2; l++) {
        s_jit_xret[l] = s_jit_n;
        const int lnz1 = jlabel(), lnz2 = jlabel();
        J_SD(JRA, F_XSH, JSP);
        J_LW(JT0, 0, JRA); J_SRL(JT0, JT0, 30); J_ANDI(JT0, JT0, 1);
        jbr(4, JT0, JZERO, lnz1);
        J_ORI(JA1, JZERO, l ? 3 : 2);
        J_MTC1_RAW(JCNZ, 28);
        jbind(lnz1);
        jjal(jit_tail_ret);
        J_MOVE(JA0, JS2);
        J_LD(JT1, F_XSH, JSP); J_LW(JT0, 0, JT1); J_SRL(JT0, JT0, 30); J_ANDI(JT0, JT0, 1);
        jbr(4, JT0, JZERO, lnz2); J_NOP();
        J_MFC1_RAW(JCNZ, 28);
        jbind(lnz2);
        J_ADDIU(JS2, JS2, 1); J_ANDI(JS2, JS2, 0xffff);   /* pullWord + 1 */
        J_LD(JT1, F_XSH, JSP); J_LW(JV1, 4, JT1);
        jjal_code(s_jit_rd8);
        J_MOVE(JA0, JS2);
        J_MOVE(JS3, JV0);
        J_ADDIU(JS2, JS2, 1); J_ANDI(JS2, JS2, 0xffff);
        { const int lo = jaddr(&s_interp_bus_master); J_SD(JZERO, lo, JB); }
        jjal_code(s_jit_c[JC_RD8]);
        J_MOVE(JA0, JS2);
        J_SLL(JV0, JV0, 8); J_OR(JS3, JS3, JV0);
#if defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 23   /* (a deliberate error, never in a real build: a shared return lands a byte late) */
        J_ADDIU(JS3, JS3, 2); J_ANDI(JS3, JS3, 0xffff);
#else
        J_ADDIU(JS3, JS3, 1); J_ANDI(JS3, JS3, 0xffff);
#endif
        if (l) {
            J_ADDIU(JS2, JS2, 1); J_ANDI(JS2, JS2, 0xffff);   /* pullByte: K */
            jjal_code(s_jit_c[JC_RD8]);
            J_MOVE(JA0, JS2);
            J_ANDI(JT4, JV0, 0xff);
            J_MTC1_RAW(JT4, FPB);
            J_SLL(JT2, JT4, 16);
        } else {
            J_LD(JT1, F_XSH, JSP); J_LW(JT2, 0, JT1); J_LUI(JT0, 0x00ff); J_AND(JT2, JT2, JT0);
        }
        J_MTC1_RAW(JS2, FS);
        J_ADDIU(JS1, JS1, 1);
#ifdef N64_JIT_EXITS
        { const int lo = jaddr(&g_jit816_exit[1]); J_LW(JT1, lo, JB); J_ADDIU(JT1, JT1, 1); J_SW(JT1, lo, JB); }
#endif
        { const int lo = jaddr(&s_jit_in); J_LW(JT1, lo, JB); }
        J_SH(JS3, (int)offsetof(Interp816, pc), JT1);
        J_ADDIU(JT4, JS3, -1); J_ANDI(JT4, JT4, 0xffff);
        J_OR(JT0, JT4, JT2);
        { const int lo = jaddr(&g_jit816_prev); J_SW(JT0, lo, JB); }
        J_MOVE(JT8, JS3);
        jj(s_jit_xchain);
        J_MOVE(JT5, JS3);
    }
#endif
    jfix_all();
#ifdef N64_JIT_DUMP
    { extern void n64_platform_log(const char *fmt, ...);
      static int once;
      if (!once++) {
        n64_platform_log("[jitshared] words %lu: syncout %lu c0 %lu st8 %lu st16 %lu rd8 %lu rd16 %lu xcommon %lu\n", (unsigned long)s_jit_n,
                         (unsigned long)s_jit_syncout, (unsigned long)s_jit_c[0], (unsigned long)s_jit_st8, (unsigned long)s_jit_st16,
                         (unsigned long)s_jit_rd8, (unsigned long)s_jit_rd16, (unsigned long)s_jit_xcommon);
        for (uint32_t w = 0; w < s_jit_n; w += 8) {
          char line[100]; int o = 0;
          for (uint32_t k = w; k < w + 8 && k < s_jit_n; k++) o += snprintf(line + o, sizeof line - (size_t)o, "%08lx ", (unsigned long)s_jit_code[k]);
          n64_platform_log("[jitshared] w %s\n", line);
        }
      } }
#endif
    data_cache_hit_writeback(&s_jit_code[0], s_jit_n * 4);
    inst_cache_hit_invalidate(&s_jit_code[0], s_jit_n * 4);
    s_jit_shared_end = (s_jit_n + 7u) & ~7u;   /* (whole cache lines) */
#if SNESRECOMP_JIT_EVICT
    jit_layout_reset();
#endif
}

#if SNESRECOMP_JIT_HASH_MUL
#define JIT_HASH(key) ((uint32_t)((key) * 0x9E3779B1u) >> (32 - __builtin_ctz(kJitEntries)))
#else
#define JIT_HASH(key) (((key) ^ ((key) >> 11)) & (kJitEntries - 1))
#endif
static JitEntry *jit_find(uint32_t key) {
    for (uint32_t h = JIT_HASH(key);; h = (h + 1) & (kJitEntries - 1)) {
        JitEntry *e = &s_jit_ent[h];
        if (e->key == key) return e;
        if (!e->key) return NULL;
    }
}
static void jit_add(uint32_t key, uint32_t code, const uint8_t *pg, uint32_t n) {
    for (uint32_t h = JIT_HASH(key);; h = (h + 1) & (kJitEntries - 1)) {
        JitEntry *e = &s_jit_ent[h];
        if (e->key == key) { e->code = code; e->pg = pg; e->n = n; jit_chain_clear(); return; }   /* (the newer block: it may hold a loop) */
        if (!e->key) { e->key = key; e->code = code; e->pg = pg; e->n = n; s_jit_nent++; return; }
    }
}

/* ---- The code buffer's blocks -------------------------------------------
 * SNESRECOMP_JIT_EVICT=1: a full buffer keeps the blocks that are in use.
 * Blocks are placed one after another (s_jit_top), each with a header:
 *   a block  header (length; instruction count), key base (the key of its
 *            instructions less the pc), code, thunk, table (one word an
 *            instruction: the pc is its low 16 bits)
 *   a skip   header only (length): the words left unused before the cache
 *            lines the shared routines take (jit_on_shared_lines)
 * A block is made in the buffer's last kJitBlockRoom words and copied to
 * its place: its code is position independent but for the address of its
 * table, which is set again after a copy.
 * When there is no room, the buffer is collected (jit_collect): a block
 * that has not run since the last collection (kJitUsed in none of its
 * entries) leaves, its entries with it; the others move down together, in
 * order, their marks cleared. If a collection frees too little, or follows
 * the last one closely, the buffer is full of code that runs: nothing is made for the next kJitHoldSteps instructions
 * (what does not fit is interpreted -- making a block costs several times
 * what interpreting it once does, so a block evicted to make another that
 * is evicted in turn is the worst case), and the collection after that
 * finds what stopped running in the meantime. (Tried and dropped: letting
 * the coldest quarter leave as well under that pressure, by a count of
 * instructions run. What came in was no hotter and each block cost a
 * translation: Pitfall at 96 KB went from 67 to 90 ms a frame.)
 * A block that left is still
 * known to s_jit_seen, so it is made again on its first visit. */
enum { kJitPendShift = 12 };   /* JitEntry.n bits 12-16: what the run owes before the entry (SNESRECOMP_JIT_STEP_RUN) */
enum { kJitUsed = 0x40000000u, kJitHdrLen = 0x000FFFFFu, kJitHdrNShift = 20,
       kJitHoldSteps = 100000,   /* 65816 instructions (translated or not): some frames' worth */
       kJitTileEnd = kJitCodeWords - kJitBlockRoom };   /* the buffer's last words: where a block is made, before it is placed */
static struct { uint32_t base, arith, at[kJitMaxInsns]; uint16_t pc[kJitMaxInsns], bnd[kJitMaxInsns]; uint8_t pend[kJitMaxInsns]; bool both; } s_jit_made;   /* the block just made */
static void jit_del(JitEntry *e) {   /* (linear probing: the entries after it move up; only jit_collect calls it, which clears the chain table) */
    uint32_t i = (uint32_t)(e - s_jit_ent), j = i;
    for (;;) {
        j = (j + 1) & (kJitEntries - 1);
        const uint32_t kj = s_jit_ent[j].key;
        if (!kj) break;
        const uint32_t k = JIT_HASH(kj);
        if (i <= j ? (i < k && k <= j) : (i < k || k <= j)) continue;
        s_jit_ent[i] = s_jit_ent[j];
        i = j;
    }
    s_jit_ent[i].key = 0;
    s_jit_nent--;
}
static bool s_jit_running;      /* a block is running (a C function it called): nothing may be made or moved */
static uint32_t s_jit_top;      /* the first word not taken by a block */
static uint32_t s_jit_hold;     /* g_interp_bridge_steps when the buffer was found full: nothing is made for kJitHoldSteps from it */
static bool s_jit_holding;
static uint32_t s_jit_collect_at;   /* g_interp_bridge_steps at the last collection */
static bool s_jit_collected;
#if SNESRECOMP_JIT_EVICT
/* SNESRECOMP_JIT_RING=1: the buffer as a ring. A new block is placed after
 * the last one; at the buffer's end placing starts again at its beginning,
 * and whatever lies where a block is about to be written -- the oldest code
 * there is -- leaves first, entries and chain slots with it. Nothing is
 * moved, nothing but the new block is written to the caches, and a block's
 * making costs what it evicts and no more. A block that has run since the
 * hand last passed it is stepped over, staying where it is (a second
 * chance: its marks are taken down as it is passed), so code in use is not
 * written over; the marks are kJitUsed in a block's entries, set by
 * jit816_run when C enters a block and, for a block entered from another,
 * by one store in the chained exit to the chain slot it has just read
 * (jit_chain_harvest moves those to the entries). When the hand goes all
 * the way round and everything had run, the buffer is full of code in use:
 * nothing is made for kJitHoldSteps and what does not fit is interpreted.
 * (Without the marks -- the first form of this, measured in Joe & Mac 2
 * past frame 3,000 with 192 KB -- a scene whose code is larger than the
 * buffer has its code written over and made again every frame: 127 blocks
 * a frame, 100 ms where the reference took 52.) 0 is the reference: the collections of
 * jit_collect, which keep what ran and move it together -- every block
 * read, the survivors copied and the whole buffer written to the caches at
 * one time (about 7 ms at 192 KB), and when that frees too little nothing
 * is made for a while and what does not fit is interpreted.
 * The ring's state: [s_jit_shared_end, s_jit_top) the blocks placed since
 * the last wrap, headers one after another; [s_jit_ring_evict,
 * s_jit_ring_end) the blocks of before it that have not been written over
 * yet, the same (empty when the two are equal). */
#ifndef SNESRECOMP_JIT_RING
#define SNESRECOMP_JIT_RING 0
#endif
static uint32_t s_jit_ring_evict, s_jit_ring_end;
static uint32_t s_jit_ring_wrap_at;       /* g_interp_bridge_steps when the hand last started round */
static bool s_jit_ring_wrapped;
uint32_t g_jit816_ring[4];                /* (statistics) wraps, blocks evicted, blocks stepped over (they had run), times the buffer was found full of code in use */
static void jit_layout_reset(void) {
    s_jit_top = s_jit_shared_end; s_jit_holding = false; s_jit_collected = false;
    s_jit_ring_evict = s_jit_ring_end = s_jit_shared_end;
    s_jit_ring_wrapped = false;
}
/* The place for a block of len words at or after w: past the shared
 * routines' lines if it would lie on them. */
static uint32_t jit_place(uint32_t w, uint32_t len) {
    if (!jit_on_shared_lines(w, w + len)) return w;
    const uint32_t o = w % kJitICacheWords;
    return w - o + (o < s_jit_shared_end ? 0u : (uint32_t)kJitICacheWords) + s_jit_shared_end;
}
static void jit_set_table(uint32_t w, uint32_t len, uint32_t n) {   /* the thunk's lui t1 / ori t1: the table's address */
    const uint32_t t = w + len - n - 4;
    const uint32_t ta = (uint32_t)(uintptr_t)&s_jit_code[t + 4];
    s_jit_code[t] = (s_jit_code[t] & 0xFFFF0000u) | (ta >> 16);
    s_jit_code[t + 1] = (s_jit_code[t + 1] & 0xFFFF0000u) | (ta & 0xFFFFu);
}
/* A block's entries (those that are still its own) and whether it ran
 * since the last collection. */
/* kJitBothCtx, in a block's key base (the header's second word; never in a
 * key): the block holds no dense form, so nothing in it depends on the
 * dense context, and its instructions are entered under both values of the
 * key's dense bit -- the code is made once whichever context reaches it
 * first from then on. A block's keys: jit_block_keys of them, the v-th
 * with base jit_block_base(w, v). */
enum { kJitBothCtx = 0x10000000u, kJitDenseBit = 0x08000000u };
static uint32_t jit_block_keys(uint32_t w) { return (s_jit_code[w + 1] & kJitBothCtx) ? 2u : 1u; }
static uint32_t jit_block_base(uint32_t w, uint32_t v) {
    return (s_jit_code[w + 1] & ~(uint32_t)kJitBothCtx) ^ (v ? (uint32_t)kJitDenseBit : 0u);
}
static void jit_block_entries(uint32_t w, uint32_t len, uint32_t n, JitEntry **ent, bool *used) {   /* ent: jit_block_keys(w) * n of them */
    *used = false;
    for (uint32_t v = 0; v < jit_block_keys(w); v++) {
        const uint32_t base = jit_block_base(w, v);
        for (uint32_t i = 0; i < n; i++) {
            JitEntry *e = jit_find(base | (s_jit_code[w + len - n + i] & 0xFFFFu));
            if (e && (e->code < w || e->code >= w + len)) e = NULL;   /* (a newer block's) */
            if (e && (e->n & kJitUsed)) *used = true;
            ent[v * n + i] = e;
        }
    }
}
static void jit_collect(void) {
    jit_chain_clear();
    const uint32_t top = s_jit_top;
    uint32_t src = s_jit_shared_end, dst = s_jit_shared_end;
    while (src < top) {
        const uint32_t hdr = s_jit_code[src], len = hdr & kJitHdrLen, n = hdr >> kJitHdrNShift;
        if (!n) { src += len; continue; }                       /* a skip */
        const uint32_t nkeys = jit_block_keys(src);
        JitEntry *ent[2 * kJitMaxInsns];
        bool used;
        jit_block_entries(src, len, n, ent, &used);
        if (!used) {
            /* (one at a time: taking an entry out moves others) */
            for (uint32_t v = 0; v < nkeys; v++)
            for (uint32_t i = 0; i < n; i++) {
                JitEntry *e = jit_find(jit_block_base(src, v) | (s_jit_code[src + len - n + i] & 0xFFFFu));
                if (e && e->code >= src && e->code < src + len) jit_del(e);
            }
            g_jit816_stats[6]++;
            src += len;
            continue;
        }
        const uint32_t d = jit_place(dst, len);                 /* (never past src: the same rule placed it there) */
        if (d != dst) s_jit_code[dst] = d - dst;
        for (uint32_t i = 0; i < n * nkeys; i++)
            if (ent[i]) {
                ent[i]->n &= ~(uint32_t)kJitUsed;
                ent[i]->code -= src - d;
            }
        if (d != src) {
            memmove(&s_jit_code[d], &s_jit_code[src], len * 4);
            jit_set_table(d, len, n);
        }
        g_jit816_stats[7]++;
        src += len;
        dst = d + len;
    }
    s_jit_top = dst;
    data_cache_hit_writeback(&s_jit_code[s_jit_shared_end], (top - s_jit_shared_end) * 4);
    inst_cache_hit_invalidate(&s_jit_code[s_jit_shared_end], (top - s_jit_shared_end) * 4);
    g_jit816_stats[4]++;
}
#if SNESRECOMP_JIT_RING
/* The use marks the chained exit leaves in the chain table's slots, moved to
 * the entries they stand for (kJitUsed, where jit816_run puts its own). */
static void jit_chain_harvest(void) {
#if SNESRECOMP_JIT_CHAIN
    for (unsigned k = 0; k < kJitChain; k++) {
        JitChain *const c = &s_jit_chain[k];
        if (!(c->arith >> 16)) continue;
        c->arith &= 0xffffu;
        if (!c->key) continue;
        JitEntry *const e = jit_find(c->key);
        if (e && (uint32_t)(uintptr_t)&s_jit_code[e->code] == c->code) e->n |= kJitUsed;
    }
#endif
}
/* Has the block at b run since the hand last passed it? Its marks are taken
 * down either way (a second chance, not a pardon). */
static bool jit_ring_ran(uint32_t b, uint32_t blen, uint32_t n) {
    bool used = false;
    for (uint32_t v = 0; v < jit_block_keys(b); v++)
        for (uint32_t i = 0; i < n; i++) {
            JitEntry *e = jit_find(jit_block_base(b, v) | (s_jit_code[b + blen - n + i] & 0xFFFFu));
            if (e && e->code >= b && e->code < b + blen && (e->n & kJitUsed)) { used = true; e->n &= ~(uint32_t)kJitUsed; }
        }
    return used;
}
static uint32_t jit_take(uint32_t len) {
    bool harvested = false;
    uint32_t ev0 = s_jit_ring_evict, ev_lo = 0xFFFFFFFFu, ev_hi = 0;   /* (the span blocks left from, for the chain slots) */
    uint32_t w = 0;
    for (int wraps = 0;;) {
        w = jit_place(s_jit_top, len);
        if (w + len > (uint32_t)kJitTileEnd) {
            /* The end: start again at the beginning. What was placed (or
             * kept) since the last wrap becomes what the hand reaches next;
             * old blocks not yet reached stay, behind a skip over the words
             * between. A second wrap in one call: the hand has been all the
             * way round and everything had run -- the buffer is full of
             * code in use, so nothing is made for a while and what does not
             * fit is interpreted (as the reference does). */
            if (++wraps > 1) { w = 0; break; }
            /* Nor may the hand go round faster than use can show: a mark
             * taken down says "has not run since the last pass" only if
             * there was time to run in between. A second trip within
             * kJitHoldSteps of the last one's start is the same finding --
             * the buffer is turning over as fast as it is filled -- with
             * the same answer. (Measured without this, Joe & Mac 2 past
             * frame 3,000 at 192 KB: the hand went round 1.5 times a frame,
             * so code run once a frame lost its mark and then its place
             * between two runs: 219 blocks made a frame.) */
            if (s_jit_ring_wrapped && (uint32_t)g_interp_bridge_steps - s_jit_ring_wrap_at < (uint32_t)kJitHoldSteps) { w = 0; break; }
            s_jit_ring_wrapped = true; s_jit_ring_wrap_at = (uint32_t)g_interp_bridge_steps;
            if (s_jit_ring_evict < s_jit_ring_end) {
                if (s_jit_ring_evict > s_jit_top) s_jit_code[s_jit_top] = s_jit_ring_evict - s_jit_top;
            } else s_jit_ring_end = s_jit_top;
            s_jit_ring_evict = s_jit_top = s_jit_shared_end;
            g_jit816_ring[0]++;
            continue;
        }
        /* What lies in the way: a block that ran stays where it is, and
         * placing goes on after it; one that did not leaves. */
        bool kept = false;
        while (s_jit_ring_evict < s_jit_ring_end && s_jit_ring_evict < w + len) {
            const uint32_t b = s_jit_ring_evict;
            const uint32_t hdr = s_jit_code[b], blen = hdr & kJitHdrLen, n = hdr >> kJitHdrNShift;
            if (!blen) { s_jit_ring_evict = s_jit_ring_end; break; }  /* (not a header: nothing after it can be trusted) */
            if (n) {
                if (!harvested) { jit_chain_harvest(); harvested = true; }
                if (jit_ring_ran(b, blen, n)) {
                    if (b > s_jit_top) s_jit_code[s_jit_top] = b - s_jit_top;
                    s_jit_top = s_jit_ring_evict = b + blen;
                    g_jit816_ring[2]++;
                    kept = true;
                    break;
                }
                /* (one at a time: taking an entry out moves others) */
                for (uint32_t v = 0; v < jit_block_keys(b); v++)
                    for (uint32_t i = 0; i < n; i++) {
                        JitEntry *e = jit_find(jit_block_base(b, v) | (s_jit_code[b + blen - n + i] & 0xFFFFu));
                        if (e && e->code >= b && e->code < b + blen) jit_del(e);
                    }
                g_jit816_stats[6]++; g_jit816_ring[1]++;
                if (b < ev_lo) ev_lo = b;
                if (b + blen > ev_hi) ev_hi = b + blen;
            }
            s_jit_ring_evict = b + blen;
        }
        if (!kept) break;
    }
    (void)ev0;
#if SNESRECOMP_JIT_CHAIN
    if (ev_hi) {                                                 /* the chain slots of what left */
        const uint32_t lo = (uint32_t)(uintptr_t)&s_jit_code[ev_lo], hi = (uint32_t)(uintptr_t)&s_jit_code[ev_hi];
        for (unsigned k = 0; k < kJitChain; k++)
            if (s_jit_chain[k].code >= lo && s_jit_chain[k].code < hi) s_jit_chain[k].key = 0;
    }
#endif
    if (!w) { s_jit_hold = (uint32_t)g_interp_bridge_steps; s_jit_holding = true; g_jit816_ring[3]++; return 0; }
    if (w != s_jit_top) s_jit_code[s_jit_top] = w - s_jit_top;
    s_jit_top = w + len;
    return w;
}
#else
/* The place for the block of len words just made, or 0: none for now. */
static uint32_t jit_take(uint32_t len) {
    for (int pass = 0; pass < 2; pass++) {
        const uint32_t w = jit_place(s_jit_top, len);
        if (w + len <= (uint32_t)kJitTileEnd) {
            if (w != s_jit_top) s_jit_code[s_jit_top] = w - s_jit_top;
            s_jit_top = w + len;
            return w;
        }
        if (pass) break;
        const bool soon = s_jit_collected && (uint32_t)g_interp_bridge_steps - s_jit_collect_at < (uint32_t)kJitHoldSteps / 4;
        jit_collect();
        s_jit_collected = true; s_jit_collect_at = (uint32_t)g_interp_bridge_steps;
        /* Little freed, or the last collection was a moment ago: the buffer
         * is full of code that runs, or is too small for what runs now.
         * (Also when this block fits: collections are then a hold apart.) */
        if (soon || (uint32_t)kJitTileEnd - s_jit_top < (uint32_t)kJitTileEnd / 8) { s_jit_hold = (uint32_t)g_interp_bridge_steps; s_jit_holding = true; }
    }
    { s_jit_hold = (uint32_t)g_interp_bridge_steps; s_jit_holding = true; }
    return 0;
}
#endif
#endif

/* (N64_JIT_REPORT) The blocks in the buffer now, read back: words, and the
 * moves from and to each FPU register (the state kept there: fpu_slots.h),
 * for step 4 of docs/n64/CPU_REDESIGN.md. Static: each block counted once,
 * whatever it runs; the buffer keeps the blocks that run. */
void jit816_fpr_census(uint32_t from[32], uint32_t to[32], uint32_t *words, uint32_t *insns) {
    memset(from, 0, 32 * sizeof from[0]); memset(to, 0, 32 * sizeof to[0]);
    *words = *insns = 0;
#if SNESRECOMP_JIT_EVICT
    for (uint32_t w = s_jit_shared_end; w < s_jit_top; ) {
        const uint32_t hdr = s_jit_code[w], len = hdr & kJitHdrLen, n = hdr >> kJitHdrNShift;
        if (!len) break;
        if (n) {
            *words += len - 2 - n; *insns += n;
            for (uint32_t k = w + 2; k < w + len - n; k++) {
                const uint32_t x = s_jit_code[k];
                if ((x & 0xFC0007FFu) != 0x44000000u) continue;     /* cop1, no function bits: a move */
                const uint32_t rs = (x >> 21) & 31u, fs = (x >> 11) & 31u;
                if (rs == 0u || rs == 1u) from[fs]++;                /* mfc1, dmfc1 */
                else if (rs == 4u || rs == 5u) to[fs]++;             /* mtc1, dmtc1 */
            }
        }
        w += len;
    }
#endif
}
/* One translated instruction's description. */
enum { JM_NONE, JM_IMM, JM_DP, JM_ABS, JM_ABX, JM_ABY, JM_REL, JM_ALX, JM_ILY, JM_IMM8, JM_XABS, JM_XLONG,
       JM_DPX, JM_DPY,
       JM_AL, JM_IDL, JM_IDP, JM_IDY, JM_IDX, JM_SR, JM_ISY,
       JM_XIND };   /* JSR (a,X), JMP (a), JMP (a,X), JML [a] (SNESRECOMP_JIT_INDIRECT) */   /* al, [dp], (dp), (dp),Y, (dp,X), sr,S, (sr,S),Y */
static bool jit_mode_ptr(int mode) {
    return mode == JM_ILY || mode == JM_IDL || mode == JM_IDP || mode == JM_IDY || mode == JM_IDX || mode == JM_ISY;
}
enum { JO_NONE, JO_LDA, JO_LDX, JO_LDY, JO_STA, JO_STX, JO_STY, JO_STZ, JO_AND, JO_ORA, JO_EOR, JO_CMP,
       JO_CPX, JO_CPY, JO_INX, JO_INY, JO_DEX, JO_DEY, JO_TAX, JO_TAY, JO_TXA, JO_TYA, JO_CLC, JO_SEC,
       JO_BR, JO_BRA,
       JO_ADC, JO_SBC, JO_INC, JO_DEC,                       /* INC/DEC: memory */
       JO_ASL, JO_LSR, JO_ROL, JO_ROR, JO_TSB, JO_TRB,       /* memory, as INC/DEC */
       JO_TXY, JO_TYX,
       JO_PHB, JO_PHK, JO_PHD, JO_PHP, JO_PLB, JO_PLD, JO_PLP,
       JO_CLI, JO_SEI, JO_CLD, JO_SED, JO_CLV, JO_NOP,
       JO_TDC, JO_TSC, JO_TCD, JO_TCS, JO_TXS, JO_TSX,
       JO_ASLA, JO_LSRA, JO_ROLA, JO_RORA, JO_INCA, JO_DECA, JO_XBA,
       JO_SEP, JO_REP, JO_PHA, JO_PHX, JO_PHY, JO_PLA, JO_PLX, JO_PLY, JO_BIT,
       JO_JMP, JO_JML, JO_JSR, JO_JSL, JO_RTS, JO_RTL, JO_JIND };   /* transfers: they end a block */
typedef struct { uint8_t op, mode; } JitOp;
static JitOp jit_decode(uint8_t opc) {
    static const struct { uint8_t opc, op, mode; } k[] = {
        {0xa9, JO_LDA, JM_IMM}, {0xa5, JO_LDA, JM_DP}, {0xad, JO_LDA, JM_ABS}, {0xbd, JO_LDA, JM_ABX}, {0xb9, JO_LDA, JM_ABY},
        {0xa2, JO_LDX, JM_IMM}, {0xa6, JO_LDX, JM_DP}, {0xae, JO_LDX, JM_ABS}, {0xbe, JO_LDX, JM_ABY},
        {0xa0, JO_LDY, JM_IMM}, {0xa4, JO_LDY, JM_DP}, {0xac, JO_LDY, JM_ABS}, {0xbc, JO_LDY, JM_ABX},
        {0x85, JO_STA, JM_DP}, {0x8d, JO_STA, JM_ABS}, {0x9d, JO_STA, JM_ABX}, {0x99, JO_STA, JM_ABY},
        {0x86, JO_STX, JM_DP}, {0x8e, JO_STX, JM_ABS}, {0x84, JO_STY, JM_DP}, {0x8c, JO_STY, JM_ABS},
        {0x64, JO_STZ, JM_DP}, {0x9c, JO_STZ, JM_ABS}, {0x9e, JO_STZ, JM_ABX},
        {0x29, JO_AND, JM_IMM}, {0x25, JO_AND, JM_DP}, {0x2d, JO_AND, JM_ABS}, {0x3d, JO_AND, JM_ABX}, {0x39, JO_AND, JM_ABY},
        {0x09, JO_ORA, JM_IMM}, {0x05, JO_ORA, JM_DP}, {0x0d, JO_ORA, JM_ABS}, {0x1d, JO_ORA, JM_ABX}, {0x19, JO_ORA, JM_ABY},
        {0x49, JO_EOR, JM_IMM}, {0x45, JO_EOR, JM_DP}, {0x4d, JO_EOR, JM_ABS}, {0x5d, JO_EOR, JM_ABX}, {0x59, JO_EOR, JM_ABY},
        {0xc9, JO_CMP, JM_IMM}, {0xc5, JO_CMP, JM_DP}, {0xcd, JO_CMP, JM_ABS}, {0xdd, JO_CMP, JM_ABX}, {0xd9, JO_CMP, JM_ABY},
        {0xe0, JO_CPX, JM_IMM}, {0xe4, JO_CPX, JM_DP}, {0xec, JO_CPX, JM_ABS},
        {0xc0, JO_CPY, JM_IMM}, {0xc4, JO_CPY, JM_DP}, {0xcc, JO_CPY, JM_ABS},
        {0xe8, JO_INX, JM_NONE}, {0xc8, JO_INY, JM_NONE}, {0xca, JO_DEX, JM_NONE}, {0x88, JO_DEY, JM_NONE},
        {0xaa, JO_TAX, JM_NONE}, {0xa8, JO_TAY, JM_NONE}, {0x8a, JO_TXA, JM_NONE}, {0x98, JO_TYA, JM_NONE},
        {0x18, JO_CLC, JM_NONE}, {0x38, JO_SEC, JM_NONE},
        {0x10, JO_BR, JM_REL}, {0x30, JO_BR, JM_REL}, {0x50, JO_BR, JM_REL}, {0x70, JO_BR, JM_REL},
        {0x90, JO_BR, JM_REL}, {0xb0, JO_BR, JM_REL}, {0xd0, JO_BR, JM_REL}, {0xf0, JO_BR, JM_REL},
        {0x80, JO_BRA, JM_REL},
        {0x69, JO_ADC, JM_IMM}, {0x65, JO_ADC, JM_DP}, {0x6d, JO_ADC, JM_ABS}, {0x7d, JO_ADC, JM_ABX}, {0x79, JO_ADC, JM_ABY},
        {0x7f, JO_ADC, JM_ALX}, {0x77, JO_ADC, JM_ILY},
        {0xe9, JO_SBC, JM_IMM}, {0xe5, JO_SBC, JM_DP}, {0xed, JO_SBC, JM_ABS}, {0xfd, JO_SBC, JM_ABX}, {0xf9, JO_SBC, JM_ABY},
        {0xff, JO_SBC, JM_ALX}, {0xf7, JO_SBC, JM_ILY},
        {0xbf, JO_LDA, JM_ALX}, {0xb7, JO_LDA, JM_ILY}, {0x9f, JO_STA, JM_ALX}, {0x97, JO_STA, JM_ILY},
        {0xdf, JO_CMP, JM_ALX}, {0xd7, JO_CMP, JM_ILY}, {0x3f, JO_AND, JM_ALX}, {0x37, JO_AND, JM_ILY},
        {0x1f, JO_ORA, JM_ALX}, {0x17, JO_ORA, JM_ILY}, {0x5f, JO_EOR, JM_ALX}, {0x57, JO_EOR, JM_ILY},
        {0xe6, JO_INC, JM_DP}, {0xee, JO_INC, JM_ABS}, {0xfe, JO_INC, JM_ABX},
        {0xc6, JO_DEC, JM_DP}, {0xce, JO_DEC, JM_ABS}, {0xde, JO_DEC, JM_ABX},
        {0x0a, JO_ASLA, JM_NONE}, {0x4a, JO_LSRA, JM_NONE}, {0x2a, JO_ROLA, JM_NONE}, {0x6a, JO_RORA, JM_NONE},
        {0x1a, JO_INCA, JM_NONE}, {0x3a, JO_DECA, JM_NONE}, {0xeb, JO_XBA, JM_NONE},
        {0xe2, JO_SEP, JM_IMM8}, {0xc2, JO_REP, JM_IMM8},
        {0x89, JO_BIT, JM_IMM}, {0x24, JO_BIT, JM_DP}, {0x2c, JO_BIT, JM_ABS}, {0x3c, JO_BIT, JM_ABX},
        {0x48, JO_PHA, JM_NONE}, {0xda, JO_PHX, JM_NONE}, {0x5a, JO_PHY, JM_NONE},
        {0x68, JO_PLA, JM_NONE}, {0xfa, JO_PLX, JM_NONE}, {0x7a, JO_PLY, JM_NONE},
        /* direct page indexed */
        {0x15, JO_ORA, JM_DPX}, {0x35, JO_AND, JM_DPX}, {0x55, JO_EOR, JM_DPX}, {0x75, JO_ADC, JM_DPX},
        {0x95, JO_STA, JM_DPX}, {0xb5, JO_LDA, JM_DPX}, {0xd5, JO_CMP, JM_DPX}, {0xf5, JO_SBC, JM_DPX},
        {0x74, JO_STZ, JM_DPX}, {0x94, JO_STY, JM_DPX}, {0xb4, JO_LDY, JM_DPX}, {0x34, JO_BIT, JM_DPX},
        {0xf6, JO_INC, JM_DPX}, {0xd6, JO_DEC, JM_DPX}, {0xb6, JO_LDX, JM_DPY}, {0x96, JO_STX, JM_DPY},
        /* shifts and bit tests of memory */
        {0x06, JO_ASL, JM_DP}, {0x0e, JO_ASL, JM_ABS}, {0x16, JO_ASL, JM_DPX}, {0x1e, JO_ASL, JM_ABX},
        {0x26, JO_ROL, JM_DP}, {0x2e, JO_ROL, JM_ABS}, {0x36, JO_ROL, JM_DPX}, {0x3e, JO_ROL, JM_ABX},
        {0x46, JO_LSR, JM_DP}, {0x4e, JO_LSR, JM_ABS}, {0x56, JO_LSR, JM_DPX}, {0x5e, JO_LSR, JM_ABX},
        {0x66, JO_ROR, JM_DP}, {0x6e, JO_ROR, JM_ABS}, {0x76, JO_ROR, JM_DPX}, {0x7e, JO_ROR, JM_ABX},
        {0x04, JO_TSB, JM_DP}, {0x0c, JO_TSB, JM_ABS}, {0x14, JO_TRB, JM_DP}, {0x1c, JO_TRB, JM_ABS},
        {0x9b, JO_TXY, JM_NONE}, {0xbb, JO_TYX, JM_NONE},
        /* absolute long, the pointer modes, stack relative */
        {0x0f, JO_ORA, JM_AL}, {0x2f, JO_AND, JM_AL}, {0x4f, JO_EOR, JM_AL}, {0x6f, JO_ADC, JM_AL},
        {0x8f, JO_STA, JM_AL}, {0xaf, JO_LDA, JM_AL}, {0xcf, JO_CMP, JM_AL}, {0xef, JO_SBC, JM_AL},
        {0x07, JO_ORA, JM_IDL}, {0x27, JO_AND, JM_IDL}, {0x47, JO_EOR, JM_IDL}, {0x67, JO_ADC, JM_IDL},
        {0x87, JO_STA, JM_IDL}, {0xa7, JO_LDA, JM_IDL}, {0xc7, JO_CMP, JM_IDL}, {0xe7, JO_SBC, JM_IDL},
        {0x12, JO_ORA, JM_IDP}, {0x32, JO_AND, JM_IDP}, {0x52, JO_EOR, JM_IDP}, {0x72, JO_ADC, JM_IDP},
        {0x92, JO_STA, JM_IDP}, {0xb2, JO_LDA, JM_IDP}, {0xd2, JO_CMP, JM_IDP}, {0xf2, JO_SBC, JM_IDP},
        {0x11, JO_ORA, JM_IDY}, {0x31, JO_AND, JM_IDY}, {0x51, JO_EOR, JM_IDY}, {0x71, JO_ADC, JM_IDY},
        {0x91, JO_STA, JM_IDY}, {0xb1, JO_LDA, JM_IDY}, {0xd1, JO_CMP, JM_IDY}, {0xf1, JO_SBC, JM_IDY},
        {0x01, JO_ORA, JM_IDX}, {0x21, JO_AND, JM_IDX}, {0x41, JO_EOR, JM_IDX}, {0x61, JO_ADC, JM_IDX},
        {0x81, JO_STA, JM_IDX}, {0xa1, JO_LDA, JM_IDX}, {0xc1, JO_CMP, JM_IDX}, {0xe1, JO_SBC, JM_IDX},
        {0x03, JO_ORA, JM_SR}, {0x23, JO_AND, JM_SR}, {0x43, JO_EOR, JM_SR}, {0x63, JO_ADC, JM_SR},
        {0x83, JO_STA, JM_SR}, {0xa3, JO_LDA, JM_SR}, {0xc3, JO_CMP, JM_SR}, {0xe3, JO_SBC, JM_SR},
        {0x8b, JO_PHB, JM_NONE}, {0x4b, JO_PHK, JM_NONE}, {0x0b, JO_PHD, JM_NONE}, {0x08, JO_PHP, JM_NONE},
        {0xab, JO_PLB, JM_NONE}, {0x2b, JO_PLD, JM_NONE}, {0x28, JO_PLP, JM_NONE},
        {0x58, JO_CLI, JM_NONE}, {0x78, JO_SEI, JM_NONE}, {0xd8, JO_CLD, JM_NONE}, {0xf8, JO_SED, JM_NONE},
        {0xb8, JO_CLV, JM_NONE}, {0xea, JO_NOP, JM_NONE},
        {0x7b, JO_TDC, JM_NONE}, {0x3b, JO_TSC, JM_NONE}, {0x5b, JO_TCD, JM_NONE}, {0x1b, JO_TCS, JM_NONE},
        {0x9a, JO_TXS, JM_NONE}, {0xba, JO_TSX, JM_NONE},
        {0x13, JO_ORA, JM_ISY}, {0x33, JO_AND, JM_ISY}, {0x53, JO_EOR, JM_ISY}, {0x73, JO_ADC, JM_ISY},
        {0x93, JO_STA, JM_ISY}, {0xb3, JO_LDA, JM_ISY}, {0xd3, JO_CMP, JM_ISY}, {0xf3, JO_SBC, JM_ISY},
#if SNESRECOMP_JIT_XFER
        {0x4c, JO_JMP, JM_XABS}, {0x5c, JO_JML, JM_XLONG}, {0x20, JO_JSR, JM_XABS}, {0x22, JO_JSL, JM_XLONG},
        {0x60, JO_RTS, JM_NONE}, {0x6b, JO_RTL, JM_NONE},
#endif
#if SNESRECOMP_JIT_INDIRECT
        {0xfc, JO_JIND, JM_XIND}, {0x7c, JO_JIND, JM_XIND}, {0x6c, JO_JIND, JM_XIND}, {0xdc, JO_JIND, JM_XIND},
#endif
    };
    /* (by opcode, filled on first use: the lean loop asks for every
     * opcode it would otherwise stop at) */
    static JitOp tab[256];
    static bool ready;
    if (!ready) {
        for (unsigned i = 0; i < sizeof k / sizeof k[0]; i++) { tab[k[i].opc].op = k[i].op; tab[k[i].opc].mode = k[i].mode; }
        ready = true;
    }
    return tab[opc];
}
static bool jit_op_x(int op) {   /* width from X (index registers) rather than M */
    return op == JO_LDX || op == JO_LDY || op == JO_STX || op == JO_STY || op == JO_CPX || op == JO_CPY ||
           op == JO_PHX || op == JO_PHY || op == JO_PLX || op == JO_PLY;
}
static bool jit_op_xfer(int op) { return op >= JO_JMP && op <= JO_JIND; }
/* Operations a block ends after: the widths, D (a block's key) or the
 * decimal and interrupt flags (checked on the way in) may have changed. */
static bool jit_op_ends(int op) {
    return op == JO_BRA || op == JO_SEP || op == JO_REP || op == JO_PLP || op == JO_PLD || op == JO_TCD ||
           op == JO_CLI || op == JO_SEI || op == JO_CLD || op == JO_SED || jit_op_xfer(op);
}
/* A direct transfer's target, and whether a block may make it: the target is
 * ROM (so what is known of it now holds) and has no compiled body -- the
 * big loop runs a compiled body in place of a call it interprets, and a jump
 * to one under a recorded call's return. */
static uint32_t jit_xfer_target(uint32_t pc24, const uint8_t *pg, JitOp o) {
    const uint32_t pc = pc24 & 0xFFFFu;
    const uint32_t t16 = pg[(pc + 1) & 0x1FFFu] | (uint32_t)pg[(pc + 2) & 0x1FFFu] << 8;
    return (o.mode == JM_XLONG ? (uint32_t)pg[(pc + 3) & 0x1FFFu] << 16 : (pc24 & 0xFF0000u)) | t16;
}
static bool jit_xfer_ok(uint32_t target) {
    const uint32_t bank = target >> 16;
    if (bank == 0x7E || bank == 0x7F || (target & 0xFFFFu) < 0x8000u) return false;
    return !cpu_dispatch_has_entry(s_jit_cpu, target);
}
static bool jit_op_store(int op) { return op == JO_STA || op == JO_STX || op == JO_STY || op == JO_STZ; }

/* nz = the lazy N/Z register (cpu_regs.h): an 8-bit result in bits 8-15, a
 * 16-bit one as it is. r holds the result (any high bits); uses JT5. */
static void jit_set_nz(int r, bool byte) {
    if (s_jit_dead & kJitFlagNZ) return;
    const int d = (SNESRECOMP_JIT_NZ_REG && s_jit_cache) ? JCNZ : JT5;   /* (straight into N/Z's copy when there is one) */
    J_ANDI(d, r, byte ? 0xff : 0xffff);
    if (byte) J_SLL(d, d, 8);
    if (d == JT5) J_MTC1(JT5, FNZ);
}
/* The carry's register for an instruction that writes it: s4 itself with
 * SNESRECOMP_JIT_C_REG, else tmp (then jit_c_put). jit_c_get: the carry's
 * value in a register (s4, or tmp loaded from its FPU register). */
static int jit_c_dst(int tmp) { return (SNESRECOMP_JIT_C_REG && s_jit_cache) ? JCC : tmp; }
static void jit_c_put(int r) { if (r != JCC || !(SNESRECOMP_JIT_C_REG && s_jit_cache)) J_MTC1(r, FC); }
static int jit_c_get(int tmp) { if (SNESRECOMP_JIT_C_REG && s_jit_cache) return JCC; J_MFC1(tmp, FC); return tmp; }
/* A conditional branch's flag (sel, the opcode's top two bits: N, V, C, Z):
 * emits what finds it and returns the register that is nonzero when the
 * flag is set -- for Z with SNESRECOMP_JIT_NZ_LEAN, zero when it is set, and
 * *want is turned round. N: the lazy register >= 0x8000; Z: its low 16 bits
 * are 0 (cpu_regs.h). */
static int jit_branch_flag(int sel, int *want) {
    const bool nzr = SNESRECOMP_JIT_NZ_REG && s_jit_cache;
    if (sel == 0) {
        if (nzr) J_SRL(JT0, JCNZ, 15); else { J_MFC1(JT0, FNZ); J_SRL(JT0, JT0, 15); }
        if (!SNESRECOMP_JIT_NZ_LEAN) J_SLTU(JT0, JZERO, JT0);
        return JT0;
    }
    if (sel == 1) { J_MFC1(JT0, FV); return JT0; }
    if (sel == 2) return jit_c_get(JT0);
    if (nzr) J_ANDI(JT0, JCNZ, 0xffff); else { J_MFC1(JT0, FNZ); J_ANDI(JT0, JT0, 0xffff); }
#if defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 29   /* (a deliberate error, never in a real build: BEQ and BNE swapped) */
    if (SNESRECOMP_JIT_NZ_LEAN) { }
#else
    if (SNESRECOMP_JIT_NZ_LEAN) *want ^= 1;
#endif
    else J_SLTIU(JT0, JT0, 1);
    return JT0;
}
/* The traces of the last opcode/operand byte's read: the open-bus latch and
 * the cartridge's bus address. */
static void jit_latch(uint32_t adr, uint8_t byte) {
    int lo = jaddr(&g_open_bus);
    J_ORI(JT5, JZERO, byte);
    J_SB(JT5, lo, JB);
    lo = jaddr(&g_snes);
    J_LW(JT5, lo, JB);
    J_LW(JT5, (int)offsetof(Snes, cart), JT5);
    jli(JAT, adr & 0xFFFFFFu);
    J_SW(JAT, (int)offsetof(Cart, cpuBusAddress), JT5);
}
/* Leave the block: pc, the last instruction's pc for the caller. */
#ifdef N64_JIT_EXITS
/* Why blocks are left, counted at run time: 0 the event, 1 a taken branch
 * out of the block (or a loop out of laps), 2 the block's end; and for the
 * end, the opcode found there. */
uint32_t g_jit816_exit[3], g_jit816_exit_op[256];
static int s_jit_exit_kind, s_jit_exit_op;
#define JIT_EXIT_KIND(k, op) (s_jit_exit_kind = (k), s_jit_exit_op = (op))
#else
#define JIT_EXIT_KIND(k, op) ((void)0)
#endif
static void jit_exit(uint16_t pc, uint32_t last_pc24) {
    jjal_code(s_jit_syncout); J_NOP();
#ifdef N64_JIT_EXITS
    { int lo = jaddr(&g_jit816_exit[s_jit_exit_kind]); J_LW(JT0, lo, JB); J_ADDIU(JT0, JT0, 1); J_SW(JT0, lo, JB);
      if (s_jit_exit_kind == 2) { lo = jaddr(&g_jit816_exit_op[s_jit_exit_op]); J_LW(JT0, lo, JB); J_ADDIU(JT0, JT0, 1); J_SW(JT0, lo, JB); } }
#endif
    jit_spill_axy();
    jli(JT0, pc);
    { const int lo = jaddr(&s_jit_in); J_LW(JT1, lo, JB); }
    J_SH(JT0, (int)offsetof(Interp816, pc), JT1);
    jli(JT0, last_pc24);
    const int lo = jaddr(&g_jit816_prev);
    jj(s_jit_epilogue);
    J_SW(JT0, lo, JB);
}

#if SNESRECOMP_JIT_CHAIN_XFER
/* A call's or jump's way out through the chaining code (SNESRECOMP_JIT_CHAIN_XFER):
 * the interpreter's pc and the lean loop's last pc as jit_exit leaves them, then
 * what the chaining code takes. last_pc24's low half is "where control came
 * from" for the forward test; a jump to another bank is never forward
 * (0xFFFF: nothing is above it), as the lean loop treats a change of bank. */
#if SNESRECOMP_JIT_INDIRECT
/* An indirect transfer's target, read ahead without touching the bus as the
 * lean loop does (bridge_lean_ind_target), when a block may make it: 0 when
 * it may not (the block leaves before the instruction, for the lean loop or
 * the big loop to do). Bit 31: JSR (a,X) to a routine with inline
 * arguments (the call's record has size 0). */
static uint32_t jit_ind_target(uint32_t op_pc24, uint32_t x, uint32_t adr) {
    const uint32_t op = op_pc24 >> 24, k = op_pc24 & 0xFF0000u;
    const int idx = op == 0xFC || op == 0x7C;
    const uint32_t base = idx ? k : 0u, a0 = idx ? adr + x : adr;
    uint32_t b[3];
    for (unsigned j = 0; j < (op == 0xDC ? 3u : 2u); j++) {
        const uint32_t at = base | ((a0 + j) & 0xFFFFu);
        const uint8_t *const p = cpu_fast_map_page(at);
        if (!p) return 0;
        b[j] = p[at & 0x1FFFu];
    }
    uint32_t t = (op == 0xDC ? b[2] << 16 : k) | b[0] | b[1] << 8;
#if defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 25   /* (a deliberate error, never in a real build: an indirect jump lands a byte late) */
    t = (t & 0xFF0000u) | ((t + 1u) & 0xFFFFu);
#endif
    if (!jit_xfer_ok(t)) return 0;
    if (op == 0xFC && cpu_dispatch_inline_arg_bytes(t)) t |= 1u << 31;
    return t;
}
#endif
static void jit_exit_xfer(uint32_t target, uint32_t last_pc24) {
#ifdef N64_JIT_EXITS
    { int lo = jaddr(&g_jit816_exit[s_jit_exit_kind]); J_LW(JT0, lo, JB); J_ADDIU(JT0, JT0, 1); J_SW(JT0, lo, JB); }
#endif
    jli(JT8, target & 0xFFFFu);
    { const int lo = jaddr(&s_jit_in); J_LW(JT1, lo, JB); }
    J_SH(JT8, (int)offsetof(Interp816, pc), JT1);
    jli(JT0, last_pc24);
    { const int lo = jaddr(&g_jit816_prev); J_SW(JT0, lo, JB); }
    jli(JT4, ((last_pc24 ^ target) & 0xFF0000u) ? 0xFFFFu : (last_pc24 & 0xFFFFu));
#if defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 21   /* (a deliberate error, never in a real build: a transfer chains past a due event) */
    J_ORI(JR, JZERO, 0x7fff);
#endif
    J_MOVE(JT5, JT8);
    jj(s_jit_xchain);
    J_LUI(JT2, (int)((target >> 16) & 0xFFu));
}
#endif
/* The instructions of a block that starts at pc24: their addresses (and the
 * address after the last), lengths and operations. count: note the opcode
 * that ended it. */
static int jit_scan(uint32_t pc24, const uint8_t *pg, bool mf, bool xf, bool count,
                    uint16_t *ipc, uint8_t *ilen, JitOp *iop) {
    const uint32_t bank = pc24 & 0xFF0000u;
    int n = 0;
    uint32_t pc = pc24 & 0xFFFFu;
    const uint32_t page_end = (pc | 0x1FFFu) + 1;
    while (n < kJitMaxInsns) {
        const uint8_t opc = pg[pc & 0x1FFFu];
        const JitOp o = jit_decode(opc);
        if (o.op == JO_NONE || (k_burst_stop[opc] && !jit_op_xfer(o.op))) { if (count) g_jit816_ended[opc]++; break; }
        /* A return is a block of its own: it may have to leave before it
         * does anything (s_jit_ret_limit), which only a block's first
         * instruction can (nothing of an instruction before it is pending). */
        if ((o.op == JO_RTS || o.op == JO_RTL) && n) break;
        if ((o.mode == JM_XABS || o.mode == JM_XLONG) && !jit_xfer_ok(jit_xfer_target(bank | pc, pg, o))) {
            if (count) g_jit816_ended[opc]++;
            break;
        }
        const bool byte = jit_op_x(o.op) ? xf : mf;
        const int len = o.mode == JM_NONE ? 1 : o.mode == JM_IMM ? (byte ? 2 : 3) :
                        (o.mode == JM_DP || o.mode == JM_DPX || o.mode == JM_DPY || o.mode == JM_REL || o.mode == JM_IMM8 ||
                         jit_mode_ptr(o.mode) || o.mode == JM_SR) ? 2 :
                        (o.mode == JM_ALX || o.mode == JM_XLONG || o.mode == JM_AL) ? 4 : 3;
        if (pc + (uint32_t)len > page_end) break;
        /* SEP and REP of N or Z have no translation (they go through the
         * whole status byte). */
        if ((o.op == JO_SEP || o.op == JO_REP) && (pg[(pc + 1) & 0x1FFFu] & 0x82u)) { if (count) g_jit816_ended[opc]++; break; }
#ifdef N64_STATE_AT_PC
        if ((bank | pc) == (uint32_t)(N64_STATE_AT_PC)) break;
#endif
        ipc[n] = (uint16_t)pc; ilen[n] = (uint8_t)len; iop[n] = o;
        n++;
        pc += (uint32_t)len;
        if (jit_op_ends(o.op)) {
#if SNESRECOMP_JIT_CALL_CONT
            /* (a call: the block goes on with what the return comes back to,
             * unless the routine takes inline arguments -- then what follows
             * the call is data) */
            if ((o.op == JO_JSR || o.op == JO_JSL) &&
                !cpu_dispatch_inline_arg_bytes(jit_xfer_target(bank | (pc - (uint32_t)len), pg, o))) {
                continue;
            }
#endif
            break;
        }
    }
    ipc[n] = (uint16_t)pc;
    return n;
}

/* Translate the block that starts at pc24 (page pg, widths mf/xf). Returns
 * the number of instructions translated (0: none). */
/* dl: the direct page register's low byte is not 0 (a direct-page access
 * then costs a cycle more). Part of a block's key: nothing a block runs
 * changes D. */
/* A push's and a pull's stores and reads through the bus routines (the
 * general form; the dense form's way round when S is not in WRAM). Push:
 * the value in s3, S in s2; leaves s2 = S less the bytes pushed (not
 * masked). Pull: S in s2; leaves the value in s3 and s2 = the new S. */
static void jit_push_general(bool byte, uint32_t last_adr, uint8_t last_byte, int len) {
    if (byte) {
        J_MOVE(JA1, JS3); jli(JV1, (last_adr & 0xFFFFFFu) << 8 | last_byte); J_ORI(JT5, JZERO, len); jjal_code(s_jit_st8); J_MOVE(JA0, JS2);
        J_ADDIU(JS2, JS2, -1);
    } else {                                         /* high byte, then low */
        J_SRL(JA1, JS3, 8); jli(JV1, (last_adr & 0xFFFFFFu) << 8 | last_byte); J_ORI(JT5, JZERO, len); jjal_code(s_jit_st8); J_MOVE(JA0, JS2);
        J_ADDIU(JS2, JS2, -1); J_ANDI(JS2, JS2, 0xffff);
        J_MOVE(JA1, JS3); J_MOVE(JV1, JZERO); J_MOVE(JT5, JZERO); jjal_code(s_jit_st8); J_MOVE(JA0, JS2);
        J_ADDIU(JS2, JS2, -1);
    }
}
static void jit_pull_general(bool byte, uint32_t last_adr, uint8_t last_byte) {
    J_ADDIU(JS2, JS2, 1); J_ANDI(JS2, JS2, 0xffff);
    jit_read(true, JS2, 0, last_adr, last_byte);
    J_MOVE(JS3, JV0);
    if (!byte) {                                     /* low byte, then high (two byte reads, as pullWord) */
        J_ADDIU(JS2, JS2, 1); J_ANDI(JS2, JS2, 0xffff);
        /* (through the C function: the bus latch is the first read's now, not the operand's) */
        { const int lo = jaddr(&s_interp_bus_master); J_SD(JZERO, lo, JB); }
        jjal_code(s_jit_c[JC_RD8]); J_MOVE(JA0, JS2);
        if (JIT_TIME) { const int lo = jaddr(&s_interp_bus_master); J_LD(JT0, lo, JB); J_ADDU(JS4, JS4, JT0); }
        J_SLL(JV0, JV0, 8); J_OR(JS3, JS3, JV0);
    }
}
/* The dense form of the two (SNESRECOMP_JIT_DENSE; the context gives plain
 * WRAM stores): bank 0 below $2000 is WRAM whatever the data bank, so when S
 * and the bytes' addresses are there -- tested as the instruction runs, S is
 * not part of a block's key -- they are stored or loaded at the host
 * address, leaving what the bus routines leave (the latch, the write count,
 * the accesses' clocks; the bus address by the exit's stub, from the new S).
 * Otherwise the branch to lgen, where the general form is, out of line.
 * False (nothing emitted): WRAM's host address does not let the bytes be
 * reached from one base. */
static bool jit_stack_dense(bool is_push, bool byte, int lgen) {
    const uint32_t ram = (uint32_t)(uintptr_t)g_snes->ram;
    const int hi = (int)(((ram + 0x8000u) >> 16) & 0xffffu), lo = (int)(int16_t)(ram & 0xffffu);
    const int nb = byte ? 1 : 2, speed = (int)cpu_region_speed_inline(0x000100u);
    if (lo - 1 < -32768 || lo + 2 > 32767) return false;
    if (is_push) {
        if (byte) J_SLTIU(JT1, JS2, 0x2000);
        else { J_ADDIU(JT1, JS2, -1); J_SLTIU(JT1, JT1, 0x1fff); }   /* S and S-1 below $2000, and S not 0 */
        jbr(4, JT1, JZERO, lgen);
        J_LUI(JAT, hi);
        J_ADDU(JAT, JAT, JS2);
        if (byte) J_SB(JS3, lo, JAT);
        else { J_SRL(JT0, JS3, 8); J_SB(JT0, lo, JAT); J_SB(JS3, lo - 1, JAT); }   /* high byte at S, low at S-1 */
        if (JIT_LATCH) { const int l = jaddr(&g_open_bus); J_SB(JS3, l, JB); }
        { const int l = jaddr(&g_interp_bridge_write_epoch); J_LD(JT2, l, JB); jI(25, JT2, JT2, nb); J_SD(JT2, l, JB); }
        if (JIT_TIME) J_ADDIU(JS4, JS4, speed * nb);
        J_ADDIU(JS2, JS2, -nb);
    } else {
        J_SLTIU(JT1, JS2, 0x2000 - nb);                              /* S+1 (and S+2) below $2000 */
        jbr(4, JT1, JZERO, lgen);
        J_LUI(JAT, hi);
        J_ADDU(JAT, JAT, JS2);
        J_LBU(JS3, lo + 1, JAT);
        if (byte) { if (JIT_LATCH) { const int l = jaddr(&g_open_bus); J_SB(JS3, l, JB); } }
        else {
            J_LBU(JT0, lo + 2, JAT);
            if (JIT_LATCH) { const int l = jaddr(&g_open_bus); J_SB(JT0, l, JB); }
            J_SLL(JT0, JT0, 8); J_OR(JS3, JS3, JT0);
        }
        if (JIT_TIME) J_ADDIU(JS4, JS4, speed * nb);
        J_ADDIU(JS2, JS2, nb);
    }
    return true;
}
/* The dense read of a pointer in the direct page (SNESRECOMP_JIT_DENSE:
 * D = 0, so the pointer is in WRAM's first page or, with an 8-bit X added,
 * its second): (dp), (dp),Y, (dp,X) -- nb 2 -- and [dp], [dp],Y -- nb 3.
 * The pointer in v0; left as the C read leaves it: the bus latch (its last
 * byte), and its accesses' clocks added to the instruction's (s4). The data
 * access that follows is the general one. False (nothing emitted): the
 * bytes' host addresses do not share their upper half. idx: JCX or -1. */
static bool jit_ptr_dense(uint32_t dp, int nb, int idx) {
    const uint32_t host = (uint32_t)(uintptr_t)g_snes->ram + dp;
    const int hi = (int)(((host + 0x8000u) >> 16) & 0xffffu), lo = (int)(int16_t)(host & 0xffffu);
    if ((int)((((host + (uint32_t)nb - 1u) + 0x8000u) >> 16) & 0xffffu) != hi || lo + nb - 1 > 32767) return false;
    J_LUI(JAT, hi);
    if (idx >= 0) J_ADDU(JAT, JAT, idx);
    J_LBU(JV0, lo, JAT);
    J_LBU(JT1, lo + 1, JAT);
    if (nb == 3) J_LBU(JT2, lo + 2, JAT);
    if (JIT_LATCH) { const int l = jaddr(&g_open_bus); J_SB(nb == 3 ? JT2 : JT1, l, JB); }
    J_SLL(JT1, JT1, 8); J_OR(JV0, JV0, JT1);
    if (nb == 3) { J_SLL(JT2, JT2, 16); J_OR(JV0, JV0, JT2); }
    if (JIT_TIME) J_ADDIU(JS4, JS4, (int)cpu_region_speed_inline(dp) * nb);
    g_jit816_dense_kind[6]++;
    return true;
}
/* Does the instruction make bus accesses as it runs (data, a push, a pull)? */
static bool jit_op_bus(JitOp o) {
    const bool dpm = o.mode == JM_DP || o.mode == JM_DPX || o.mode == JM_DPY;
    const bool data = dpm || jit_mode_ptr(o.mode) || o.mode == JM_ABS || o.mode == JM_ABX || o.mode == JM_ABY ||
                      o.mode == JM_ALX || o.mode == JM_AL || o.mode == JM_SR;
    const bool push = o.op == JO_PHA || o.op == JO_PHX || o.op == JO_PHY ||
                      o.op == JO_PHB || o.op == JO_PHK || o.op == JO_PHD || o.op == JO_PHP;
    const bool pull = o.op == JO_PLA || o.op == JO_PLX || o.op == JO_PLY ||
                      o.op == JO_PLB || o.op == JO_PLD || o.op == JO_PLP;
    return data || push || pull;
}
/* A dense operand's bytes are reached from one lui (and, indexed, one add):
 * true when the last byte's host address has the same upper half as the
 * first's. (Not so for one address in 65,536; the general form serves it.) */
static bool jit_dense_one_base(int mode, bool byte, uint32_t host) {
    (void)mode;
    return byte || (((host + 0x8000u) >> 16) == ((host + 1u + 0x8000u) >> 16) && (host & 0xffffu) != 0x7fffu);
}
/* A read-modify-write's operation: the value read in v0, the result in t0
 * (not yet masked), C and (TSB, TRB) Z set. */
static void jit_rmw_op(int op, bool byte, uint32_t m) {
    switch (op) {
    case JO_ASL: {
        J_SLL(JT0, JV0, 1);
        const int cd = jit_c_dst(JT1);
        J_SRL(cd, JT0, byte ? 8 : 16); J_ANDI(cd, cd, 1); jit_c_put(cd);
        break; }
    case JO_ROL: {
        const int cin = jit_c_get(JT2);
        J_SLL(JT0, JV0, 1); J_OR(JT0, JT0, cin);
        const int cd = jit_c_dst(JT1);
        J_SRL(cd, JT0, byte ? 8 : 16); J_ANDI(cd, cd, 1); jit_c_put(cd);
        break; }
    case JO_LSR: {
        J_ANDI(JT0, JV0, (int)m);
        const int cd = jit_c_dst(JT1);
        J_ANDI(cd, JT0, 1); jit_c_put(cd);
        J_SRL(JT0, JT0, 1);
        break; }
    case JO_ROR:
        if (SNESRECOMP_JIT_C_REG && s_jit_cache) {   /* (the old carry into place before the new one is written) */
            J_SLL(JT2, JCC, byte ? 7 : 15);
            J_ANDI(JT0, JV0, (int)m);
            J_ANDI(JCC, JT0, 1);
            J_SRL(JT0, JT0, 1); J_OR(JT0, JT0, JT2);
            break;
        }
        J_MFC1(JT2, FC);
        J_ANDI(JT0, JV0, (int)m);
        J_ANDI(JT1, JT0, 1); J_MTC1(JT1, FC);
        J_SRL(JT0, JT0, 1);
        J_SLL(JT2, JT2, byte ? 7 : 15); J_OR(JT0, JT0, JT2);
        break;
    case JO_TSB: case JO_TRB:
        /* Z from A & value (N stays): the lazy register as (N ? 0x10000 : 0) | (Z ? 0 : 1) */
        J_MFC1(JT2, FA); J_ANDI(JT2, JT2, (int)m);
        J_AND(JT1, JT2, JV0); J_SLTU(JT1, JZERO, JT1);
        J_MFC1(JT3, FNZ);
        J_SRL(JT3, JT3, 15); J_SLTU(JT3, JZERO, JT3); J_SLL(JT3, JT3, 16);
        J_OR(JT1, JT1, JT3); J_MTC1(JT1, FNZ);
        if (op == JO_TSB) J_OR(JT0, JV0, JT2);
        else { J_NOR(JT2, JT2, JZERO); J_AND(JT0, JV0, JT2); }
        break;
    default:
        J_ADDIU(JT0, JV0, op == JO_INC ? 1 : -1);
        break;
    }
}
/* The flags an instruction reads and the ones it writes whole (kJitFlag*),
 * for SNESRECOMP_JIT_DEAD_FLAGS. Not listed: reads all, writes none. */
static void jit_flag_use(JitOp o, uint8_t *rd, uint8_t *wr) {
    switch (o.op) {
    case JO_LDA: case JO_LDX: case JO_LDY: case JO_AND: case JO_ORA: case JO_EOR:
    case JO_INX: case JO_INY: case JO_DEX: case JO_DEY: case JO_TAX: case JO_TAY: case JO_TXA: case JO_TYA:
    case JO_TXY: case JO_TYX: case JO_INCA: case JO_DECA: case JO_INC: case JO_DEC:
    case JO_PLA: case JO_PLX: case JO_PLY:
        *rd = 0; *wr = kJitFlagNZ; break;
    case JO_CMP: case JO_CPX: case JO_CPY: case JO_ASLA: case JO_LSRA: case JO_ASL: case JO_LSR:
        *rd = 0; *wr = kJitFlagNZ | kJitFlagC; break;
    case JO_ROLA: case JO_RORA: case JO_ROL: case JO_ROR:
        *rd = kJitFlagC; *wr = kJitFlagNZ | kJitFlagC; break;
    case JO_ADC: case JO_SBC:
        *rd = kJitFlagC; *wr = kJitFlagAll; break;
    case JO_CLC: case JO_SEC: *rd = 0; *wr = kJitFlagC; break;
    case JO_CLV: *rd = 0; *wr = kJitFlagV; break;
    case JO_STA: case JO_STX: case JO_STY: case JO_STZ: case JO_NOP: case JO_PHA: case JO_PHX: case JO_PHY:
        *rd = 0; *wr = 0; break;
    default: *rd = kJitFlagAll; *wr = 0; break;
    }
}
/* An instruction of a run that cannot leave the block, whose flag writes
 * may be left out: a register or immediate form of the listed operations. */
static bool jit_flag_pure(JitOp o) {
    if (o.mode != JM_NONE && o.mode != JM_IMM) return false;
    switch (o.op) {
    case JO_LDA: case JO_LDX: case JO_LDY: case JO_AND: case JO_ORA: case JO_EOR:
    case JO_CMP: case JO_CPX: case JO_CPY: case JO_ADC: case JO_SBC:
    case JO_INX: case JO_INY: case JO_DEX: case JO_DEY: case JO_TAX: case JO_TAY: case JO_TXA: case JO_TYA:
    case JO_TXY: case JO_TYX: case JO_CLC: case JO_SEC:
    case JO_ASLA: case JO_LSRA: case JO_ROLA: case JO_RORA: case JO_INCA: case JO_DECA: case JO_NOP:
        return true;
    default: return false;
    }
}
/* SNESRECOMP_JIT_LIFT >= 4, in a dense block: a load, store or
 * read-modify-write whose data is plain WRAM by the lifter's rules
 * (kLiftAssumeDense; the dense forms'), so it can be part of a run. The
 * lowering refuses the run if the lifter does not prove it. */
static bool jit_lift_mem(JitOp o, const uint8_t *pg, uint16_t pc, bool mf, bool xf) {
    switch (o.op) {
    case JO_LDA: case JO_LDX: case JO_LDY: case JO_STA: case JO_STX: case JO_STY: case JO_STZ:
    case JO_AND: case JO_ORA: case JO_EOR: case JO_ADC: case JO_SBC: case JO_CMP: case JO_CPX: case JO_CPY:
    case JO_INC: case JO_DEC: case JO_ASL: case JO_LSR: case JO_ROL: case JO_ROR:
        break;
    default: return false;
    }
    const uint32_t nb = (jit_op_x(o.op) ? xf : mf) ? 1u : 2u;
    const uint32_t w = pg[(pc + 1u) & 0x1FFFu] | (uint32_t)pg[(pc + 2u) & 0x1FFFu] << 8;
    const uint32_t l = w | (uint32_t)pg[(pc + 3u) & 0x1FFFu] << 16;
    /* (only where the templates take their dense form too, which has no
     * event test: a lowered run has none inside it, so an event is taken at
     * the same instruction as in the reference) */
    const bool m_al = o.mode == JM_AL || o.mode == JM_ALX;
    const bool m_dp = o.mode == JM_DP || o.mode == JM_DPX || o.mode == JM_DPY;
    if (!jit_dense_one_base(o.mode, nb == 1u, (uint32_t)(uintptr_t)g_snes->ram +
                            (m_al ? (l - 0x7E0000u) : m_dp ? (w & 0xffu) : w))) return false;
    switch (o.mode) {
    case JM_DP: return true;
    case JM_DPX: case JM_DPY: return xf;
    case JM_ABS: return w + nb <= 0x2000u;
    case JM_ABX: case JM_ABY: return xf && w + 255u + nb <= 0x2000u;
    case JM_AL: return (l >> 17) == 0x3fu && l + nb <= 0x800000u;
    case JM_ALX: return xf && (l >> 17) == 0x3fu && l + 255u + nb <= 0x800000u;
    default: return false;
    }
}
/* SNESRECOMP_JIT_LIFT=1 (docs/n64/LIFTING_TRANSLATOR.md, stage 1b): a run
 * of two or more register and immediate instructions that cannot leave the
 * block is lifted to the IR and lowered as one piece (jit816_lift.inc); the
 * instructions after the run's first are not entries. 2 (stage 2): and a run
 * of one or more followed by a conditional branch is lowered with it (the
 * branch tests the value the run computed), with the flags written back
 * only if read after the branch (liveness through the block's forward
 * branches). 3 (stage 3): flags read only where a lowered branch leaves
 * the block (out of it, or a loop's laps) are written on that way out.
 * 4 (stage 4): in a dense block, loads, stores and read-modify-writes of
 * plain WRAM are part of runs (jit_lift_mem), lowered to host loads and
 * stores with the write count added once a run. 0 is the reference. */
#ifndef SNESRECOMP_JIT_LIFT
#define SNESRECOMP_JIT_LIFT 0
#endif
#if SNESRECOMP_JIT_LIFT
#if !SNESRECOMP_HLE_DRAFT || !SNESRECOMP_JIT_STEP_RUN || SNESRECOMP_JIT_BLOCK_TIME < 2 || SNESRECOMP_JIT_SOFT_REFRESH
#error "SNESRECOMP_JIT_LIFT is for the HLE draft (no clock in blocks) with SNESRECOMP_JIT_STEP_RUN and SNESRECOMP_JIT_BLOCK_TIME 2"
#endif
/* (the lowering's view of the host: WRAM's address, and what a store
 * leaves as the dense forms leave it) */
#define JL_RAM_HOST() ((uint32_t)(uintptr_t)g_snes->ram)
#define JL_EPOCH_ADD(n) do { const int lo_ = jaddr(&g_interp_bridge_write_epoch); \
    J_LD(JT5, lo_, JB); jI(25, JT5, JT5, (int)(n)); J_SD(JT5, lo_, JB); } while (0)
#define JL_RMW_PC(ia) do { jli(JT5, (ia)); { const int lo_ = jaddr(&g_interp_wlog_pc24); J_SW(JT5, lo_, JB); } \
    { const int lo_ = jaddr(&g_interp816_cur_pc); J_SW(JT5, lo_, JB); } } while (0)
#include "jit816_lift.inc"
#endif
/* A conditional branch's flag: from the run lowered with it (SNESRECOMP_JIT_LIFT 2), or as jit_branch_flag finds it. */
static int s_jl_breg = -1, s_jl_bxor;
#if SNESRECOMP_JIT_LIFT
/* The keys of instructions inside lowered runs (no entry there). The first
 * visit to one makes a block at once, as a second visit would: without
 * lifting it would have been an entry of the block it is in, run on the
 * first visit. (A key lost to another in its slot is only made a visit
 * later; SMW's wait loop was such a case, its wait counted 14 steps short.) */
enum { kJlMid = 512 };
static uint32_t s_jl_mid[kJlMid];
static inline uint32_t *jl_mid_slot(uint32_t key) { return &s_jl_mid[(key * 2654435761u) >> 23 & (kJlMid - 1u)]; }
#endif
static int jit_branch_flag_lift(int sel, int *want) {
    if (s_jl_breg < 0) return jit_branch_flag(sel, want);
    const int r = s_jl_breg;
    *want ^= s_jl_bxor;
    s_jl_breg = -1;
    return r;
}
#if SNESRECOMP_JIT_LIFT
#define JIT_LIFT_PENDING() jit_lift_pending()
#else
#define JIT_LIFT_PENDING() ((void)0)
#endif
#define JIT_BRANCH_FLAG(sel_, want_) (SNESRECOMP_JIT_LIFT ? jit_branch_flag_lift(sel_, want_) : jit_branch_flag(sel_, want_))
static int jit_translate(uint32_t pc24, const uint8_t *pg, bool mf, bool xf, bool dl, bool place, bool dense_key) {
    const uint32_t w_block = s_jit_n;
    const uint32_t mx = (mf ? 2u : 0u) | (xf ? 1u : 0u);
    const uint32_t bank = pc24 & 0xFF0000u;
    uint16_t ipc[kJitMaxInsns + 1];
    uint8_t ilen[kJitMaxInsns];
    JitOp iop[kJitMaxInsns];
    int n = jit_scan(pc24, pg, mf, xf, true, ipc, ilen, iop);
    if (!n) return 0;
    /* A loop reached past its head (the big loop ran the head): if a branch
     * in the block goes back to just before it, start the block there, so
     * that the loop is inside it. The block must still contain pc24. */
    for (int i = 0; i < n; i++) {
        if (iop[i].mode != JM_REL) continue;
        const uint16_t target = (uint16_t)(ipc[i] + 2 + (int8_t)pg[(ipc[i] + 1) & 0x1FFFu]);
        if (target >= ipc[0] || ipc[0] - target > 96 || ((target ^ ipc[0]) & 0xE000u)) continue;
        uint16_t ipc2[kJitMaxInsns + 1];
        uint8_t ilen2[kJitMaxInsns];
        JitOp iop2[kJitMaxInsns];
        const int n2 = jit_scan(bank | target, pg, mf, xf, false, ipc2, ilen2, iop2);
        bool has_start = false, has_branch = false;
        for (int j = 0; j < n2; j++) {
            if (ipc2[j] == ipc[0]) has_start = true;
            if (ipc2[j] == ipc[i]) has_branch = true;
        }
        if (has_start && has_branch) {
            n = n2;
            memcpy(ipc, ipc2, sizeof ipc); memcpy(ilen, ilen2, sizeof ilen); memcpy(iop, iop2, sizeof iop);
        }
        break;
    }

    s_jit_nlabels = 0; s_jit_nfix = 0;
    s_jit_cache = SNESRECOMP_JIT_AXY_REGS != 0;
    /* Dense: not a block that changes D or the data bank. */
    bool dense = dense_key;
    for (int i = 0; i < n; i++)
        if (iop[i].op == JO_TCD || iop[i].op == JO_PLD || iop[i].op == JO_PLB) dense = false;
    int ldense[kJitMaxInsns];             /* a dense instruction's way out at the event: the bus address first */
    uint32_t dbus[kJitMaxInsns];          /* its last access's address (0xFFFFFFFF: not dense); bit 24: in the data bank */
    uint16_t icost[kJitMaxInsns];         /* an instruction's dearest cost, clocks (SNESRECOMP_JIT_BLOCK_TIME) */
    uint32_t bback_at[3 * kJitMaxInsns]; uint8_t bback_tl[3 * kJitMaxInsns]; int nbback = 0;   /* time tests against a bound: where each is, and the instruction whose bound it wants */
    bool notest[kJitMaxInsns];            /* the instruction does not test the time itself (SNESRECOMP_JIT_BLOCK_TIME 2) */
    /* An instruction's test of the time, leaving for `to_` with t0 = its
     * index (the delay slot). When the instruction after it may be one that
     * does not test (not known until that one is translated: no bus access,
     * or any in a dense block), the test is "more time than that run's
     * bound", its immediate set when the bounds are known (bback_*). */
    #define JIT_TIME_TEST(i_, to_) do { \
        const bool run_ = SNESRECOMP_JIT_BLOCK_TIME >= 2 && !kJitBias && (i_) + 1 < n && \
                          !jit_op_xfer(iop[(i_) + 1].op) && iop[(i_) + 1].op != JO_BR && iop[(i_) + 1].op != JO_BRA && \
                          (!jit_op_bus(iop[(i_) + 1]) || dense); \
        if (run_) { \
            bback_at[nbback] = s_jit_n; bback_tl[nbback++] = (uint8_t)((i_) + 1); \
            jI(10, JR, JAT, 0);                       /* slti at, JR, bound + 1 */ \
            jbr(5, JAT, JZERO, (to_)); \
        } else if (kJitBias) jbr(1, JR, JZERO, (to_)); \
        else jbr(6, JR, JZERO, (to_));                /* blez: the event */ \
        J_ORI(JT0, JZERO, (i_)); } while (0)
    uint8_t dkind[kJitMaxInsns];          /* a dense instruction's kind (g_jit816_dense_kind) */
    bool sbyte[kJitMaxInsns];
    int sgen[kJitMaxInsns], sjoin[kJitMaxInsns];   /* a dense push's or pull's general form, out of line (-1: none), and where it comes back */
    for (int i = 0; i < n; i++) { ldense[i] = -1; dbus[i] = 0xFFFFFFFFu; sgen[i] = -1; notest[i] = false; }
    int label[kJitMaxInsns + 1], lexit[kJitMaxInsns];
    for (int i = 0; i <= n; i++) label[i] = jlabel();
    const int lthunk_next = jlabel(), lthunk_to = jlabel(), lsoft = jlabel();
    uint32_t tab[kJitMaxInsns];
    memset(tab, 0, sizeof tab);
    uint32_t at[kJitMaxInsns];
    /* SNESRECOMP_JIT_STEP_RUN: the steps the current run owes the count
     * (spend), what it owed before each instruction (pendb), the runs'
     * starts (a branch target inside the block), each instruction's entry
     * (jpend: pendb as JitEntry.n bits). */
    int spend = 0;
    uint8_t pendb[kJitMaxInsns];
    bool rstart[kJitMaxInsns + 1];
    uint32_t jpend[kJitMaxInsns];          /* (as JitEntry.n bits) */
    memset(pendb, 0, sizeof pendb); memset(rstart, 0, sizeof rstart);
    if (SNESRECOMP_JIT_STEP_RUN)
        for (int i = 0; i < n; i++) {
            if (iop[i].op != JO_BR && iop[i].op != JO_BRA) continue;
            const uint16_t target = (uint16_t)(ipc[i] + 2 + (int8_t)pg[(ipc[i] + 1) & 0x1FFFu]);
            for (int j = 0; j < n; j++) if (ipc[j] == target) rstart[j] = true;
        }
    #define JSTEP_ADD (SNESRECOMP_JIT_STEP_RUN ? spend + 1 : 1)   /* a run's last instruction: the run and itself */

    uint8_t fdead[kJitMaxInsns];          /* SNESRECOMP_JIT_DEAD_FLAGS: each instruction's dead flag writes */
    memset(fdead, 0, sizeof fdead);
    if (SNESRECOMP_JIT_DEAD_FLAGS && SNESRECOMP_JIT_BLOCK_TIME >= 2 && !kJitBias) {
        uint8_t before = kJitFlagAll;     /* live before the instruction after this one (all, past the end) */
        for (int i = n - 1; i >= 0; i--) {
            uint8_t rd, wr;
            jit_flag_use(iop[i], &rd, &wr);
            const bool pure = jit_flag_pure(iop[i]);
            const uint8_t after = pure ? before : (uint8_t)kJitFlagAll;   /* (it can leave: everything is read) */
            if (pure) {
#if defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 9   /* (a deliberate error, never in a real build: every such write taken as dead) */
                fdead[i] = wr;
#else
                fdead[i] = (uint8_t)(wr & ~after);
#endif
                if (wr) g_jit816_deadflags[3]++;
                if (fdead[i] & kJitFlagNZ) g_jit816_deadflags[0]++;
                if (fdead[i] & kJitFlagC) g_jit816_deadflags[1]++;
                if (fdead[i] & kJitFlagV) g_jit816_deadflags[2]++;
            }
            before = (uint8_t)(rd | (after & ~wr));
        }
    }
    /* SNESRECOMP_JIT_LIFT: the runs to lower (lrun: a run's length at its
     * first instruction; lin: in a run). Not across a branch target or the
     * address the block was made for. */
    uint8_t lrun[kJitMaxInsns];
    bool lin[kJitMaxInsns];
    int lbr[kJitMaxInsns];                /* the conditional branch a run is lowered with (-1: none) */
    uint8_t blive[kJitMaxInsns];          /* the flags that may be read after each instruction, over the block's branches */
    uint8_t bstay[kJitMaxInsns];          /* a conditional branch's: those read where it stays in the block (the rest only where it leaves) */
    memset(lrun, 0, sizeof lrun); memset(lin, 0, sizeof lin);
    for (int i = 0; i < n; i++) lbr[i] = -1;
#if SNESRECOMP_JIT_LIFT
    {   /* Flag liveness backwards, through forward branches inside the block.
         * Everything is live where the block can be left: past its end, after
         * an instruction that can leave (not jit_flag_pure: as the dead flag
         * pass takes it), and on a branch out of the block or back (a loop
         * leaves after its laps). */
        uint8_t livein[kJitMaxInsns + 1];
        memset(livein, kJitFlagAll, sizeof livein);
        /* (twice: a loop's head is known on the second pass; from all live
         * downwards, so what is found is never less than the truth) */
        for (int pass = 0; pass < (SNESRECOMP_JIT_LIFT >= 3 ? 2 : 1); pass++)
        for (int i = n - 1; i >= 0; i--) {
            uint8_t rd, wr, after;
            bstay[i] = kJitFlagAll;
            if (iop[i].op == JO_BR) {
                static const uint8_t k_sel[4] = { kJitFlagNZ, kJitFlagV, kJitFlagC, kJitFlagNZ };
                const uint8_t opc = pg[ipc[i] & 0x1FFFu];
                const uint16_t target = (uint16_t)(ipc[i] + 2 + (int8_t)pg[(ipc[i] + 1) & 0x1FFFu]);
                int tl = -1;
                for (int j = 0; j < n; j++) if (ipc[j] == target) tl = j;
                /* in: the next instruction (past the end: the block is left), the
                 * target inside; a branch out or back (a loop's laps) can leave */
                bstay[i] = (uint8_t)(livein[i + 1] | (tl >= 0 ? livein[tl] : 0));
                after = (uint8_t)(bstay[i] | ((tl < 0 || tl <= i) ? kJitFlagAll : 0));
                rd = k_sel[opc >> 6]; wr = 0;
            } else if (jit_flag_pure(iop[i])) {
                jit_flag_use(iop[i], &rd, &wr);
                after = livein[i + 1];
            } else {
                jit_flag_use(iop[i], &rd, &wr);
                after = kJitFlagAll;
            }
            blive[i] = after;
            livein[i] = (uint8_t)(rd | (after & ~wr));
        }
    }
    /* The runs: pure instructions, two or more, or one or more followed by
     * a conditional branch (lowered with it). Not across a branch target or
     * the address the block was made for (it stays an entry). */
    for (int i = 0; i < n;) {
        int j = i;
        while (j < n && (jit_flag_pure(iop[j]) ||
                         (SNESRECOMP_JIT_LIFT >= 4 && dense && s_jit_cache && jit_lift_mem(iop[j], pg, ipc[j], mf, xf))) &&
               (j == i || (!rstart[j] && ipc[j] != (uint16_t)pc24))) j++;
        const bool br = j > i && j < n && iop[j].op == JO_BR && !rstart[j] && ipc[j] != (uint16_t)pc24 && SNESRECOMP_JIT_LIFT >= 2;
        if (j - i >= 2 || br) {
            lrun[i] = (uint8_t)(j - i); for (int k = i; k < j; k++) lin[k] = true;
            if (br) { lbr[i] = j; lin[j] = true; }
        }
        i = j > i ? j : i + 1;
    }
#else
    memset(blive, kJitFlagAll, sizeof blive);
#endif
    for (int i = 0; i < n; i++) {
        const uint32_t ia = bank | ipc[i];
        const uint8_t opc = pg[ipc[i] & 0x1FFFu];
        const uint8_t b1 = ilen[i] > 1 ? pg[(ipc[i] + 1) & 0x1FFFu] : 0;
        const uint8_t b2 = ilen[i] > 2 ? pg[(ipc[i] + 2) & 0x1FFFu] : 0;
        const JitOp o = iop[i];
        /* (the direct page register is a word and the bank and status
         * registers bytes, whatever the widths: their cycles are the table's) */
        const bool wfix = o.op == JO_PHD || o.op == JO_PLD;
        const bool bfix = o.op == JO_PHB || o.op == JO_PHK || o.op == JO_PHP || o.op == JO_PLB || o.op == JO_PLP;
        const bool byte = wfix ? false : bfix ? true : jit_op_x(o.op) ? xf : mf;
        const uint32_t m = byte ? 0xffu : 0xffffu;
        g_jit816_xlat[opc] = 1;
        if (SNESRECOMP_JIT_STEP_RUN) {
            if (i > 0 && (iop[i - 1].op == JO_BR || iop[i - 1].op == JO_BRA || jit_op_xfer(iop[i - 1].op))) spend = 0;   /* (they end the run on every path) */
            if (rstart[i] && spend) { J_ADDIU(JS1, JS1, spend); spend = 0; }   /* a branch target: the count is whole there */
            pendb[i] = (uint8_t)spend;
        }
        jbind(label[i]);
        at[i] = s_jit_n;
        lexit[i] = jlabel();
        s_jit_dead = fdead[i];
        const uint32_t w_start = s_jit_n;
#if defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 27   /* (a deliberate error, never in a real build: carry cleared where a call returns to) */
        if (i > 0 && (iop[i - 1].op == JO_JSR || iop[i - 1].op == JO_JSL)) J_MTC1(JZERO, FC);
#endif

        /* Clocks known now: every fetched byte's speed (an immediate's bytes
         * are fetched bytes), then 6 per internal cycle. accesses = bus
         * accesses in all, to find the internal cycles from the cycle count. */
        uint32_t fetch = 0;
        for (int b = 0; b < ilen[i]; b++) fetch += cpu_region_speed_inline(bank | ((ipc[i] + (uint32_t)b) & 0xFFFFu));
        const uint8_t b3 = ilen[i] > 3 ? pg[(ipc[i] + 3) & 0x1FFFu] : 0;
        const bool dpm = o.mode == JM_DP || o.mode == JM_DPX || o.mode == JM_DPY;
        const bool ptr = jit_mode_ptr(o.mode);
        const bool data = dpm || ptr || o.mode == JM_ABS || o.mode == JM_ABX || o.mode == JM_ABY ||
                          o.mode == JM_ALX || o.mode == JM_AL || o.mode == JM_SR;
        const bool rmw = o.op == JO_INC || o.op == JO_DEC || (o.op >= JO_ASL && o.op <= JO_TRB);
        const bool push = o.op == JO_PHA || o.op == JO_PHX || o.op == JO_PHY ||
                          o.op == JO_PHB || o.op == JO_PHK || o.op == JO_PHD || o.op == JO_PHP;
        const bool pull = o.op == JO_PLA || o.op == JO_PLX || o.op == JO_PLY ||
                          o.op == JO_PLB || o.op == JO_PLD || o.op == JO_PLP;
        const bool bus = data || push || pull;   /* makes bus accesses at run time (they leave the bus latch) */
        int cyc = cyclesPerOpcode[opc];
        int accesses = ilen[i];
        if (rmw) {
            if (!byte) cyc += 2;                  /* 16-bit: 2 extra cycles */
            accesses += byte ? 2 : 4;
        } else if (bus || o.mode == JM_IMM) {
            if (!byte && !wfix) cyc++;            /* 16-bit: 1 extra cycle */
            if (bus) accesses += byte ? 1 : 2;
        }
        if (ptr) accesses += (o.mode == JM_ILY || o.mode == JM_IDL) ? 3 : 2;   /* the pointer */
        if (o.op == JO_JSR || o.op == JO_RTS) accesses += 2;   /* the return address */
        if (o.op == JO_JSL || o.op == JO_RTL) accesses += 3;
        const int internal = cyc > accesses ? cyc - accesses : 0;
        const uint32_t fixed = fetch + (uint32_t)internal * 6u +
                               ((dl && (dpm || (ptr && o.mode != JM_ISY))) ? 6u : 0u);
        const uint32_t last_adr = bank | ((ipc[i] + ilen[i] - 1u) & 0xFFFFu);
        const uint8_t last_byte = pg[(ipc[i] + ilen[i] - 1u) & 0x1FFFu];
        /* The most this instruction can cost (SNESRECOMP_JIT_BLOCK_TIME): what is
         * known, every data access at the dearest speed, and 12 for what is added
         * as it runs (a branch taken, a page crossed, a 16-bit index). */
        icost[i] = (uint16_t)(fixed + (uint32_t)(accesses - ilen[i]) * kJitAccessMax + 12u);

#if SNESRECOMP_JIT_LIFT
        if (lrun[i]) {   /* the run, lowered here; its other instructions emit nothing */
            const int k = lrun[i], b = lbr[i];
            bool ok = false;
            if (b >= 0) {   /* with its branch: the flags read after the branch go home, the branch's comes in a register */
                const int sel = pg[ipc[b] & 0x1FFFu] >> 6;
                const uint16_t target = (uint16_t)(ipc[b] + 2 + (int8_t)pg[(ipc[b] + 1) & 0x1FFFu]);
                int tl = -1;
                for (int j = 0; j < n; j++) if (ipc[j] == target) tl = j;
                const uint8_t stay = SNESRECOMP_JIT_LIFT >= 3 ? bstay[b] : blive[b];   /* (3: the rest written where the branch leaves) */
                ok = jit_lift_run(ia, k, pg, mf, xf, stay, sel, &s_jl_breg, &s_jl_bxor, (uint8_t)(blive[b] & ~stay), tl >= 0 && tl <= b, dense);
                if (!ok) {   /* (the branch's flag is not the run's: the run alone, the flag home too) */
                    static const uint8_t k_sel[4] = { kJitFlagNZ, kJitFlagV, kJitFlagC, kJitFlagNZ };
                    s_jl_breg = -1;
                    ok = k >= 2 && jit_lift_run(ia, k, pg, mf, xf, (uint8_t)(blive[b] | k_sel[sel]), -1, NULL, NULL, 0, false, dense);
                }
            } else ok = jit_lift_run(ia, k, pg, mf, xf, blive[i + k - 1], -1, NULL, NULL, 0, false, dense);
            if (!ok) {
                for (int q = i; q < i + k; q++) lin[q] = false;
                if (b >= 0) lin[b] = false;
                lrun[i] = 0;
                g_jit816_lift[2]++;
            }
        }
        if (lin[i] && o.op != JO_BR) goto lift_step_end;
#endif
        if (o.op == JO_BR || o.op == JO_BRA) {
            /* The flag, taken when it equals bit 5 of the opcode. */
            const uint16_t target = (uint16_t)(ipc[i] + 2 + (int8_t)b1);
            int tl = -1;
            for (int j = 0; j < n; j++) if (ipc[j] == target) tl = j;
            const int ltaken = jlabel();
#if SNESRECOMP_JIT_BRANCH_LEAN
            if (tl < 0 || tl > i) {
                int want = 0, tr = JT0;
                if (o.op == JO_BR) {
                    const int sel = opc >> 6; want = (opc >> 5) & 1;
                    tr = JIT_BRANCH_FLAG(sel, &want);
                }
                if (tl > i) {   /* forward inside the block */
#if defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 24   /* (a deliberate error, never in a real build: a forward branch lands an instruction late) */
                    const int lto = label[tl + 1 <= n ? tl + 1 : tl];
#else
                    const int lto = label[tl];
#endif
                    if (o.op == JO_BR) jbr(want ? 5 : 4, tr, JZERO, lto); else jbr(4, JZERO, JZERO, lto);
                    J_ADDIU(JS1, JS1, JSTEP_ADD);                  /* (delay slot, both ways) */
                } else {        /* out of the block: over the exit when not taken */
                    if (o.op == JO_BR) { jbr(want ? 4 : 5, tr, JZERO, label[i + 1]); J_ADDIU(JS1, JS1, JSTEP_ADD); }
                    else J_ADDIU(JS1, JS1, JSTEP_ADD);
                    JIT_LIFT_PENDING();   /* (flags read only where the block is left) */
                    J_ORI(JT5, JZERO, target);
                    jbr(4, JZERO, JZERO, lthunk_to); J_ORI(JT0, JZERO, i);
                }
                jbind(ltaken);
                jbind(lexit[i]);
                tab[i] = (uint32_t)ipc[i] | (uint32_t)last_byte << 16 | (uint32_t)(ilen[i] - 1) << 24 | 1u << 26;
                g_jit816_words[3] += s_jit_n - w_start;
                continue;
            }
#endif
            if (o.op == JO_BR) {
                const int sel = opc >> 6;
                int want = (opc >> 5) & 1;
                const int tr = JIT_BRANCH_FLAG(sel, &want);
                jbr(want ? 5 : 4, tr, JZERO, ltaken);
                if (SNESRECOMP_HLE_DRAFT) J_NOP(); else   /* (the HLE draft: the CPU's work costs no clock) */
                jI(25, JR, JR, -(int)fixed);        /* (delay slot, both ways) the branch's 2 cycles */
                /* not taken */
                J_ADDIU(JS1, JS1, JSTEP_ADD);
                if (JIT_TIME) JIT_TIME_TEST(i, lthunk_next);   /* the event (blez; bltz with the bias) */
                { const int lskip = label[i + 1]; jbr(4, JZERO, JZERO, lskip); J_NOP(); }
            }
            /* taken: one more internal cycle (BRA's is in its count) */
            jbind(ltaken);
            if (!SNESRECOMP_HLE_DRAFT)
            jI(25, JR, JR, o.op == JO_BR ? -6 : -(int)fixed);   /* (a conditional branch's 2 cycles are taken above) */
            J_ADDIU(JS1, JS1, JSTEP_ADD);
            if (tl >= 0) {
                if (!JIT_TIME) J_ORI(JT4, JZERO, 1);   /* (the draft: the clock has not moved since the last test) */
                else if (kJitBias) { J_SLT(JT4, JR, JZERO); J_XORI(JT4, JT4, 1); }   /* time left (with the bias: not below zero) */
                else if (SNESRECOMP_JIT_BLOCK_TIME) {
                    /* Into the block at another instruction: as an entry there, more time than
                     * the target's bound (the immediate is set when the bounds are known). */
                    bback_at[nbback] = s_jit_n; bback_tl[nbback++] = (uint8_t)tl;
                    jI(10, JR, JT4, 0);                   /* slti t4, JR, bound + 1 */
                    J_XORI(JT4, JT4, 1);
                }
                else J_SLT(JT4, JZERO, JR);
                if (tl <= i) {
                    /* A loop inside the block. While it makes progress --
                     * A, X or Y differ from the lap before, or something
                     * was written -- it stays. A lap that changed none of
                     * them may be a wait for an interrupt: after a few of
                     * those in a row it leaves by the branch, so that the
                     * big loop's wait detector sees the loop's head. (And
                     * it leaves after kJitRunMax instructions in any case:
                     * the caller's step cap.) */
                    J_MFC1(JT0, FA); J_MFC1(JT1, FX); J_MFC1(JT2, FY);
                    J_SLL(JT1, JT1, 8); J_XOR(JT0, JT0, JT1);
                    J_SLL(JT2, JT2, 16); J_XOR(JT0, JT0, JT2);
                    { const int lo = jaddr((const uint8_t *)&g_interp_bridge_write_epoch + sizeof g_interp_bridge_write_epoch - 4);
                      J_LW(JT1, lo, JB); }
                    J_SLL(JT2, JT1, 24); J_XOR(JT0, JT0, JT2); J_XOR(JT0, JT0, JT1);
                    { const int lo = jaddr(&s_jit_fp); J_LW(JT1, lo, JB); J_SW(JT0, lo, JB); }
                    J_XOR(JT1, JT1, JT0);
                    J_LD(JT3, F_LAPS, JSP);
                    jI(4, JT1, JZERO, 2);                 /* the same as last lap: one fewer left */
                    J_ADDIU(JT3, JT3, -1);
                    J_ORI(JT3, JZERO, kJitLaps);          /* progress: the full allowance again */
                    J_SD(JT3, F_LAPS, JSP);
                    J_SLTU(JT5, JZERO, JT3);
                    J_AND(JT4, JT4, JT5);
                    J_SLTIU(JT5, JS1, kJitRunMax);
                    J_AND(JT4, JT4, JT5);
                }
                jbr(5, JT4, JZERO, label[tl]); J_NOP();
            }
            /* out of the block, to the target */
            if (o.op == JO_BR) JIT_LIFT_PENDING();
            J_ORI(JT5, JZERO, target);
            jbr(4, JZERO, JZERO, lthunk_to); J_ORI(JT0, JZERO, i);
            jbind(lexit[i]);
            tab[i] = (uint32_t)ipc[i] | (uint32_t)last_byte << 16 | (uint32_t)(ilen[i] - 1) << 24 | 1u << 26;
            g_jit816_words[3] += s_jit_n - w_start;
            continue;
        }

#if SNESRECOMP_JIT_INDIRECT
        if (o.op == JO_JIND) {
            /* The target (none: leave before the instruction). */
            const uint32_t adr16 = b1 | (uint32_t)b2 << 8;
            J_MFC1(JA1, FX);
            jli(JA2, adr16);
            jli(JA0, (uint32_t)opc << 24 | (ia & 0xFFFFFFu));
            if (SNESRECOMP_JIT_NZ_REG && s_jit_cache) J_MTC1_RAW(JCNZ, 28);   /* (a C function: a3 is its to use) */
            jjal(jit_ind_target); J_NOP();
            if (SNESRECOMP_JIT_NZ_REG && s_jit_cache) J_MFC1_RAW(JCNZ, 28);
            jbr(4, JV0, JZERO, lexit[i]);
            J_MOVE(JS3, JV0);                                   /* (delay slot) */
            /* The pointer's reads, through the bus (its latch): RAM or ROM. */
            if (opc == 0xFC || opc == 0x7C) {
                J_MFC1(JT0, FX); J_ADDIU(JT0, JT0, (int)adr16);
                J_ADDIU(JT1, JT0, 1); J_ANDI(JT1, JT1, 0xffff);
                J_ANDI(JT0, JT0, 0xffff);
                jli(JT2, bank); J_OR(JT0, JT0, JT2); J_OR(JT1, JT1, JT2);
                jit_read(false, JT0, JT1, last_adr, last_byte);
            } else {
                J_ORI(JT0, JZERO, (int)adr16); J_ORI(JT1, JZERO, (int)((adr16 + 1u) & 0xFFFFu));
                jit_read(false, JT0, JT1, last_adr, last_byte);
                if (opc == 0xDC) { J_ORI(JT0, JZERO, (int)((adr16 + 2u) & 0xFFFFu)); jit_read(true, JT0, 0, last_adr, last_byte); }
            }
            if (opc == 0xFC) {
                /* pushWord(the last operand byte's address), and the call's record */
                const uint32_t r16 = (ipc[i] + 2u) & 0xFFFFu;
                { jli(JT6, ia & 0xFFFFFFu);
                  { const int lo = jaddr(&g_interp_wlog_pc24); J_SW(JT6, lo, JB); }
                  { const int lo = jaddr(&g_interp816_cur_pc); J_SW(JT6, lo, JB); } }
                J_MFC1(JS2, FS);
                J_ORI(JA1, JZERO, (int)(r16 >> 8)); J_MOVE(JV1, JZERO); J_MOVE(JT5, JZERO);
                jjal_code(s_jit_st8); J_MOVE(JA0, JS2);
                J_ADDIU(JS2, JS2, -1); J_ANDI(JS2, JS2, 0xffff);
                J_ORI(JA1, JZERO, (int)(r16 & 0xff)); J_MOVE(JV1, JZERO); J_MOVE(JT5, JZERO);
                jjal_code(s_jit_st8); J_MOVE(JA0, JS2);
                J_ADDIU(JS2, JS2, -1); J_ANDI(JS2, JS2, 0xffff);
                J_MTC1(JS2, FS);
                jli(JA2, (ia + 3u) & 0xFFFFFFu);
                J_SRL(JA1, JS3, 31); J_XORI(JA1, JA1, 1); J_SLL(JA1, JA1, 1);   /* 0 with inline arguments, else 2 */
                if (SNESRECOMP_JIT_NZ_REG && s_jit_cache) J_MTC1_RAW(JCNZ, 28);
                jjal(jit_tail_call); J_MOVE(JA0, JS2);
                if (SNESRECOMP_JIT_NZ_REG && s_jit_cache) J_MFC1_RAW(JCNZ, 28);
            }
            if (opc == 0xDC) { J_SRL(JT0, JS3, 16); J_ANDI(JT0, JT0, 0xff); J_MTC1(JT0, FPB); }
            J_ADDIU(JS1, JS1, JSTEP_ADD);
#ifdef N64_JIT_EXITS
            { int lo = jaddr(&g_jit816_exit[1]); J_LW(JT0, lo, JB); J_ADDIU(JT0, JT0, 1); J_SW(JT0, lo, JB); }
#endif
            /* Through the chaining code, as jit_exit_xfer with the target in s3:
             * pc, the lean loop's last pc (a call: just below the target; a
             * jump: the jump), t4 its low half (0xFFFF from another bank),
             * t2 the target's bank, t5 = t8 the target. */
            J_ANDI(JT8, JS3, 0xffff);
            { const int lo = jaddr(&s_jit_in); J_LW(JT1, lo, JB); }
            J_SH(JT8, (int)offsetof(Interp816, pc), JT1);
            if (opc == 0xFC) {
                J_ADDIU(JT4, JT8, -1); J_ANDI(JT4, JT4, 0xffff);
                jli(JT0, bank); J_OR(JT0, JT0, JT4);
                J_LUI(JT2, (int)(bank >> 16));
            } else {
                jli(JT0, ia & 0xFFFFFFu);
                J_ORI(JT4, JZERO, (int)(ia & 0xFFFFu));
                if (opc == 0xDC) {
                    J_SRL(JT2, JS3, 16); J_ANDI(JT2, JT2, 0xff);
                    J_XORI(JT6, JT2, (int)(bank >> 16));
                    J_SLTU(JT6, JZERO, JT6); J_SUBU(JT6, JZERO, JT6);   /* another bank: all ones */
                    J_OR(JT4, JT4, JT6); J_ANDI(JT4, JT4, 0xffff);
                    J_SLL(JT2, JT2, 16);
                } else J_LUI(JT2, (int)(bank >> 16));
            }
            { const int lo = jaddr(&g_jit816_prev); J_SW(JT0, lo, JB); }
            J_MOVE(JT5, JT8);
            jj(s_jit_xchain);
            J_NOP();
            tab[i] = ipc[i];   /* (not used to leave by) */
            /* the target not one a block may make: nothing done */
            jbind(lexit[i]);
            if (SNESRECOMP_JIT_STEP_RUN && pendb[i]) J_ADDIU(JS1, JS1, pendb[i]);   /* (nothing run: the run up to it) */
            JIT_EXIT_KIND(2, opc); jit_exit(ipc[i], ia);
            g_jit816_words[4] += s_jit_n - w_start;
            continue;
        }
#endif
        if (jit_op_xfer(o.op)) {
            const bool call = o.op == JO_JSR || o.op == JO_JSL, ret = o.op == JO_RTS || o.op == JO_RTL;
            const bool lng = o.op == JO_JSL || o.op == JO_RTL || o.op == JO_JML;
            const uint32_t target = ret ? 0 : jit_xfer_target(ia, pg, o);
            if (ret) {
                /* Leaving S above the run's entry depth is the run's end:
                 * the big loop's to do. (i == 0: jit_scan.) */
                J_MFC1(JS2, FS);
                J_ADDIU(JT0, JS2, lng ? 3 : 2); J_ANDI(JT0, JT0, 0xffff);
                { const int lo = jaddr(&s_jit_ret_limit); J_LW(JT1, lo, JB); }
                J_SLTU(JT2, JT1, JT0);
                jbr(5, JT2, JZERO, lexit[i]); J_NOP();
            }
            bool xsh = false;
#if SNESRECOMP_JIT_XFER_SHARED
            if (call || ret) {   /* the shared routines (SNESRECOMP_JIT_XFER_SHARED) */
                const uint32_t nzf = (SNESRECOMP_JIT_NZ_REG && s_jit_cache) ? 1u << 30 : 0u;
                xsh = true;
                if (call) {
                    const uint32_t size = cpu_dispatch_inline_arg_bytes(target) ? 0u : (lng ? 3u : 2u);
                    jjal_code(s_jit_xcall);
                    if (SNESRECOMP_JIT_STEP_RUN && spend) J_ADDIU(JS1, JS1, spend); else J_NOP();   /* (the routine counts the call) */
                    jput((target & 0xFFFFFFu) | (lng ? 0x80000000u : 0u));
                    jput((last_adr & 0xFFFFFFu) << 8 | last_byte);
                    jput(((ia + ilen[i]) & 0xFFFFFFu) | size << 24 | nzf);
                    jput(((ipc[i] + ilen[i] - 1u) & 0xFFFFu) | (uint32_t)ilen[i] << 16);
                } else {
                    jjal_code(s_jit_xret[lng ? 1 : 0]);
                    if (SNESRECOMP_JIT_STEP_RUN && spend) J_ADDIU(JS1, JS1, spend); else J_NOP();   /* (the routine counts the return) */
                    jput((bank & 0xFF0000u) | nzf);
                    jput((last_adr & 0xFFFFFFu) << 8 | last_byte);
                }
            }
#endif
            if (!xsh) {
            if (JIT_TIME) J_ORI(JS4, JZERO, (int)fixed);
            if (call) {
                /* pushByte(K) for a long call, then pushWord(the last operand byte's address) */
                J_MFC1(JS2, FS);
                if (lng) {
                    J_MFC1(JA1, FPB); jli(JV1, (last_adr & 0xFFFFFFu) << 8 | last_byte); J_ORI(JT5, JZERO, ilen[i]); jjal_code(s_jit_st8); J_MOVE(JA0, JS2);
                    J_ADDIU(JS2, JS2, -1); J_ANDI(JS2, JS2, 0xffff);
                }
                const uint32_t r16 = (ipc[i] + ilen[i] - 1u) & 0xFFFFu;
                J_ORI(JA1, JZERO, (int)(r16 >> 8));
                if (lng) { J_MOVE(JV1, JZERO); J_MOVE(JT5, JZERO); } else { jli(JV1, (last_adr & 0xFFFFFFu) << 8 | last_byte); J_ORI(JT5, JZERO, ilen[i]); }
                jjal_code(s_jit_st8); J_MOVE(JA0, JS2);
                J_ADDIU(JS2, JS2, -1); J_ANDI(JS2, JS2, 0xffff);
                J_ORI(JA1, JZERO, (int)(r16 & 0xff)); J_MOVE(JV1, JZERO); J_MOVE(JT5, JZERO); jjal_code(s_jit_st8); J_MOVE(JA0, JS2);
                J_ADDIU(JS2, JS2, -1); J_ANDI(JS2, JS2, 0xffff);
                J_MTC1(JS2, FS);
                /* the call's record, as the big loop makes it for a call it interprets */
                jli(JA2, (ia + ilen[i]) & 0xFFFFFFu);
                J_ORI(JA1, JZERO, cpu_dispatch_inline_arg_bytes(target) ? 0 : (lng ? 3 : 2));
                if (SNESRECOMP_JIT_NZ_REG && s_jit_cache) J_MTC1_RAW(JCNZ, 28);   /* (a C function: a3 is its to use) */
                jjal(jit_tail_call); J_MOVE(JA0, JS2);
                if (SNESRECOMP_JIT_NZ_REG && s_jit_cache) J_MFC1_RAW(JCNZ, 28);
            } else if (ret) {
                J_ORI(JA1, JZERO, lng ? 3 : 2);
                if (SNESRECOMP_JIT_NZ_REG && s_jit_cache) J_MTC1_RAW(JCNZ, 28);   /* (a C function: a3 is its to use) */
                jjal(jit_tail_ret); J_MOVE(JA0, JS2);
                if (SNESRECOMP_JIT_NZ_REG && s_jit_cache) J_MFC1_RAW(JCNZ, 28);
                /* pullWord + 1 (two byte reads), then pullByte for K */
                J_ADDIU(JS2, JS2, 1); J_ANDI(JS2, JS2, 0xffff);
                jit_read(true, JS2, 0, last_adr, last_byte);
                J_MOVE(JS3, JV0);
                J_ADDIU(JS2, JS2, 1); J_ANDI(JS2, JS2, 0xffff);
                { const int lo = jaddr(&s_interp_bus_master); J_SD(JZERO, lo, JB); }
                jjal_code(s_jit_c[JC_RD8]); J_MOVE(JA0, JS2);
                J_SLL(JV0, JV0, 8); J_OR(JS3, JS3, JV0);
                J_ADDIU(JS3, JS3, 1); J_ANDI(JS3, JS3, 0xffff);
                if (lng) {
                    J_ADDIU(JS2, JS2, 1); J_ANDI(JS2, JS2, 0xffff);
                    jjal_code(s_jit_c[JC_RD8]); J_MOVE(JA0, JS2);
                    J_ANDI(JT4, JV0, 0xff);
                    J_MTC1(JT4, FPB);
                }
                if (JIT_TIME) { const int lo = jaddr(&s_interp_bus_master); J_LD(JT0, lo, JB); J_ADDU(JS4, JS4, JT0); }
                J_MTC1(JS2, FS);
            } else jit_latch(last_adr, last_byte);
            if (!ret && lng) { J_ORI(JT0, JZERO, (int)(target >> 16)); J_MTC1(JT0, FPB); }
            if (!SNESRECOMP_HLE_DRAFT) J_DSUBU(JR, JR, JS4);
            J_ADDIU(JS1, JS1, JSTEP_ADD);
            JIT_EXIT_KIND(1, 0);
            /* The lean loop's "last pc": for a call or a return, just below
             * the target (they are not loop heads: the loop goes on there);
             * for a jump, the jump (back is a loop head, as a branch). */
            if (ret) {
#ifdef N64_JIT_EXITS
                { const int lo = jaddr(&g_jit816_exit[1]); J_LW(JT0, lo, JB); J_ADDIU(JT0, JT0, 1); J_SW(JT0, lo, JB); }
#endif
#if SNESRECOMP_JIT_CHAIN_XFER
                /* through the chaining code: t2 the bank, t4 the target less one (forward), t5 = t8 the target */
                if (lng) J_SLL(JT2, JT4, 16); else jli(JT2, bank);
                { const int lo = jaddr(&s_jit_in); J_LW(JT1, lo, JB); }
                J_SH(JS3, (int)offsetof(Interp816, pc), JT1);
                J_ADDIU(JT4, JS3, -1); J_ANDI(JT4, JT4, 0xffff);
                J_OR(JT0, JT4, JT2);
                { const int lo = jaddr(&g_jit816_prev); J_SW(JT0, lo, JB); }
#if defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 21   /* (a deliberate error, never in a real build: a transfer chains past a due event) */
                J_ORI(JR, JZERO, 0x7fff);
#endif
                J_MOVE(JT8, JS3);
                jj(s_jit_xchain);
                J_MOVE(JT5, JS3);
#else
                jjal_code(s_jit_syncout); J_NOP();
                jit_spill_axy();
                { const int lo = jaddr(&s_jit_in); J_LW(JT1, lo, JB); }
                J_SH(JS3, (int)offsetof(Interp816, pc), JT1);
                J_ADDIU(JT0, JS3, -1); J_ANDI(JT0, JT0, 0xffff);
                if (lng) J_SLL(JT1, JT4, 16); else jli(JT1, bank);
                J_OR(JT0, JT0, JT1);
                const int lo = jaddr(&g_jit816_prev);
                jj(s_jit_epilogue);
                J_SW(JT0, lo, JB);
#endif
            } else {
#if SNESRECOMP_JIT_CHAIN_XFER
                jit_exit_xfer(target, call ? ((target & 0xFF0000u) | ((target - 1u) & 0xFFFFu)) : ia);
#else
                jit_exit((uint16_t)target, call ? ((target & 0xFF0000u) | ((target - 1u) & 0xFFFFu)) : ia);
#endif
            }
            }   /* (!xsh) */
            tab[i] = ipc[i];   /* (not used to leave by; a collection finds the block's instructions here) */
            /* a return the big loop must make: nothing done, nothing run */
            jbind(lexit[i]);
            if (ret) {
                if (SNESRECOMP_JIT_STEP_RUN && pendb[i]) J_ADDIU(JS1, JS1, pendb[i]);   /* (nothing run: the run up to it) */
                JIT_EXIT_KIND(2, opc); jit_exit(ipc[i], ia);
            }
            g_jit816_words[4] += s_jit_n - w_start;
            continue;
        }

        const uint32_t w_fixed = s_jit_n;
        if (bus && JIT_TIME) J_ORI(JS4, JZERO, (int)fixed);   /* (no bus access: the cost is a constant, taken at the step's end) */
        if (o.mode == JM_NONE) {
            switch (o.op) {
            case JO_INX: case JO_DEX: case JO_INY: case JO_DEY: {
                const int f = (o.op == JO_INX || o.op == JO_DEX) ? FX : FY;
                if (s_jit_cache) {
                const int r = jit_creg(f);
                J_ADDIU(r, r, (o.op == JO_INX || o.op == JO_INY) ? 1 : -1);
                J_ANDI(r, r, xf ? 0xff : 0xffff);
                jit_set_nz(r, xf);
                } else {
                J_MFC1(JT0, f);
                J_ADDIU(JT0, JT0, (o.op == JO_INX || o.op == JO_INY) ? 1 : -1);
                J_ANDI(JT0, JT0, xf ? 0xff : 0xffff);
                J_MTC1(JT0, f);
                jit_set_nz(JT0, xf);
                }
                break; }
            case JO_TAX: case JO_TAY:
                if (s_jit_cache) {
                const int r = o.op == JO_TAX ? JCX : JCY;
                if (xf) J_ANDI(r, JCA, 0xff); else J_MOVE(r, JCA);
                jit_set_nz(r, xf);
                } else {
                J_MFC1(JT0, FA);
                if (xf) J_ANDI(JT0, JT0, 0xff);
                J_MTC1(JT0, o.op == JO_TAX ? FX : FY);
                jit_set_nz(JT0, xf);
                }
                break;
            case JO_TXY: case JO_TYX:   /* (the index registers have the width already) */
                J_MFC1(JT0, o.op == JO_TXY ? FX : FY);
                J_MTC1(JT0, o.op == JO_TXY ? FY : FX);
                jit_set_nz(JT0, xf);
                break;
            case JO_TXA: case JO_TYA:
                if (s_jit_cache) {
                const int r = o.op == JO_TXA ? JCX : JCY;
                if (mf) { J_ANDI(JT0, r, 0xff); J_ANDI(JCA, JCA, 0xff00); J_OR(JCA, JCA, JT0); }
                else J_MOVE(JCA, r);
                jit_set_nz(JCA, mf);
                } else {
                J_MFC1(JT0, o.op == JO_TXA ? FX : FY);
                if (mf) {
                    J_MFC1(JT1, FA);
                    J_ANDI(JT1, JT1, 0xff00); J_ANDI(JT0, JT0, 0xff); J_OR(JT0, JT0, JT1);
                }
                J_MTC1(JT0, FA);
                jit_set_nz(JT0, mf);
                }
                break;
            case JO_CLC: if (JIT_C_LIVE) J_MTC1(JZERO, FC); break;
            case JO_SEC: if (JIT_C_LIVE) { const int cd = jit_c_dst(JT0); J_ORI(cd, JZERO, 1); jit_c_put(cd); } break;
            case JO_ASLA: case JO_LSRA: case JO_ROLA: case JO_RORA: case JO_INCA: case JO_DECA: {
                /* T0 = A, T1 = the new value (its low 8 or 16 bits count) */
                const int ra = s_jit_cache ? JCA : JT0;   /* A (read until the end) */
                if (!s_jit_cache) J_MFC1(JT0, FA);
                if (o.op == JO_ASLA) {
                    if (JIT_C_LIVE) { const int cd = jit_c_dst(JT2); J_SRL(cd, ra, mf ? 7 : 15); J_ANDI(cd, cd, 1); jit_c_put(cd); }
                    J_SLL(JT1, ra, 1);
                } else if (o.op == JO_LSRA) {
                    if (JIT_C_LIVE) { const int cd = jit_c_dst(JT2); J_ANDI(cd, ra, 1); jit_c_put(cd); }
                    if (mf) { J_SRL(JT1, ra, 1); J_ANDI(JT1, JT1, 0x7f); } else J_SRL(JT1, ra, 1);
                } else if (o.op == JO_ROLA) {
                    const int cin = jit_c_get(JT2);
                    J_SLL(JT1, ra, 1); J_OR(JT1, JT1, cin);
                    if (JIT_C_LIVE) { const int cd = jit_c_dst(JT2); J_SRL(cd, JT1, mf ? 8 : 16); J_ANDI(cd, cd, 1); jit_c_put(cd); }
                } else if (o.op == JO_RORA) {
                    const int cin = jit_c_get(JT2);
                    J_SLL(JT2, cin, mf ? 7 : 15);
                    if (mf) { J_SRL(JT1, ra, 1); J_ANDI(JT1, JT1, 0x7f); } else J_SRL(JT1, ra, 1);
                    J_OR(JT1, JT1, JT2);
                    if (JIT_C_LIVE) { const int cd = jit_c_dst(JT2); J_ANDI(cd, ra, 1); jit_c_put(cd); }
                } else {
                    J_ADDIU(JT1, ra, o.op == JO_INCA ? 1 : -1);
                }
                if (s_jit_cache) {
                    if (mf) { J_ANDI(JT1, JT1, 0xff); J_ANDI(JCA, JCA, 0xff00); J_OR(JCA, JCA, JT1); }
                    else J_ANDI(JCA, JT1, 0xffff);
                    jit_set_nz(JCA, mf);
                } else {
                    if (mf) { J_ANDI(JT0, JT0, 0xff00); J_ANDI(JT1, JT1, 0xff); J_OR(JT1, JT1, JT0); }
                    else J_ANDI(JT1, JT1, 0xffff);
                    J_MTC1(JT1, FA);
                    jit_set_nz(JT1, mf);
                }
                break; }
            case JO_XBA:
                J_MFC1(JT0, FA);
                J_SRL(JT1, JT0, 8); J_ANDI(JT1, JT1, 0xff);      /* high */
                J_ANDI(JT0, JT0, 0xff); J_SLL(JT0, JT0, 8); J_OR(JT0, JT0, JT1);
                J_MTC1(JT0, FA);
                jit_set_nz(JT1, true);
                break;
            case JO_CLI: case JO_SEI: case JO_CLD: case JO_SED: {
                const int bit = (o.op == JO_CLI || o.op == JO_SEI) ? 0x04 : 0x08;
                J_MFC1(JT0, FPMX);
                if (o.op == JO_SEI || o.op == JO_SED) J_ORI(JT0, JT0, bit); else J_ANDI(JT0, JT0, 0x3c & ~bit);
                J_MTC1(JT0, FPMX);
                break; }
            case JO_CLV: J_MTC1(JZERO, FV); break;
            case JO_TDC: case JO_TSC:   /* the whole accumulator, whatever its width */
                J_MFC1(JT0, o.op == JO_TDC ? FD : FS);
                J_MTC1(JT0, FA);
                jit_set_nz(JT0, false);
                break;
            case JO_TCD:
                J_MFC1(JT0, FA); J_ANDI(JT0, JT0, 0xffff);
                J_MTC1(JT0, FD);
                jit_set_nz(JT0, false);
                break;
            case JO_TCS: J_MFC1(JT0, FA); J_ANDI(JT0, JT0, 0xffff); J_MTC1(JT0, FS); break;
            case JO_TXS: J_MFC1(JT0, FX); J_ANDI(JT0, JT0, 0xffff); J_MTC1(JT0, FS); break;
            case JO_TSX:
                J_MFC1(JT0, FS);
                if (xf) J_ANDI(JT0, JT0, 0xff);
                J_MTC1(JT0, FX);
                jit_set_nz(JT0, xf);
                break;
            case JO_NOP: break;
            case JO_PHA: case JO_PHX: case JO_PHY: case JO_PHB: case JO_PHK: case JO_PHD: case JO_PHP: {
                const int f = o.op == JO_PHA ? FA : o.op == JO_PHX ? FX : o.op == JO_PHY ? FY : o.op == JO_PHB ? FDB : FD;
                J_MFC1(JS2, FS);
                if (o.op == JO_PHK) J_ORI(JS3, JZERO, (int)(bank >> 16));
                else if (o.op == JO_PHP) {   /* cpu_P(): M, X, D, I in place, N and Z from the lazy register, V, C */
                    J_MFC1(JS3, FPMX);
                    J_MFC1(JT0, FNZ);
                    J_SRL(JT1, JT0, 15); J_SLTU(JT1, JZERO, JT1); J_SLL(JT1, JT1, 7); J_OR(JS3, JS3, JT1);
                    J_ANDI(JT0, JT0, 0xffff); J_SLTIU(JT0, JT0, 1); J_SLL(JT0, JT0, 1); J_OR(JS3, JS3, JT0);
                    J_MFC1(JT0, FV); J_SLL(JT0, JT0, 6); J_OR(JS3, JS3, JT0);
                    J_OR(JS3, JS3, jit_c_get(JT0));
                } else
                J_MFC1(JS3, f);
                { const int lgen = jlabel();
                  if (dense && jit_stack_dense(true, byte, lgen)) {
                      sgen[i] = lgen; sbyte[i] = byte; sjoin[i] = jlabel(); jbind(sjoin[i]);
                      dbus[i] = 0x8000001u;                      /* (the last byte pushed: the new S and 1) */
                      dkind[i] = 4;
                      ldense[i] = jlabel();
                  } else jit_push_general(byte, last_adr, last_byte, ilen[i]); }
                J_ANDI(JS2, JS2, 0xffff);
                J_MTC1(JS2, FS);
                break; }
            case JO_PLA: case JO_PLX: case JO_PLY: case JO_PLB: case JO_PLD: case JO_PLP: {
                const int f = o.op == JO_PLA ? FA : o.op == JO_PLX ? FX : o.op == JO_PLY ? FY : o.op == JO_PLB ? FDB : FD;
                J_MFC1(JS2, FS);
                { const int lgen = jlabel();
                  if (dense && jit_stack_dense(false, byte, lgen)) {
                      sgen[i] = lgen; sbyte[i] = byte; sjoin[i] = jlabel(); jbind(sjoin[i]);
                      dbus[i] = 0x8000000u;                      /* (the last byte pulled: the new S) */
                      dkind[i] = 5;
                      ldense[i] = jlabel();
                  } else jit_pull_general(byte, last_adr, last_byte); }
                J_MTC1(JS2, FS);
                if (byte && o.op == JO_PLA) {                    /* 8-bit A keeps its high byte */
                    if (s_jit_cache) {
                    J_ANDI(JCA, JCA, 0xff00); J_OR(JCA, JCA, JS3);
                    } else {
                    J_MFC1(JT0, FA); J_ANDI(JT0, JT0, 0xff00); J_OR(JT0, JT0, JS3); J_MTC1(JT0, FA);
                    }
                } else if (o.op == JO_PLP) {                     /* cpu_set_P() */
                    const int lx = jlabel();
                    J_ANDI(JT0, JS3, 0x3c); J_MTC1(JT0, FPMX);
                    J_SRL(JT0, JS3, 7); J_SLL(JT0, JT0, 16);
                    J_ANDI(JT1, JS3, 2); J_SLTIU(JT1, JT1, 1); J_OR(JT0, JT0, JT1);
                    J_MTC1(JT0, FNZ);                            /* (N ? 0x10000 : 0) | (Z ? 0 : 1) */
                    J_SRL(JT0, JS3, 6); J_ANDI(JT0, JT0, 1); J_MTC1(JT0, FV);
                    { const int cd = jit_c_dst(JT0); J_ANDI(cd, JS3, 1); jit_c_put(cd); }
                    J_ANDI(JT0, JS3, 0x10);
                    jbr(4, JT0, JZERO, lx); J_NOP();
                    J_MFC1(JT0, FX); J_ANDI(JT0, JT0, 0xff); J_MTC1(JT0, FX);   /* X set: the index registers lose their high bytes */
                    J_MFC1(JT0, FY); J_ANDI(JT0, JT0, 0xff); J_MTC1(JT0, FY);
                    jbind(lx);
                } else J_MTC1(JS3, f);
                if (o.op != JO_PLP) jit_set_nz(JS3, byte);
                break; }
            default: break;
            }
        } else if (o.mode == JM_IMM8) {
            /* SEP, REP of C, V and the M, X, D, I bits (scan refuses N and Z). */
            const bool set = o.op == JO_SEP;
            if (b1 & 0x01) { if (set) { const int cd = jit_c_dst(JT0); J_ORI(cd, JZERO, 1); jit_c_put(cd); } else J_MTC1(JZERO, FC); }
            if (b1 & 0x40) { if (set) { J_ORI(JT0, JZERO, 1); J_MTC1(JT0, FV); } else J_MTC1(JZERO, FV); }
            if (b1 & 0x3c) {
                J_MFC1(JT0, FPMX);
                if (set) J_ORI(JT0, JT0, b1 & 0x3c); else J_ANDI(JT0, JT0, 0x3c & ~b1);
                J_MTC1(JT0, FPMX);
            }
            /* (setFlags writes N and Z back: the lazy register takes the form (N ? 0x10000 : 0) | (Z ? 0 : 1)) */
            J_MFC1(JT0, FNZ);
            J_SRL(JT1, JT0, 15); J_SLTU(JT1, JZERO, JT1); J_SLL(JT1, JT1, 16);
            J_ANDI(JT0, JT0, 0xffff); J_SLTU(JT0, JZERO, JT0);
            J_OR(JT0, JT0, JT1);
            J_MTC1(JT0, FNZ);
            if (set && (b1 & 0x10)) {                            /* X set: the index registers lose their high bytes */
                J_MFC1(JT0, FX); J_ANDI(JT0, JT0, 0xff); J_MTC1(JT0, FX);
                J_MFC1(JT0, FY); J_ANDI(JT0, JT0, 0xff); J_MTC1(JT0, FY);
            }
        } else {
            /* The operand into S2 (a load) or the address into S2 (S3: its
             * high byte's address). */
            if (o.mode == JM_IMM) {
                J_ORI(JS2, JZERO, byte ? b1 : (b1 | b2 << 8));
            } else if (dense && !ptr &&
                       (o.mode == JM_DP || (o.mode == JM_ABS && (uint32_t)(b1 | b2 << 8) < (byte ? 0x2000u : 0x1fffu)) ||
                        (o.mode == JM_AL && (b3 == 0x7e || b3 == 0x7f) &&
                         ((uint32_t)(b1 | b2 << 8) | (uint32_t)b3 << 16) < (byte ? 0x800000u : 0x7fffffu)) ||
                        /* The same with an 8-bit index (the index registers' high bytes are 0 then, and
                         * A, X and Y are in their copies): the base and 255 more stay inside WRAM. */
                        (xf && s_jit_cache &&
                         (o.mode == JM_DPX || o.mode == JM_DPY ||
                          ((o.mode == JM_ABX || o.mode == JM_ABY) && (uint32_t)(b1 | b2 << 8) + 255u + (byte ? 0u : 1u) < 0x2000u) ||
                          (o.mode == JM_ALX && (b3 == 0x7e || b3 == 0x7f) &&
                           ((uint32_t)(b3 - 0x7e) << 16 | (uint32_t)(b1 | b2 << 8)) + 255u + (byte ? 0u : 1u) < 0x20000u))) ) &&
                       /* (the two bytes' host addresses under one upper half, so one indexed base serves both) */
                       jit_dense_one_base(o.mode, byte, (uint32_t)(uintptr_t)g_snes->ram +
                                          ((o.mode == JM_AL || o.mode == JM_ALX) ? ((uint32_t)(b3 - 0x7e) << 16 | (uint32_t)(b1 | b2 << 8))
                                           : (o.mode == JM_DP || o.mode == JM_DPX || o.mode == JM_DPY) ? (uint32_t)b1 : (uint32_t)(b1 | b2 << 8)))) {
                /* WRAM at an address known now, or that and an 8-bit index. off: the base's offset in WRAM. */
                const bool m_dp = o.mode == JM_DP || o.mode == JM_DPX || o.mode == JM_DPY;
                const bool m_al = o.mode == JM_AL || o.mode == JM_ALX;
                const int idx = (o.mode == JM_DPX || o.mode == JM_ABX || o.mode == JM_ALX) ? JCX
                              : (o.mode == JM_DPY || o.mode == JM_ABY) ? JCY : -1;
                const uint32_t a16 = m_dp ? b1 : (uint32_t)(b1 | b2 << 8);
                const uint32_t off = m_al ? ((uint32_t)(b3 - 0x7e) << 16 | a16) : a16;
                const uint32_t nb = byte ? 1u : 2u;
                const uint32_t host = (uint32_t)(uintptr_t)g_snes->ram + off;
                const uint32_t h1 = host + nb - 1u;                    /* the last byte's */
                const uint32_t speed = cpu_region_speed_inline(m_al ? ((uint32_t)b3 << 16 | a16) : a16);
                if ((o.mode == JM_ABX || o.mode == JM_ABY) && !jit_op_store(o.op) && !rmw) {
                    /* a read that crosses a page: 1 extra cycle (as the general form counts it) */
                    jli(JT1, a16);
                    J_ADDU(JT3, JT1, idx);
                    if (JIT_TIME) {
                    J_SRL(JT4, JT3, 8); J_XORI(JT4, JT4, (int)(a16 >> 8));
                    J_SLTU(JT4, JZERO, JT4);
                    J_SLL(JT5, JT4, 2); J_SLL(JT4, JT4, 1); J_ADDU(JT4, JT4, JT5);
                    J_ADDU(JS4, JS4, JT4);
                    }
                }
                s_jit_code[w_fixed] += speed * nb * (rmw ? 2u : 1u);  /* (the ori of `fixed`) */
                #define JDHI(h) (int)((((h) + 0x8000u) >> 16) & 0xffffu)
                #define JDLO(h) (int)(int16_t)((h) & 0xffffu)
                #define JDBASE(h) do { J_LUI(JAT, JDHI(h)); if (idx >= 0) J_ADDU(JAT, JAT, idx); } while (0)
                if (rmw) {
                    /* Read (low byte first), change, write back (a word: high
                     * byte first), leaving what the bus functions leave: the
                     * latch and the bus address the last byte written's (the
                     * low one), the write count, and the instruction's
                     * address where the write log would look for it. */
                    jli(JT0, ia);
                    { const int lo = jaddr(&g_interp_wlog_pc24); J_SW(JT0, lo, JB); }
                    { const int lo = jaddr(&g_interp816_cur_pc); J_SW(JT0, lo, JB); }
                    JDBASE(host);
                    J_LBU(JV0, JDLO(host), JAT);
                    if (!byte) {
                        if (JDHI(h1) != JDHI(host)) JDBASE(h1);
                        J_LBU(JT0, JDLO(h1), JAT);
                        J_SLL(JT0, JT0, 8); J_OR(JV0, JV0, JT0);
                    }
                    jit_rmw_op(o.op, byte, m);
                    J_ANDI(JT0, JT0, (int)m);
                    if (!byte) {
                        J_SRL(JT1, JT0, 8);
                        JDBASE(h1);
                        J_SB(JT1, JDLO(h1), JAT);
                    }
                    JDBASE(host);
                    J_SB(JT0, JDLO(host), JAT);
                    if (JIT_LATCH) { const int lo = jaddr(&g_open_bus); J_SB(JT0, lo, JB); }
                    { const int lo = jaddr(&g_interp_bridge_write_epoch); J_LD(JT2, lo, JB); jI(25, JT2, JT2, (int)nb); J_SD(JT2, lo, JB); }
                    if (o.op != JO_TSB && o.op != JO_TRB) jit_set_nz(JT0, byte);
                } else if (jit_op_store(o.op)) {
                    const int f = o.op == JO_STA ? FA : o.op == JO_STX ? FX : FY;
                    int rv = JZERO;
                    if (o.op != JO_STZ) { rv = JT0; J_MFC1(JT0, f); }
                    JDBASE(host);
                    J_SB(rv, JDLO(host), JAT);
                    int rl = rv;                                       /* the last byte stored */
                    if (!byte) {
                        if (rv != JZERO) { J_SRL(JT1, JT0, 8); rl = JT1; }
                        if (JDHI(h1) != JDHI(host)) JDBASE(h1);
                        J_SB(rl, JDLO(h1), JAT);
                    }
                    if (JIT_LATCH) { const int lo = jaddr(&g_open_bus); J_SB(rl, lo, JB); }
                    { const int lo = jaddr(&g_interp_bridge_write_epoch); J_LD(JT2, lo, JB); jI(25, JT2, JT2, (int)nb); J_SD(JT2, lo, JB); }
                } else {
                    JDBASE(host);
                    J_LBU(JS2, JDLO(host), JAT);
                    if (!byte) {
                        if (JDHI(h1) != JDHI(host)) JDBASE(h1);
                        J_LBU(JT0, JDLO(h1), JAT);
                        if (JIT_LATCH) { const int lo = jaddr(&g_open_bus); J_SB(JT0, lo, JB); }
                        J_SLL(JT0, JT0, 8); J_OR(JS2, JS2, JT0);
                    } else if (JIT_LATCH) {
                        const int lo = jaddr(&g_open_bus); J_SB(JS2, lo, JB);
                    }
                }
                #undef JDHI
                #undef JDLO
                #undef JDBASE
                { const uint32_t lastb = rmw ? 0u : nb - 1u;         /* (a read-modify-write ends on its low byte) */
                  dbus[i] = m_dp ? (a16 + lastb)
                          : m_al ? (((uint32_t)b3 << 16 | a16) + lastb)
                          : (0x1000000u | (a16 + lastb));
                  if (idx == JCX) dbus[i] |= 0x2000000u;               /* (and the index, which the instruction leaves as it was) */
                  if (idx == JCY) dbus[i] |= 0x4000000u; }
                dkind[i] = (uint8_t)((idx >= 0 ? 2 : 0) + (rmw ? 1 : 0));
                ldense[i] = jlabel();
            } else {
                const uint32_t adr = (dpm || ptr || o.mode == JM_SR) ? b1 : (uint32_t)(b1 | b2 << 8);
                /* An instruction that calls the C bus functions itself (a
                 * store, a read-modify-write, a pointer read): they add
                 * their accesses' speed to s_interp_bus_master, and must
                 * find the bus latch. A plain read goes through the shared
                 * routines, which see to both. */
                const bool ccall = rmw || ptr;   /* (a plain store: the store routine sees to both) */
                if (ccall) {
                    const int lo = jaddr(&s_interp_bus_master); J_SD(JZERO, lo, JB);
                    jit_latch(last_adr, last_byte);
                }
                if (o.mode == JM_ALX) {
                    jli(JT1, adr | (uint32_t)b3 << 16);
                    if (s_jit_cache) J_ADDU(JS2, JT1, JCX);
                    else { J_MFC1(JT2, FX); J_ADDU(JS2, JT1, JT2); }
                    J_SLL(JS2, JS2, 8); J_SRL(JS2, JS2, 8);
                    if (!byte) { J_ADDIU(JS3, JS2, 1); J_SLL(JS3, JS3, 8); J_SRL(JS3, JS3, 8); }
                } else if (o.mode == JM_AL) {
                    const uint32_t al = adr | (uint32_t)b3 << 16;
                    jli(JS2, al);
                    if (!byte) jli(JS3, (al + 1u) & 0xFFFFFFu);
                } else if (o.mode == JM_SR) {
                    J_MFC1(JT0, FS);
                    J_ADDIU(JS2, JT0, (int)adr); J_ANDI(JS2, JS2, 0xffff);
                    if (!byte) { J_ADDIU(JS3, JT0, (int)adr + 1); J_ANDI(JS3, JS3, 0xffff); }
                } else if (o.mode == JM_IDP || o.mode == JM_IDY || o.mode == JM_IDX || o.mode == JM_ISY) {
                    /* The 16-bit pointer (in the data bank), then Y for (dp),Y and (sr,S),Y. */
                    if (dense && o.mode != JM_ISY && (o.mode != JM_IDX || (xf && s_jit_cache)) &&
                        jit_ptr_dense(adr, 2, o.mode == JM_IDX ? JCX : -1)) {
                        /* (read at its host address: jit_ptr_dense) */
                    } else {
                    J_MFC1(JT0, o.mode == JM_ISY ? FS : FD);   /* (D's low byte not 0: a cycle more, in `fixed`) */
                    if (o.mode == JM_IDX) { J_MFC1(JT2, FX); J_ADDU(JT0, JT0, JT2); }
                    J_ADDIU(JA0, JT0, (int)adr); J_ANDI(JA0, JA0, 0xffff);
                    J_ADDIU(JA1, JT0, (int)adr + 1);
                    jjal_code(s_jit_c[JC_RD16]);
                    J_ANDI(JA1, JA1, 0xffff);
                    }
                    J_MFC1(JT0, FDB);
                    J_SLL(JT0, JT0, 16);
                    if (o.mode == JM_IDY || o.mode == JM_ISY) {
                        J_MFC1(JT2, FY); J_ADDU(JT3, JV0, JT2);
                        if (o.mode == JM_IDY && !jit_op_store(o.op)) {
                            if (!xf) {
                                if (JIT_TIME) J_ADDIU(JS4, JS4, 6);   /* 16-bit index: 1 extra cycle */
                            } else {                    /* page crossed: 1 extra cycle */
                                if (JIT_TIME) {
                                J_SRL(JT4, JT3, 8); J_SRL(JT5, JV0, 8); J_XOR(JT4, JT4, JT5);
                                J_SLTU(JT4, JZERO, JT4);
                                J_SLL(JT5, JT4, 2); J_SLL(JT4, JT4, 1); J_ADDU(JT4, JT4, JT5);
                                J_ADDU(JS4, JS4, JT4);
                                }
                            }
                        }
                        J_ADDU(JS2, JT0, JT3);
                        J_SLL(JS2, JS2, 8); J_SRL(JS2, JS2, 8);
                    } else J_ADDU(JS2, JT0, JV0);
                    if (!byte) { J_ADDIU(JS3, JS2, 1); J_SLL(JS3, JS3, 8); J_SRL(JS3, JS3, 8); }
                } else if (o.mode == JM_ILY || o.mode == JM_IDL) {
                    if (dense && jit_ptr_dense(adr, 3, -1)) {
                        /* (read at its host address: jit_ptr_dense) */
                    } else {
                    J_MFC1(JT0, FD);                  /* (D's low byte not 0: a cycle more, in `fixed`) */
                    J_ADDIU(JA0, JT0, (int)adr); J_ANDI(JA0, JA0, 0xffff);
                    J_ADDIU(JA1, JT0, (int)adr + 1); J_ANDI(JA1, JA1, 0xffff);
                    J_ADDIU(JA2, JT0, (int)adr + 2);
                    jjal_code(s_jit_c[JC_PTR24]);
                    J_ANDI(JA2, JA2, 0xffff);
                    }
                    if (o.mode == JM_IDL) J_MOVE(JS2, JV0);
                    else {
                    if (s_jit_cache) J_ADDU(JS2, JV0, JCY);
                    else { J_MFC1(JT2, FY); J_ADDU(JS2, JV0, JT2); }
                    J_SLL(JS2, JS2, 8); J_SRL(JS2, JS2, 8);
                    }
                    if (!byte) { J_ADDIU(JS3, JS2, 1); J_SLL(JS3, JS3, 8); J_SRL(JS3, JS3, 8); }
                } else if (dpm) {
                    J_MFC1(JT0, FD);                  /* (D's low byte not 0: a cycle more, in `fixed`) */
                    if (o.mode != JM_DP) { J_MFC1(JT2, o.mode == JM_DPX ? FX : FY); J_ADDU(JT0, JT0, JT2); }
                    J_ADDIU(JS2, JT0, (int)adr); J_ANDI(JS2, JS2, 0xffff);
                    if (!byte) { J_ADDIU(JS3, JT0, (int)adr + 1); J_ANDI(JS3, JS3, 0xffff); }
                } else {
                    J_MFC1(JT0, FDB);
                    J_SLL(JT0, JT0, 16);
                    jli(JT1, adr);
                    if (o.mode == JM_ABX || o.mode == JM_ABY) {
                        if (s_jit_cache) J_ADDU(JT3, JT1, o.mode == JM_ABX ? JCX : JCY);   /* adr + index */
                        else { J_MFC1(JT2, o.mode == JM_ABX ? FX : FY); J_ADDU(JT3, JT1, JT2); }
                        if (!jit_op_store(o.op) && !rmw) {
                            if (!xf) {
                                if (JIT_TIME) J_ADDIU(JS4, JS4, 6);   /* 16-bit index: 1 extra cycle */
                            } else {                    /* page crossed: 1 extra cycle */
                                if (JIT_TIME) {
                                J_SRL(JT4, JT3, 8); J_XORI(JT4, JT4, (int)(adr >> 8));
                                J_SLTU(JT4, JZERO, JT4);
                                J_SLL(JT5, JT4, 2); J_SLL(JT4, JT4, 1); J_ADDU(JT4, JT4, JT5);
                                J_ADDU(JS4, JS4, JT4);
                                }
                            }
                        }
                        J_MOVE(JT1, JT3);
                    }
                    J_ADDU(JS2, JT0, JT1);
                    if (o.mode != JM_ABS) { J_SLL(JS2, JS2, 8); J_SRL(JS2, JS2, 8); }   /* & 0xffffff */
                    if (!byte) { J_ADDIU(JS3, JS2, 1); J_SLL(JS3, JS3, 8); J_SRL(JS3, JS3, 8); }
                }
                if (rmw) {   /* (a store's are below) */
                    jli(JT0, ia);
                    { const int lo = jaddr(&g_interp_wlog_pc24); J_SW(JT0, lo, JB); }
                    { const int lo = jaddr(&g_interp816_cur_pc); J_SW(JT0, lo, JB); }
                }
                if (rmw) {
                    /* Read, change, write back (a word: high byte first). */
                    if (byte) { jjal_code(s_jit_c[JC_RD8]); J_MOVE(JA0, JS2); }
                    else { J_MOVE(JA1, JS3); jjal_code(s_jit_c[JC_RD16]); J_MOVE(JA0, JS2); }
                    /* (the flags before the stores: nothing in between reads them) */
                    jit_rmw_op(o.op, byte, m);
                    J_ANDI(JT0, JT0, (int)m);
                    J_SD(JT0, F_RMW, JSP);                         /* (kept across the stores) */
                    if (byte) { J_MOVE(JA1, JT0); J_MOVE(JV1, JZERO); J_MOVE(JT5, JZERO); jjal_code(s_jit_st8); J_MOVE(JA0, JS2); }
                    else {                                           /* high byte first */
                        J_SRL(JA1, JT0, 8); J_MOVE(JV1, JZERO); J_MOVE(JT5, JZERO); jjal_code(s_jit_st8); J_MOVE(JA0, JS3);
                        J_LD(JA1, F_RMW, JSP); J_MOVE(JV1, JZERO); J_MOVE(JT5, JZERO); jjal_code(s_jit_st8); J_MOVE(JA0, JS2);
                    }
                    if (o.op != JO_TSB && o.op != JO_TRB) {
                        J_LD(JT0, F_RMW, JSP);
                        jit_set_nz(JT0, byte);
                    }
                } else if (jit_op_store(o.op)) {
                    const int f = o.op == JO_STA ? FA : o.op == JO_STX ? FX : FY;
                    if (ptr) {   /* (the latch is the pointer read's by now) */
                        jli(JT0, ia);
                        { const int lo = jaddr(&g_interp_wlog_pc24); J_SW(JT0, lo, JB); }
                        { const int lo = jaddr(&g_interp816_cur_pc); J_SW(JT0, lo, JB); }
                        J_MOVE(JV1, JZERO); J_MOVE(JT5, JZERO);
                    } else {
                        jli(JV1, (last_adr & 0xFFFFFFu) << 8 | last_byte); J_ORI(JT5, JZERO, ilen[i]);
                    }
                    if (byte) {
                        if (o.op == JO_STZ) J_MOVE(JA1, JZERO); else { J_MFC1(JA1, f); }
                        jjal_code(s_jit_st8);
                        J_MOVE(JA0, JS2);
                    } else {
                        if (o.op == JO_STZ) J_MOVE(JA2, JZERO); else { J_MFC1(JA2, f); }
                        J_MOVE(JA1, JS3);
                        jjal_code(s_jit_st16);
                        J_MOVE(JA0, JS2);
                    }
                } else if (ccall) {
                    if (byte) { jjal_code(s_jit_c[JC_RD8]); J_MOVE(JA0, JS2); }
                    else { J_MOVE(JA1, JS3); jjal_code(s_jit_c[JC_RD16]); J_MOVE(JA0, JS2); }
                    J_MOVE(JS2, JV0);
                } else {
                    jit_read(byte, JS2, JS3, last_adr, last_byte);
                    J_MOVE(JS2, JV0);
                }
                if (ccall && JIT_TIME) { const int lo = jaddr(&s_interp_bus_master); J_LD(JT0, lo, JB); J_ADDU(JS4, JS4, JT0); }
            }
            /* The operation on the operand in S2. */
            switch (o.op) {
            case JO_LDA:
                if (s_jit_cache) {
                if (byte) { J_ANDI(JCA, JCA, 0xff00); J_OR(JCA, JCA, JS2); }
                else J_MOVE(JCA, JS2);
                } else {
                if (byte) { J_MFC1(JT0, FA); J_ANDI(JT0, JT0, 0xff00); J_OR(JT0, JT0, JS2); J_MTC1(JT0, FA); }
                else J_MTC1(JS2, FA);
                }
                jit_set_nz(JS2, byte);
                break;
            case JO_LDX: case JO_LDY:
                J_MTC1(JS2, o.op == JO_LDX ? FX : FY);
                jit_set_nz(JS2, byte);
                break;
            case JO_AND: case JO_ORA: case JO_EOR:
                if (s_jit_cache) {
                if (o.op == JO_AND) {
                    if (byte) { J_ORI(JT1, JS2, 0xff00); J_AND(JCA, JCA, JT1); }
                    else J_AND(JCA, JCA, JS2);
                } else if (o.op == JO_ORA) J_OR(JCA, JCA, JS2);
                else J_XOR(JCA, JCA, JS2);
                jit_set_nz(JCA, byte);
                } else {
                J_MFC1(JT0, FA);
                if (o.op == JO_AND) {
                    if (byte) J_ORI(JT1, JS2, 0xff00); else J_MOVE(JT1, JS2);
                    J_AND(JT0, JT0, JT1);
                } else if (o.op == JO_ORA) J_OR(JT0, JT0, JS2);
                else J_XOR(JT0, JT0, JS2);
                J_MTC1(JT0, FA);
                jit_set_nz(JT0, byte);
                }
                break;
            case JO_CMP: case JO_CPX: case JO_CPY:
                if (s_jit_cache) {
                J_ANDI(JT0, o.op == JO_CMP ? JCA : o.op == JO_CPX ? JCX : JCY, (int)m);
                } else {
                J_MFC1(JT0, o.op == JO_CMP ? FA : o.op == JO_CPX ? FX : FY);
                J_ANDI(JT0, JT0, (int)m);
                }
                if (SNESRECOMP_JIT_C_REG && s_jit_cache) {   /* C = reg >= value; N and Z from the difference */
                    if (JIT_C_LIVE) {
#if defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 30   /* (a deliberate error, never in a real build: C clear when equal) */
                        J_SLTU(JCC, JS2, JT0);
#else
                        J_SLTU(JCC, JT0, JS2); J_XORI(JCC, JCC, 1);
#endif
                    }
                    if (!(s_jit_dead & kJitFlagNZ)) { J_SUBU(JT0, JT0, JS2); jit_set_nz(JT0, byte); }
                    break;
                }
                J_XORI(JT1, JS2, (int)m);
                J_ADDU(JT0, JT0, JT1); J_ADDIU(JT0, JT0, 1);     /* (reg & m) + (value ^ m) + 1 */
                if (JIT_C_LIVE) {
                J_SRL(JT1, JT0, byte ? 8 : 16);                    /* carry: result > m */
                J_MTC1(JT1, FC);
                }
                jit_set_nz(JT0, byte);
                break;
            case JO_BIT:
                /* Z from A & value; from memory also N and V from the
                 * value's top bits. The immediate form leaves N as it is. */
                if (s_jit_cache) {
                J_AND(JT0, JCA, JS2); J_ANDI(JT0, JT0, (int)m);
                } else {
                J_MFC1(JT0, FA);
                J_AND(JT0, JT0, JS2); J_ANDI(JT0, JT0, (int)m);
                }
                J_SLTU(JT0, JZERO, JT0);                       /* 1 = not zero */
                if (o.mode == JM_IMM) {
                    J_MFC1(JT1, FNZ);
                    J_SRL(JT1, JT1, 15); J_SLTU(JT1, JZERO, JT1);
                } else {
                    J_SRL(JT1, JS2, byte ? 7 : 15); J_ANDI(JT1, JT1, 1);
                    J_SRL(JT2, JS2, byte ? 6 : 14); J_ANDI(JT2, JT2, 1);
                    J_MTC1(JT2, FV);
                }
                J_SLL(JT1, JT1, 16); J_OR(JT0, JT0, JT1);     /* (N ? 0x10000 : 0) | (Z ? 0 : 1) */
                J_MTC1(JT0, FNZ);
                break;
            case JO_ADC: case JO_SBC:
                /* Binary mode (jit816_run keeps blocks with these out of
                 * decimal mode): (A & m) + value + C, SBC with the value's
                 * bits inverted. */
                if (o.op == JO_SBC) J_XORI(JS2, JS2, (int)m);
                J_MFC1(JT0, FA);
                const int cin = jit_c_get(JT1);
                J_ANDI(JT2, JT0, (int)m);
                J_ADDU(JT3, JT2, JS2); J_ADDU(JT3, JT3, cin);           /* result */
                if (!(s_jit_dead & kJitFlagV)) {
                J_XOR(JT4, JT2, JS2); J_XOR(JT5, JS2, JT3);              /* overflow: same signs in, another out */
                jR(JT4, JZERO, JT4, 0, 0x27);                            /* nor: ~(A ^ value) */
                J_AND(JT4, JT4, JT5);
                J_SRL(JT4, JT4, byte ? 7 : 15); J_ANDI(JT4, JT4, 1);
                J_MTC1(JT4, FV);
                }
                if (JIT_C_LIVE) {
                const int cd = jit_c_dst(JT4);
                J_SRL(cd, JT3, byte ? 8 : 16); J_ANDI(cd, cd, 1);       /* carry: result > m */
                jit_c_put(cd);
                }
                if (byte) { J_ANDI(JT0, JT0, 0xff00); J_ANDI(JT3, JT3, 0xff); J_OR(JT3, JT3, JT0); }
                else J_ANDI(JT3, JT3, 0xffff);
                J_MTC1(JT3, FA);
                jit_set_nz(JT3, byte);
                break;
            default: break;   /* stores, INC, DEC */
            }
        }
        /* The step's end: clock, SPC pending time, count, event. */
#if SNESRECOMP_JIT_LIFT
    lift_step_end:;
#endif
        const uint32_t w_step = s_jit_n;
        g_jit816_words[0] += w_step - w_start;
        if (SNESRECOMP_HLE_DRAFT) { }
        else if (bus) J_DSUBU(JR, JR, JS4); else jI(25, JR, JR, -(int)fixed);   /* (daddiu) */
        if (!SNESRECOMP_JIT_STEP_RUN) J_ADDIU(JS1, JS1, 1); else if (++spend == 31) { J_ADDIU(JS1, JS1, 31); spend = 0; }   /* (R3: owed by the run) */
        /* SNESRECOMP_JIT_BLOCK_TIME 2: no event can fall in a block that was
         * entered, and this instruction cannot reach C (no bus access, or a
         * dense form at a fixed or indexed address): no test of its own. */
        notest[i] = (SNESRECOMP_JIT_BLOCK_TIME >= 2 || !JIT_TIME) && !kJitBias && (!bus || lin[i] || (ldense[i] >= 0 && dkind[i] <= 3));   /* (lin: a lowered run's WRAM access; its code has all run, so no exit can name it) */
        if (notest[i]) { /* (nothing) */ }
        else {
        if (kJitBias && ldense[i] < 0) { jbr(1, JR, 16, lsoft); J_ORI(JT0, JZERO, i); }   /* bltzal: the block's soft stub, which comes back here or leaves */
        else JIT_TIME_TEST(i, ldense[i] >= 0 ? ldense[i] : lthunk_next);   /* (the delay slot names the instruction) */
        }
        g_jit816_words[1] += s_jit_n - w_step;
        if (ldense[i] >= 0) { g_jit816_dense[0]++; g_jit816_dense[1] += s_jit_n - w_start; g_jit816_dense_kind[dkind[i]]++; }
        { int k = o.mode;
          if (o.mode == JM_ABS && (b1 | b2 << 8) < 0x2000) k = 21;
          else if ((o.mode == JM_AL || o.mode == JM_ALX) && (b3 == 0x7e || b3 == 0x7f)) k = 22;
          else if (push) k = 23;
          else if (pull) k = 24;
          g_jit816_cls_n[k]++; g_jit816_cls_w[k] += s_jit_n - w_start; }
        jbind(lexit[i]);
        tab[i] = (uint32_t)ipc[i] | (uint32_t)last_byte << 16 | (uint32_t)(ilen[i] - 1) << 24 | (bus ? 0u : 1u << 26) |
                 (SNESRECOMP_JIT_STEP_RUN ? (uint32_t)spend << 27 : 0u);
        g_jit816_words[2] += 1;   /* (its table entry) */
    }
    /* Past the last instruction: back to the interpreter, as its event exit
     * but counted as the block's end. Then the thunks and the table. */
    /* (first: the dense instructions' way out at the event, which leaves
     * the cartridge's bus address as their last access's; and the same for
     * a dense last instruction, on the way past it) */
    #define JIT_DBUS(k) do { \
        if (dbus[k] & 0x8000000u) { J_MFC1(JT6, FS); J_ADDIU(JT6, JT6, (int)(dbus[k] & 1u)); J_ANDI(JT6, JT6, 0xffff); } \
        else if (dbus[k] & 0x1000000u) { J_MFC1(JT6, FDB); J_SLL(JT6, JT6, 16); J_ORI(JT6, JT6, (int)(dbus[k] & 0xffffu)); } \
        else jli(JT6, dbus[k] & 0xFFFFFFu); \
        if (dbus[k] & 0x2000000u) J_ADDU(JT6, JT6, JCX); \
        if (dbus[k] & 0x4000000u) J_ADDU(JT6, JT6, JCY); } while (0)
    { const int lover = jlabel();
      bool any = false;
      for (int i = 0; i < n; i++) any |= ldense[i] >= 0;
      if (any) {
        jbr(4, JZERO, JZERO, lover); J_NOP();
        for (int i = 0; i < n; i++) {
            if (ldense[i] < 0) continue;
            jbind(ldense[i]);                 /* (t0 = i, from the delay slot of the branch here) */
            if (notest[i]) continue;          /* (no test, so no way here: nothing to emit) */
            JIT_DBUS(i);
            jjal_code(s_jit_setbus); J_NOP();
            jbr(4, JZERO, JZERO, lthunk_next); J_NOP();
        }
        for (int i = 0; i < n; i++) {         /* the general form of the dense pushes and pulls */
            if (sgen[i] < 0) continue;
            const uint32_t la = bank | ((ipc[i] + ilen[i] - 1u) & 0xFFFFu);
            const uint8_t lb = pg[(ipc[i] + ilen[i] - 1u) & 0x1FFFu];
            const int op = iop[i].op;
            jbind(sgen[i]);
            if (op == JO_PHA || op == JO_PHX || op == JO_PHY || op == JO_PHB || op == JO_PHK || op == JO_PHD || op == JO_PHP)
                jit_push_general(sbyte[i], la, lb, ilen[i]);
            else jit_pull_general(sbyte[i], la, lb);
            jbr(4, JZERO, JZERO, sjoin[i]); J_NOP();
        }
        jbind(lover);
      } }
    jbind(label[n]);
    s_jit_dead = 0;
    const uint32_t w_tail = s_jit_n;
    if (dbus[n - 1] != 0xFFFFFFFFu) { JIT_DBUS(n - 1); jjal_code(s_jit_setbus); J_NOP(); }
    #undef JIT_DBUS
    J_ADDIU(JT5, JZERO, -2);
    jbr(4, JZERO, JZERO, lthunk_to); J_ORI(JT0, JZERO, n - 1);
    for (int i = 0; i < n; i++) {   /* what an entry at each instruction skips of its run */
#if defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 28   /* (a deliberate error, never in a real build: an entry takes off one step too few) */
        if (pendb[i]) pendb[i]--;
#endif
        jpend[i] = (uint32_t)pendb[i] << kJitPendShift;
    }
    #undef JSTEP_ADD
    jbind(lsoft);
    if (kJitBias) {   /* ra = the step's successor; s2, s3: free between instructions */
        { const int lo = jaddr(JIT_EVENT_ADR); J_LD(JT1, lo, JB); }
        jbr(4, JT1, JZERO, lthunk_next);    /* the event time was dropped (a register access): an event, nothing to ask */
        J_MOVE(JS3, JRA);
        jjal_code(s_jit_c[JC_SOFT]);
        J_MOVE(JS2, JT0);
        jbr(4, JV0, JZERO, lthunk_next);    /* an event: out, with the instruction's index back in t0 */
        J_MOVE(JT0, JS2);
        J_JR(JS3);
        J_NOP();
    }
    jbind(lthunk_next);
    J_ADDIU(JT5, JZERO, -1);
    jbind(lthunk_to);
    {
        const uint32_t ta = (uint32_t)(uintptr_t)&s_jit_code[s_jit_n + 4];
        J_LUI(JT1, (int)(ta >> 16));
        J_ORI(JT1, JT1, (int)(ta & 0xffffu));
        jj(s_jit_xcommon);
        J_LUI(JT2, (int)(bank >> 16));
        for (int i = 0; i < n; i++) jput(tab[i]);
    }
    g_jit816_words[5] += s_jit_n - w_tail - (uint32_t)n;   /* (the table's words are counted with the instructions) */
    s_jit_cache = false;
    jfix_all();
    if (s_jit_full) return -1;
    if (place && jit_on_shared_lines(w_block, s_jit_n)) return -2;   /* (the caller moves it) */
#ifdef N64_JIT_DUMP
    /* The code of a few blocks, for reading (objdump -b binary -m mips). */
    { extern void n64_platform_log(const char *fmt, ...);
      static uint32_t seen, dumped;
      if (++seen > (uint32_t)(N64_JIT_DUMP) && dumped < 24) {
        dumped++;
        const uint32_t w0 = at[0];
        n64_platform_log("[jitdump] block %06lx mx %lu insns %d words %lu\n", (unsigned long)(bank | ipc[0]),
                         (unsigned long)mx, n, (unsigned long)(s_jit_n - w0));
        for (int k = 0; k < n; k++)
          n64_platform_log("[jitdump] insn %04x op %02x at %lu\n", ipc[k], pg[ipc[k] & 0x1FFFu], (unsigned long)(at[k] - w0));
        for (uint32_t w = w0; w < s_jit_n; w += 8) {
          char line[100]; int o = 0;
          for (uint32_t k = w; k < w + 8 && k < s_jit_n; k++) o += snprintf(line + o, sizeof line - (size_t)o, "%08lx ", (unsigned long)s_jit_code[k]);
          n64_platform_log("[jitdump] w %s\n", line);
        }
      }
    }
#endif
    uint32_t arith = 0;
    for (int i = 0; i < n; i++) if (iop[i].op == JO_ADC || iop[i].op == JO_SBC) arith = 0x80000000u;
#if SNESRECOMP_JIT_EVICT   /* (the caller places the block, then adds its entries) */
    s_jit_made.base = 0x80000000u | (dense_key ? 1u << 27 : 0u) | (dl ? 1u << 26 : 0u) | mx << 24 | bank;
    s_jit_made.arith = arith;
    /* Made in the dense context and no dense form in it: good for both (kJitBothCtx). */
    s_jit_made.both = dense_key;
    for (int i = 0; i < n; i++) if (ldense[i] >= 0) s_jit_made.both = false;
    for (int i = 0; i < n; i++) { s_jit_made.pc[i] = ipc[i]; s_jit_made.at[i] = (lin[i] && !lrun[i]) ? 0u : at[i]; s_jit_made.pend[i] = (uint8_t)(jpend[i] >> kJitPendShift); }   /* (at 0: no entry, inside a lowered run) */
    {   /* each instruction's bound: the dearest the run of untested instructions from it on can be (0: it tests itself) */
        uint32_t run[kJitMaxInsns + 1];
        run[n] = 0;
        for (int i = n - 1; i >= 0; i--) run[i] = notest[i] && JIT_TIME ? (uint32_t)icost[i] + run[i + 1] : 0u;   /* (the draft: an instruction costs nothing) */
#if defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 8   /* (a deliberate error, never in a real build: a quarter of each bound) */
        for (int i = 0; i < n; i++) run[i] /= 4u;
#endif
        for (int i = 0; i < n; i++) {
            const uint32_t b = (run[i] + kJitBoundUnit - 1u) / kJitBoundUnit;
            s_jit_made.bnd[i] = (uint16_t)(b > kJitBoundMask ? kJitBoundMask : b);   /* (5,600 clocks at the very most: 2,800 units) */
        }
        for (int k = 0; k < nbback; k++)
            if (bback_at[k] < s_jit_limit)
                s_jit_code[bback_at[k]] |= (run[bback_tl[k]] + 1u) & 0xffffu;
    }
#else
    for (int i = 0; i < n; i++)
        if (!lin[i] || lrun[i])
        jit_add(0x80000000u | (dense_key ? 1u << 27 : 0u) | (dl ? 1u << 26 : 0u) | mx << 24 | bank | ipc[i], at[i], pg, arith | jpend[i]);
#endif
    g_jit816_stats[0]++;
    g_jit816_stats[1] += (uint32_t)n;
    return n;
}

/* Run translated code at pc24 if there is any (making it on the second
 * visit). Returns the instructions run; 0 = interpret this one. room = how
 * many instructions the step cap still allows. */
#if !SNESRECOMP_WRAM_POLL_QUIESCENT || !SNESRECOMP_FAST_READ_MAP
#error "jit816's read routines are bridge_bus_read's fast path as built with SNESRECOMP_WRAM_POLL_QUIESCENT=1 and the fast read map"
#endif
static uint32_t jit816_run(CpuState *cpu, Interp816 *in, uint32_t pc24, const uint8_t *pg, long room) {
    s_jit_cpu = cpu; s_jit_in = in;
    s_jit_store_ok = (uint8_t)cpu_wram_store_plain();
    if (!s_jit_n || g_memsel != s_jit_memsel) jit816_flush();
    const uint32_t mx = (cpu_m_flag() ? 2u : 0u) | (cpu_x_flag() ? 1u : 0u);
    const uint32_t dl = (cpu_D() & 0xffu) ? 1u : 0u;
    /* The dense forms' context (SNESRECOMP_JIT_DENSE), part of the key. */
    const uint32_t db = cpu_DB();
    const uint32_t dense = (SNESRECOMP_JIT_DENSE && cpu_D() == 0 && s_jit_store_ok &&
                            (db < 0x40u || (db >= 0x80u && db < 0xC0u) || db == 0x7Eu)) ? 1u : 0u;
    const uint32_t key = 0x80000000u | dense << 27 | dl << 26 | mx << 24 | (pc24 & 0xFFFFFFu);
    JitEntry *e = jit_find(key);
#ifdef N64_JIT_REPORT   /* host ticks spent making blocks (translation, copy, cache flushes), and the makes */
    uint32_t make_t0; __asm__ volatile("mfc0 %0, $9" : "=r"(make_t0));
    const uint32_t make_b0 = g_jit816_stats[0] + g_jit816_stats[5];
#define JIT_MAKE_NOTE() do { if (g_jit816_stats[0] + g_jit816_stats[5] != make_b0) { uint32_t t1_; \
        __asm__ volatile("mfc0 %0, $9" : "=r"(t1_)); g_jit816_make[0] += t1_ - make_t0; g_jit816_make[1]++; } } while (0)
#else
#define JIT_MAKE_NOTE() ((void)0)
#endif
    if (!e) {
        /* (the widths well away from the address's low bits: a REP or SEP and the
         * instruction after it differ in both, and must not share an entry --
         * each would put the other's first visit out, for good) */
        uint32_t *seen = &s_jit_seen[(pc24 ^ (pc24 >> 9) ^ mx << 7) & (kJitSeen - 1)];
        if (*seen == (key ^ 0x40000000u)) { JIT_WHY0(0); return 0; }   /* nothing translatable starts here */
#if SNESRECOMP_JIT_LIFT
        const bool mid = *jl_mid_slot(key) == key;   /* (inside a lowered run: made on the first visit) */
#else
        const bool mid = false;
#endif
        if (*seen != key && *seen != (key ^ 0x20000000u) && !mid) { *seen = key; JIT_WHY0(1); return 0; }
        (void)mid;
#if SNESRECOMP_JIT_EVICT
        if (s_jit_running) { g_jit816_nested++; JIT_WHY0(2); return 0; }
        if (s_jit_holding) {                                             /* the buffer is full of code that runs */
            if ((uint32_t)g_interp_bridge_steps - s_jit_hold < (uint32_t)kJitHoldSteps) { JIT_WHY0(3); return 0; }
            s_jit_holding = false;
        }
        if (s_jit_nent > kJitEntries - kJitEntries / 4) jit816_flush();   /* (not expected: the buffer bounds the entries) */
        s_jit_n = kJitTileEnd + 2; s_jit_limit = kJitCodeWords; s_jit_full = false;
        int n; JIT_PART(0, n = jit_translate(pc24, pg, (mx & 2) != 0, (mx & 1) != 0, dl != 0, false, dense != 0));
        if (n <= 0) {
            s_jit_full = false;
            g_jit816_stats[5]++; *seen = key ^ 0x40000000u;
            return 0;
        }
        const uint32_t len = s_jit_n - kJitTileEnd;
        uint32_t start; JIT_PART(1, start = jit_take(len));
        if (!start) { JIT_WHY0(4); return 0; }                           /* (still known as seen: made when there is room) */
        JIT_PART(2, {
        memcpy(&s_jit_code[start + 2], &s_jit_code[kJitTileEnd + 2], (len - 2) * 4);
        s_jit_code[start] = len | (uint32_t)n << kJitHdrNShift;
        s_jit_code[start + 1] = s_jit_made.base | (s_jit_made.both ? (uint32_t)kJitBothCtx : 0u);
        jit_set_table(start, len, (uint32_t)n);
#if SNESRECOMP_JIT_LIFT   /* (the instructions inside lowered runs, kept: see s_jl_mid) */
        for (int i = 0; i < n; i++)
            if (!s_jit_made.at[i]) {
                *jl_mid_slot(s_jit_made.base | s_jit_made.pc[i]) = s_jit_made.base | s_jit_made.pc[i];
                if (s_jit_made.both) *jl_mid_slot((s_jit_made.base ^ (uint32_t)kJitDenseBit) | s_jit_made.pc[i]) = (s_jit_made.base ^ (uint32_t)kJitDenseBit) | s_jit_made.pc[i];
            }
#ifdef N64_LIFT_DUMP   /* (diagnostic: instructions inside lowered runs, blocks made at one, blocks made) */
        { extern uint32_t g_jit816_lift[8];
          for (int i = 0; i < n; i++) if (!s_jit_made.at[i]) g_jit816_lift[6]++;
          if (mid) g_jit816_lift[5]++;
          g_jit816_lift[7]++; }
#endif
#endif
        for (int i = 0; i < n; i++)
            if (s_jit_made.at[i])
            jit_add(s_jit_made.base | s_jit_made.pc[i], s_jit_made.at[i] - kJitTileEnd + start, pg, s_jit_made.arith | s_jit_made.bnd[i] | (uint32_t)s_jit_made.pend[i] << kJitPendShift);
        if (s_jit_made.both) {
            for (int i = 0; i < n; i++)
                if (s_jit_made.at[i])
                jit_add((s_jit_made.base ^ (uint32_t)kJitDenseBit) | s_jit_made.pc[i], s_jit_made.at[i] - kJitTileEnd + start, pg, s_jit_made.arith | s_jit_made.bnd[i] | (uint32_t)s_jit_made.pend[i] << kJitPendShift);
            g_jit816_bothctx++;
        }
        });
        s_jit_n = start + len;   /* (the range to write back, below) */
#else
        if (s_jit_nent > kJitEntries / 2 || s_jit_n > kJitCodeWords - kJitBlockRoom) jit816_flush();
        const uint32_t start = s_jit_n;
        int n = jit_translate(pc24, pg, (mx & 2) != 0, (mx & 1) != 0, dl != 0, true, dense != 0);
        if (n == -2) {   /* past the shared routines' lines */
            const uint32_t o = start % kJitICacheWords;
            s_jit_n = start - o + (o < s_jit_shared_end ? 0u : (uint32_t)kJitICacheWords) + s_jit_shared_end;
            n = jit_translate(pc24, pg, (mx & 2) != 0, (mx & 1) != 0, dl != 0, false, dense != 0);
        }
        if (n <= 0) {
            if (n < 0) jit816_flush();
            else { s_jit_n = start; g_jit816_stats[5]++; *seen = key ^ 0x40000000u; }
            return 0;
        }
#endif
        JIT_PART(3, { data_cache_hit_writeback(&s_jit_code[start], (s_jit_n - start) * 4);
        inst_cache_hit_invalidate(&s_jit_code[start], (s_jit_n - start) * 4); });
        *seen = key ^ 0x20000000u;
        e = jit_find(key);
        if (!e) return 0;
    }
    JIT_MAKE_NOTE();
    if (e->pg != pg || (long)kJitRunMax + 2 * kJitMaxInsns >= room) { JIT_WHY0(5); return 0; }
    if ((e->n & 0x80000000u) && cpu_flag_D()) { JIT_WHY0(6); return 0; }   /* decimal arithmetic: the interpreter's */
    if (!(e->n & kJitUsed)) e->n |= kJitUsed;   /* (for collections: this block runs) */
#if SNESRECOMP_JIT_CHAIN
    const int32_t chain_room_was = s_jit_chain_room;   /* (a run nested in this one sets its own) */
    if (s_jit_chain_want == key) {
        s_jit_chain_want = 0;
        JitChain *const c = &s_jit_chain[(SNESRECOMP_JIT_CHAIN_HASH ? ((pc24 & 0xFFFFu) ^ ((pc24 & 0xFFFFu) >> 8)) : pc24) & (kJitChain - 1)];
        c->key = key; c->code = (uint32_t)(uintptr_t)&s_jit_code[e->code]; c->pg = pg;
        c->arith = ((e->n & 0x80000000u) ? 8u : 0u) | (e->n & (uint32_t)kJitBoundMask) << 4;   /* (and the bound, for the chained exit) */
        if (SNESRECOMP_JIT_STEP_RUN) c->arith |= ((e->n >> kJitPendShift) & 31u) << 4;   /* (the draft's bound is 0: the field carries what the entry skips) */
    }
    s_jit_chain_room = (int32_t)(room - ((long)kJitRunMax + 2 * kJitMaxInsns));
#endif
    bridge_jit_event_update();   /* (s_jit_event from the lean loop's event and the clock now) */
    if (SNESRECOMP_JIT_BLOCK_TIME) {
        /* Time for the block from here? (With SNESRECOMP_JIT_LAZY_REFRESH
         * s_jit_event is what the block counts down to; without, the
         * lean loop's event.) No event known is no time. */
        const uint64_t ev = SNESRECOMP_JIT_LAZY_REFRESH ? s_jit_event : s_lean_event;
        if (ev <= g_master_cycles + (uint64_t)(e->n & (uint32_t)kJitBoundMask) * kJitBoundUnit) {
            g_jit816_bt[!ev ? 0 : ev <= g_master_cycles ? 1 : 2]++; JIT_WHY0(7);
            if (ev && !(e->n & (uint32_t)kJitBoundMask)) g_jit816_bt[3]++;
#if SNESRECOMP_JIT_CHAIN
            s_jit_chain_room = chain_room_was;
#endif
            return 0;
        }
    }
    s_jit_running = true;
    const uint32_t ran = ((JitEnterFn)(void *)&s_jit_code[0])(&s_jit_code[e->code], in,
                                                              SNESRECOMP_JIT_STEP_RUN ? (e->n >> kJitPendShift) & 31u : 0u);
    s_jit_running = false;
#if SNESRECOMP_JIT_CHAIN
    s_jit_chain_room = chain_room_was;
#endif
    g_jit816_stats[2]++;
    g_jit816_stats[3] += ran;
    return ran;
}
