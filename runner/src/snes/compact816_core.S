/* The compact interpreter's handlers (COMPACT=1; compact816.inc makes the
 * lists and has the rare cases, as C functions called from here).
 *
 * A handler does one entry and goes on to the next. ip points past the entry
 * being run. A handler that finds its case is not plain goes to c8a_gen1
 * before it has changed anything. Order in this file is order in memory:
 * those used most in play come first (compact816_hot.inc), so that they lie
 * together in the instruction cache; an .ifndef keeps the general lists
 * further down from making them twice.
 *
 * Tested on the host by tools/n64/compact/run.sh (a MIPS emulator). */
	.set noreorder
	.set noat

/* the 65816's registers and the run's (compact816.inc, C8Frame) */
#define ip    $16
#define rA    $17
#define rX    $18
#define rY    $19
#define nz    $20   /* cpu_regs.h: a 16-bit result, or an 8-bit one << 8 */
#define cy    $21
#define left  $22   /* 64 bits */
#define hb    $23   /* what an entry's handler is an offset from */
#define ram   $30
#define cx    $3    /* v1 */
#define wrote $7    /* a3: writes not yet in the epoch */
#define rS    $12
#define rD    $13
#define pages $14
#define n4    $15   /* words of the lists before seg, times 4 */
#define lxp   $24
#define seg   $25
#define nh    $2    /* v0: the next handler */
/* free: at, a0-a2, t0-t3 ($8-$11), ra */
#define t0 $8
#define t1 $9
#define t2 $10
#define t3 $11
#define a0 $4
#define a1 $5
#define a2 $6
#define at $1
#define ra $31
#define sp $29
#define zero $0
/* the registers' homes between the C functions (fpu_slots.h) */
#define hA $f17
#define hX $f18
#define hY $f19
#define hS $f20
#define hD $f21
#define hDB $f22
#define hPB $f23
#define hMXID $f24
#define hNZ $f28
#define hC $f29
#define fV $f30
/* c8a_run's stack frame */
#define C8A_FRAME 128
#define C8A_LIMIT 40
#define C8A_F     44

#define C8_ID(n) .set n, c8id ; .set c8id, c8id + 1 ;
#define C8_IDS(id, n) .set id, c8id ; .set c8id, c8id + n ;
#define C8_LIST(i) .set c8id, 0 ;
#include "compact816_ids.h"

	.section .rodata.c8tab, "a", @progbits
	.balign 4
	.globl c8a_tab
c8a_tab:
	.section .text.compact.hot, "ax", @progbits
	.balign 32
	.globl c8a_base
c8a_base:
	nop                         /* (no handler has offset 0) */

/* a table row: the handler's place in s_c8_hop (w >= 0) or s_c8_hx */
.macro ROW at_, w_, m_, l_
	.pushsection .rodata.c8tab, "a", @progbits
	.2byte \at_, \w_, \m_, 0
	.4byte \l_
	.popsection
.endm
.macro HX id, l_
	ROW \id, -1, 0, \l_
\l_:
.endm

/* An entry is 4 bytes: the handler, and 16 bits of operand at K(ip). Some
 * have 4 more, at 0(ip) (compact816.inc, C8Op). W: the size of the entry
 * being handled. */
#define K -2
	.set W, 4
.macro SIZE m                          /* of form m */
	.set W, 4
.irp f, SL, LX, LY
.ifc \m, \f
	.set W, 8
.endif
.endr
.endm
/* on to the next entry, whose handler LDNH has read into nh */
.macro LDNH
	lhu   nh, W - 4(ip)
.endm
.macro NX last:vararg
	addu  nh, nh, hb
	addiu ip, ip, W
	jr    nh
	 \last
.endm
/* the entry o goes to (o + 4 is in ip) */
.macro TARGET r
	lh    \r, K(ip)
	sll   \r, \r, 2
	addu  \r, \r, ip
.endm
/* from an entry's place in the lists: its key's, and its clocks' */
#define C8_OPS 32768                     /* (SNESRECOMP_COMPACT_OPS) */
#define KEYS_HI (4 * C8_OPS >> 16)
#define KEYS_LO 4096
#define CLKS_HI (8 * C8_OPS >> 16)
#define CLKS_LO 6144

/* ---- operands: a0 = the host address; W = 1 or 2 bytes ---- */
.macro EA_S W
	lhu   a0, K(ip)
	LDNH
	addu  a0, a0, ram
.endm
.macro EA_SL W
	lw    a0, 0(ip)
	LDNH
.endm
.macro EA_D W
	lhu   a0, K(ip)
	LDNH
	addu  a0, a0, rD
	andi  a0, a0, 0xffff
	sltiu t1, a0, 0x2001 - \W
	beqz  t1, c8a_gen1
	 addu a0, a0, ram
.endm
.macro EA_XL W, r
	lhu   a2, K(ip)
	LDNH
	addu  a0, a2, \r
	sltiu t1, a0, 0x2001 - \W
	beqz  t1, c8a_gen1
	 addu a0, a0, ram
.endm
.macro EA_XH W, r
	lhu   a2, K(ip)
	LDNH
	addu  a0, a2, \r
	addiu t1, a0, \W - 1
	srl   t1, t1, 17
	bnez  t1, c8a_gen1
	 addu a0, a0, ram
.endm
.macro EA_XR W, r                      /* (in DB's bank) */
	lhu   a2, K(ip)
	LDNH
	addu  a0, a2, \r
	srl   t1, a0, 16
	bnez  t1, c8a_gen1
	 mfc1 t2, hDB
	srl   t1, a0, 13
	sll   t2, t2, 3
	or    t2, t2, t1
	sll   t2, t2, 2
	addu  t2, t2, pages
	lw    t2, 0(t2)
	andi  a0, a0, 0x1fff
	beqz  t2, c8a_gen1
	 addu t2, t2, a0
.if \W == 2
	xori  a0, a0, 0x1fff
	beqz  a0, c8a_gen1
.endif
	 move a0, t2
.endm
/* the clocks of a page crossing are in the entry's price: back, if none */
.macro CROSS r
	andi  t1, a2, 0xff
	addu  t1, t1, \r
	andi  t1, t1, 0x100
	beql  t1, zero, 8f
	 daddiu left, left, 6
8:
.endm
.macro EA_XLX W
	EA_XL \W, rX
.endm
.macro EA_XLY W
	EA_XL \W, rY
.endm
.macro EA_XHX W
	EA_XH \W, rX
.endm
.macro EA_XHY W
	EA_XH \W, rY
.endm
.macro EA_XRX W
	EA_XR \W, rX
.endm
.macro EA_XRY W
	EA_XR \W, rY
.endm
.macro EA_XLXC W
	EA_XL \W, rX
	CROSS rX
.endm
.macro EA_XLYC W
	EA_XL \W, rY
	CROSS rY
.endm
.macro EA_XHXC W
	EA_XH \W, rX
	CROSS rX
.endm
.macro EA_XHYC W
	EA_XH \W, rY
	CROSS rY
.endm
.macro EA_XRXC W
	EA_XR \W, rX
	CROSS rX
.endm
.macro EA_XRYC W
	EA_XR \W, rY
	CROSS rY
.endm
/* a2 = a 24-bit address: plain memory by its page (c8a_any1/2 below) */
.macro ANY W
	bal   c8a_any\W
	 sll  a2, a2, 8
	LDNH
.endm
.macro DBK r                       /* a2 = DB, k + r */
	mfc1  a2, hDB
	lhu   t0, K(ip)
	sll   a2, a2, 16
	addu  a2, a2, t0
	addu  a2, a2, \r
.endm
.macro EA_AX W                     /* k + X, wherever that is (c8h_gen puts it in) */
	DBK   rX
	ANY   \W
.endm
.macro EA_AY W
	DBK   rY
	ANY   \W
.endm
.macro EA_LX W
	lw    a2, 0(ip)
	addu  a2, a2, rX
	ANY   \W
.endm
/* a2 = DB and the pointer at the entry's byte in the direct page (D = 0); t1 = the pointer's low byte */
.macro PTR16
	lhu   t0, K(ip)
	mfc1  a2, hDB
	addu  t0, t0, ram
	lbu   t2, 1(t0)
	lbu   t1, 0(t0)
	sll   t2, t2, 8
	sll   a2, a2, 16
	addu  a2, a2, t2
	addu  a2, a2, t1
.endm
.macro PTR24
	lhu   t0, K(ip)
	addu  t0, t0, ram
	lbu   a2, 2(t0)
	lbu   t2, 1(t0)
	lbu   t1, 0(t0)
	sll   a2, a2, 16
	sll   t2, t2, 8
	addu  a2, a2, t2
	addu  a2, a2, t1
.endm
.macro EA_IDP W
	PTR16
	ANY   \W
.endm
.macro EA_IDY W
	PTR16
	addu  a2, a2, rY
	ANY   \W
.endm
.macro EA_IDYC W
	PTR16
	addu  a2, a2, rY
	bal   c8a_any\W
	 sll  a2, a2, 8
	lhu   t2, K(ip)                /* (t1 is gone: the pointer's low byte again) */
	LDNH
	addu  t2, t2, ram
	lbu   t2, 0(t2)
	addu  t2, t2, rY
	andi  t2, t2, 0x100
	beql  t2, zero, 8f
	 daddiu left, left, 6
8:
.endm
.macro EA_IDL W
	PTR24
	ANY   \W
.endm
.macro EA_ILY W
	PTR24
	addu  a2, a2, rY
	ANY   \W
.endm
/* the same for a store: WRAM only */
.macro SA_S W
	EA_S \W
.endm
.macro SA_SL W
	EA_SL \W
.endm
.macro SA_D W
	EA_D \W
.endm
.macro SA_XLX W
	EA_XL \W, rX
.endm
.macro SA_XLY W
	EA_XL \W, rY
.endm
.macro SA_XHX W
	EA_XH \W, rX
.endm
.macro SA_XHY W
	EA_XH \W, rY
.endm
.macro ANYW W
	bal   c8a_anyw\W
	 sll  a2, a2, 8
	LDNH
.endm
.macro SA_LX W
	lw    a2, 0(ip)
	addu  a2, a2, rX
	ANYW  \W
.endm
.macro SA_LY W
	lw    a2, 0(ip)
	addu  a2, a2, rY
	ANYW  \W
.endm
.macro SA_IDP W
	PTR16
	ANYW  \W
.endm
.macro SA_IDY W
	PTR16
	addu  a2, a2, rY
	ANYW  \W
.endm
.macro SA_IDL W
	PTR24
	ANYW  \W
.endm
.macro SA_ILY W
	PTR24
	addu  a2, a2, rY
	ANYW  \W
.endm

/* ---- operations: a1 = the operand ---- */
.macro LD8
	lbu   a1, 0(a0)
.endm
.macro LD16
	lbu   a1, 1(a0)
	lbu   t0, 0(a0)
	sll   a1, a1, 8
	or    a1, a1, t0
.endm
.macro NXA8                        /* A's low byte from t1; N and Z */
	andi  rA, rA, 0xff00
	sll   nz, t1, 8
	NX    or rA, rA, t1
.endm
.macro DO_LDA8
	andi  rA, rA, 0xff00
	sll   nz, a1, 8
	NX    or rA, rA, a1
.endm
.macro DO_LDA16
	move  rA, a1
	NX    move nz, a1
.endm
.macro DO_LDX8
	sll   nz, a1, 8
	NX    move rX, a1
.endm
.macro DO_LDX16
	move  rX, a1
	NX    move nz, a1
.endm
.macro DO_LDY8
	sll   nz, a1, 8
	NX    move rY, a1
.endm
.macro DO_LDY16
	move  rY, a1
	NX    move nz, a1
.endm
.macro DO_AND8
	ori   a1, a1, 0xff00
	and   rA, rA, a1
	andi  t0, rA, 0xff
	NX    sll nz, t0, 8
.endm
.macro DO_AND16
	and   rA, rA, a1
	NX    move nz, rA
.endm
.macro DO_ORA8
	or    rA, rA, a1
	andi  t0, rA, 0xff
	NX    sll nz, t0, 8
.endm
.macro DO_ORA16
	or    rA, rA, a1
	NX    move nz, rA
.endm
.macro DO_EOR8
	xor   rA, rA, a1
	andi  t0, rA, 0xff
	NX    sll nz, t0, 8
.endm
.macro DO_EOR16
	xor   rA, rA, a1
	NX    move nz, rA
.endm
.macro DO_ADC8
	andi  t0, rA, 0xff
	addu  t1, t0, a1
	addu  t1, t1, cy               /* the sum */
	xor   t2, t0, a1
	xor   t3, t0, t1
	nor   t2, t2, zero
	and   t2, t2, t3
	srl   t2, t2, 7
	andi  t2, t2, 1
	mtc1  t2, fV
	srl   cy, t1, 8
	andi  t1, t1, 0xff
	NXA8
.endm
.macro DO_ADC16
	addu  t1, rA, a1
	addu  t1, t1, cy
	xor   t2, rA, a1
	xor   t3, rA, t1
	nor   t2, t2, zero
	and   t2, t2, t3
	srl   t2, t2, 15
	andi  t2, t2, 1
	mtc1  t2, fV
	srl   cy, t1, 16
	andi  rA, t1, 0xffff
	NX    move nz, rA
.endm
.macro DO_SBC8
	xori  a1, a1, 0xff
	DO_ADC8
.endm
.macro DO_SBC16
	xori  a1, a1, 0xffff
	DO_ADC16
.endm
.macro CMPR8 r
	andi  t0, \r, 0xff
	subu  t1, t0, a1
	sltu  cy, t0, a1
	andi  t1, t1, 0xff
	sll   nz, t1, 8
	NX    xori cy, cy, 1
.endm
.macro CMPR16 r
	subu  t1, \r, a1
	sltu  cy, \r, a1
	andi  nz, t1, 0xffff
	NX    xori cy, cy, 1
.endm
.macro DO_CMP8
	CMPR8 rA
.endm
.macro DO_CMP16
	CMPR16 rA
.endm
.macro DO_CPX8
	CMPR8 rX
.endm
.macro DO_CPX16
	CMPR16 rX
.endm
.macro DO_CPY8
	CMPR8 rY
.endm
.macro DO_CPY16
	CMPR16 rY
.endm
.macro BITS nbit, vbit                 /* N and V from the operand, Z from A and it */
	srl   t0, a1, \vbit
	andi  t0, t0, 1
	mtc1  t0, fV
	srl   t2, a1, \nbit
	sll   t2, t2, 16
	and   t1, rA, a1
	sltu  t1, zero, t1
	NX    or nz, t2, t1
.endm
.macro DO_BIT8
	BITS 7, 6
.endm
.macro DO_BIT16
	BITS 15, 14
.endm
.macro ZKEEP                       /* Z from A and a1; N as it was: nz's new value in t1 */
	and   t1, rA, a1
	sltu  t1, zero, t1
	srl   t2, nz, 15                /* (N: nz is $8000 or more) */
	sltu  t2, zero, t2
	sll   t2, t2, 16
	or    t1, t1, t2
.endm

.macro OPR op, w, m                      /* a read */
.ifndef \op\()\w\()_\m
	ROW CO_\op, ((\w & 8) >> 3), CM_\m, \op\()\w\()_\m
\op\()\w\()_\m:
	SIZE  \m
.if \w == 8
	EA_\m 1
.else
	EA_\m 2
.endif
	LD\w
	DO_\op\w
	.set W, 4
.endif
.endm
.macro OPI op, w                         /* an immediate */
.ifndef \op\()\w\()_IMM
	ROW CO_\op, ((\w & 8) >> 3), CM_IMM, \op\()\w\()_IMM
\op\()\w\()_IMM:
.ifc \op, BIT
	lhu   a1, K(ip)
	LDNH
	ZKEEP
	NX    move nz, t1
.else
	lhu   a1, K(ip)
	LDNH
	DO_\op\w
.endif
.endif
.endm

.macro ST8 r
	addiu wrote, wrote, 1
	NX    sb \r, 0(a0)
.endm
.macro ST16 r
	srl   t0, \r, 8
	sb    \r, 0(a0)
	addiu wrote, wrote, 2
	NX    sb t0, 1(a0)
.endm
.macro OPW op, w, m                      /* a store */
.ifndef \op\()\w\()_\m
	ROW CO_\op, ((\w & 8) >> 3), CM_\m, \op\()\w\()_\m
\op\()\w\()_\m:
	SIZE  \m
.if \w == 8
	SA_\m 1
.else
	SA_\m 2
.endif
.ifc \op, STA
	ST\w  rA
.endif
.ifc \op, STX
	ST\w  rX
.endif
.ifc \op, STY
	ST\w  rY
.endif
.ifc \op, STZ
	ST\w  zero
.endif
	.set W, 4
.endif
.endm

/* read, change, write: a1 to t1, not cut to the width */
.macro CH_INC w
	addiu t1, a1, 1
.endm
.macro CH_DEC w
	addiu t1, a1, -1
.endm
.macro CH_ASL w
	sll   t1, a1, 1
	srl   cy, t1, \w
.endm
.macro CH_ROL w
	sll   t1, a1, 1
	or    t1, t1, cy
	srl   cy, t1, \w
.endm
.macro CH_LSR w
	srl   t1, a1, 1
	andi  cy, a1, 1
.endm
.macro CH_ROR w
	sll   t1, cy, \w
	or    t1, t1, a1
	srl   t1, t1, 1
	andi  cy, a1, 1
.endm
.macro OPM op, w, m
.ifndef \op\()\w\()_\m
	ROW CO_\op, ((\w & 8) >> 3), CM_\m, \op\()\w\()_\m
\op\()\w\()_\m:
	SIZE  \m
.if \w == 8
	SA_\m 1
.else
	SA_\m 2
.endif
	LD\w
	CH_\op \w
.if \w == 8
	andi  t1, t1, 0xff
	sll   nz, t1, 8
	ST8   t1
.else
	andi  nz, t1, 0xffff
	ST16  nz
.endif
	.set W, 4
.endif
.endm
.macro OPT op, w, m                     /* TSB, TRB */
.ifndef \op\()\w\()_\m
	ROW CO_\op, ((\w & 8) >> 3), CM_\m, \op\()\w\()_\m
\op\()\w\()_\m:
	SIZE  \m
.if \w == 8
	SA_\m 1
.else
	SA_\m 2
.endif
	LD\w
	ZKEEP
	move  nz, t1
.ifc \op, TSB
	or    t1, a1, rA
.else
	nor   t1, rA, zero
	and   t1, a1, t1
.endif
	ST\w  t1
	.set W, 4
.endif
.endm

/* ---- registers: O id, handler name ---- */
.macro LBL id, w
	ROW CH_\id\w, -1, 0, h_\id\w
h_\id\w:
	LDNH
.endm
.macro STEPR id, w, r, d               /* INX and the like */
.ifndef h_\id\w
	LBL   \id, \w
.if \w == 8
	addiu t1, \r, \d
	andi  \r, t1, 0xff
	NX    sll nz, \r, 8
.else
	addiu t1, \r, \d
	andi  \r, t1, 0xffff
	NX    move nz, \r
.endif
.endif
.endm
.macro MOVR id, w, d, r                /* to an index register */
.ifndef h_\id\w
	LBL   \id, \w
.if \w == 8
	andi  \d, \r, 0xff
	NX    sll nz, \d, 8
.else
	move  \d, \r
	NX    move nz, \r
.endif
.endif
.endm
.macro TOA id, w, r, d                 /* A = r + d */
.ifndef h_\id\w
	LBL   \id, \w
	addiu t1, \r, \d
.if \w == 8
	andi  t1, t1, 0xff
	NXA8
.else
	andi  rA, t1, 0xffff
	NX    move nz, rA
.endif
.endif
.endm
.macro SHA op, w                       /* ASL A and the like */
.ifndef h_\op\()A\w
	LBL   \op\()A, \w
.if \w == 8
	andi  a1, rA, 0xff
	CH_\op 8
	andi  t1, t1, 0xff
	NXA8
.else
	move  a1, rA
	CH_\op 16
	andi  rA, t1, 0xffff
	NX    move nz, rA
.endif
.endif
.endm
.macro OPO id
.ifndef h_\id
	LBL   \id,
	OP_\id
.endif
.endm
.macro OP_XBA
	srl   t1, rA, 8
	andi  t0, rA, 0xff
	sll   t0, t0, 8
	or    rA, t0, t1
	NX    sll nz, t1, 8
.endm
.macro OP_TXS
	NX    move rS, rX
.endm
.macro OP_TCS
	NX    move rS, rA
.endm
.macro OP_TSC
	move  rA, rS
	NX    move nz, rS
.endm
.macro OP_TDC
	move  rA, rD
	NX    move nz, rD
.endm
.macro OP_NOP
	NX    nop
.endm
.macro OP_CLC
	NX    move cy, zero
.endm
.macro OP_SEC
	NX    li cy, 1
.endm
.macro OP_CLV
	NX    mtc1 zero, fV
.endm
.macro OP_CLI
	mfc1  t0, hMXID
	li    t1, ~4
	and   t0, t0, t1
	NX    mtc1 t0, hMXID
.endm
.macro OP_SEI
	mfc1  t0, hMXID
	ori   t0, t0, 4
	NX    mtc1 t0, hMXID
.endm
.macro OP_SEP
	lhu   t1, K(ip)
	mfc1  t0, hMXID
	andi  t2, t1, 0x3c
	or    t0, t0, t2
	mtc1  t0, hMXID
	andi  t2, t1, 0x10
	beqz  t2, 1f
	 andi t3, t1, 0x40
	andi  rX, rX, 0xff
	andi  rY, rY, 0xff
1:	beqz  t3, 2f
	 andi t2, t1, 1
	li    t0, 1
	mtc1  t0, fV
2:	or    cy, cy, t2
	srl   cx, t1, 8
	NX    sll cx, cx, 24
.endm
.macro OP_REP
	lhu   t1, K(ip)
	mfc1  t0, hMXID
	andi  t2, t1, 0x3c
	nor   t2, t2, zero
	and   t0, t0, t2
	mtc1  t0, hMXID
	andi  t3, t1, 0x40
	bnezl t3, 1f
	 mtc1 zero, fV
1:	andi  t2, t1, 1
	xori  t2, t2, 1
	and   cy, cy, t2
	srl   cx, t1, 8
	NX    sll cx, cx, 24
.endm

/* ---- the stack: in WRAM's first 8 KB, or not plain ---- */
.macro PUSH1 r
	addiu t0, rS, -1
	sltiu t1, t0, 0x1fff
	beqz  t1, c8a_gen1
	 addu t2, rS, ram
	addiu wrote, wrote, 1
	sb    \r, 0(t2)
	NX    move rS, t0
.endm
.macro PUSH2 r
	addiu t0, rS, -2
	sltiu t1, t0, 0x1ffe
	beqz  t1, c8a_gen1
	 addu t2, rS, ram
	srl   t3, \r, 8
	sb    t3, 0(t2)
	sb    \r, -1(t2)
	addiu wrote, wrote, 2
	NX    move rS, t0
.endm
.macro PUSHR id, w, r
.ifndef h_\id\w
	LBL   \id, \w
.if \w == 8
	PUSH1 \r
.else
	PUSH2 \r
.endif
.endif
.endm
.macro PULLR id, w, r
.ifndef h_\id\w
	LBL   \id, \w
.if \w == 8
	sltiu t1, rS, 0x1fff
	beqz  t1, c8a_gen1
	 addu t2, rS, ram
	lbu   t1, 1(t2)
	addiu rS, rS, 1
.ifc \id, PLA
	NXA8
.else
	move  \r, t1
	NX    sll nz, t1, 8
.endif
.else
	sltiu t1, rS, 0x1ffe
	beqz  t1, c8a_gen1
	 addu t2, rS, ram
	lbu   \r, 2(t2)
	lbu   t0, 1(t2)
	addiu rS, rS, 2
	sll   \r, \r, 8
	or    \r, \r, t0
	NX    move nz, \r
.endif
.endif
.endm
.macro OP_PHK
	lhu   a1, K(ip)
	PUSH1 a1
.endm
.macro OP_PHD
	PUSH2 rD
.endm
.macro OP_PHP
	mfc1  a1, hMXID
	mfc1  a2, fV
	srl   t1, nz, 15
	sltu  t1, zero, t1
	sll   t1, t1, 7
	or    a1, a1, t1
	sll   a2, a2, 6
	or    a1, a1, a2
	andi  t1, nz, 0xffff
	sltiu t1, t1, 1
	sll   t1, t1, 1
	or    a1, a1, t1
	or    a1, a1, cy
	PUSH1 a1
.endm

/* ---- transfers ----
 * A conditional branch: entry id + 8 forward, back, back a short way. A
 * branch taken forward goes by c8a_fwd, back by c8a_backw. */
.macro CONDJ n_, to                    /* to `to` if the branch of opcode n_ << 5 | 0x10 is taken (its delay slot is the next instruction) */
.if \n_ == 0
	srl   t1, nz, 15
	beqz  t1, \to
.endif
.if \n_ == 1
	srl   t1, nz, 15
	bnez  t1, \to
.endif
.if \n_ == 2
	mfc1  t1, fV
	beqz  t1, \to
.endif
.if \n_ == 3
	mfc1  t1, fV
	bnez  t1, \to
.endif
.if \n_ == 4
	beqz  cy, \to
.endif
.if \n_ == 5
	bnez  cy, \to
.endif
.if \n_ == 6
	andi  t1, nz, 0xffff
	bnez  t1, \to
.endif
.if \n_ == 7
	andi  t1, nz, 0xffff
	beqz  t1, \to
.endif
.endm
.macro OPB n_, way
.ifndef h_br\way\n_
.ifc \way, f
	ROW (CH_BRF + \n_), -1, 0, h_brf\n_
h_brf\n_:
	CONDJ \n_, c8a_fwd
.else
	ROW (CH_BRB + \n_), -1, 0, h_brb\n_
	ROW (CH_BRL + \n_), -1, 0, h_brb\n_    /* (c8h_back tells them apart) */
h_brb\n_:
	CONDJ \n_, c8a_backw
.endif
	 lhu  t0, 2(ip)                 /* (not taken: the next run's clocks) */
	lhu   nh, 4(ip)
	dsubu left, left, t0
	blez  left, c8a_slow4
	 addu nh, nh, hb
	jr    nh
	 addiu ip, ip, 8
.endif
.endm

/* A return: S and the return address in WRAM's first 8 KB and the target in
 * the return table, or c8h_ret does all of it. */
.macro RET id, long
.ifndef h_\id
	ROW CH_\id, -1, 0, h_\id
h_\id:
	lw    t3, C8A_LIMIT(sp)
	addiu t0, rS, 2 + \long
	sltiu t1, t0, 0x2000
	beqz  t1, c8a_ret
	 sltu t1, t3, t0
	bnez  t1, c8a_ret
	 addu t2, rS, ram
	lbu   a1, 2(t2)
	lbu   a0, 1(t2)
.if \long
	lbu   a2, 3(t2)
.else
	mfc1  a2, hPB
.endif
	sll   a1, a1, 8
	or    a1, a1, a0
	addiu a1, a1, 1
	andi  a1, a1, 0xffff
	sll   t1, a2, 16
	or    a1, a1, t1
	or    a1, a1, cx               /* the key */
	srl   t1, a1, 8
	xor   t1, t1, a1
	andi  t1, t1, 0x3ff            /* (kC8Ret) */
	sll   t1, t1, 3
	lui   t2, %hi(s_c8_ret)
	addu  t2, t2, t1
	lw    t1, %lo(s_c8_ret)(t2)
	lw    t3, %lo(s_c8_ret + 4)(t2)  /* the entry's number, its run's clocks */
	bne   t1, a1, c8a_ret
	 subu t1, ip, seg
	addu  n4, n4, t1
	srl   t1, n4, 16               /* (4 kC8Run words: c8h_ret's to leave) */
	bnez  t1, c8a_retfull
	 move rS, t0
.if \long
	mtc1  a2, hPB
.endif
	b     c8a_num
	 andi t0, t3, 0xffff
.endif
.endm

#include "compact816_hot.inc"

/* ---- the shared ends ---- */
	.balign 32
c8a_fwd:                               /* a branch taken forward */
	daddiu left, left, -6
c8a_take:                              /* to where CUR goes */
	subu  t1, ip, seg
	addu  n4, n4, t1
	addiu lxp, ip, -4
c8a_to:
	lhu   t0, 0(ip)
	lh    t1, K(ip)
	sll   t1, t1, 2
	addu  ip, ip, t1
c8a_enter:                             /* into the run at ip, whose clocks are t0, seg set */
	move  seg, ip
c8a_enter1:                            /* (none left: the slow way) */
	lhu   nh, 0(ip)
	dsubu left, left, t0
	blez  left, c8a_slow
	 addu nh, nh, hb
	jr    nh
	 addiu ip, ip, 4
c8a_num:                               /* into the run at the entry numbered t3 >> 16, after a call or return */
	srl   t3, t3, 16
	sll   t3, t3, 2
	lui   ip, %hi(s_c8_l)
	addu  ip, ip, t3
	addiu ip, ip, %lo(s_c8_l)
	b     c8a_enter
	 move lxp, zero

c8a_backw:
	b     c8a_backj
	 daddiu left, left, -6
	HX CH_JMPB, h_jmpb
	ROW CH_JMPL, -1, 0, h_jmpb
/* A transfer back: the progress rule. Its common answer is here: not the head
 * of a port poll, and A, X and Y differ from the last time control came back
 * to it (c8_back's table). c8h_back does the rest, whole. */
c8a_backj:
	sltiu t0, n4, 44                 /* (the run's first instructions: c8h_back) */
	bnez  t0, c8a_backc
	 lh   t3, K(ip)                  /* the target */
	sll   t3, t3, 2
	blez  left, c8a_backc
	 subu t1, ip, seg
	addu  a1, n4, t1
	srl   t0, a1, 14                 /* (kC8Run words) */
	bnez  t0, c8a_backc
	 addu t3, t3, ip
	lui   t0, KEYS_HI
	addu  t0, t0, t3
	lw    t0, KEYS_LO(t0)
	lui   t2, %hi(s_port_head_mask)
	ld    a2, %lo(s_port_head_mask + 8)(t2)
	ld    t2, %lo(s_port_head_mask)(t2)
	sll   t0, t0, 8
	srl   t0, t0, 8                  /* its address */
	srl   t1, t0, 6
	dsrlv t2, t2, t0                 /* (by its low six bits) */
	dsrlv a2, a2, t1                 /* (by the next six) */
	and   t2, t2, a2
	andi  t2, t2, 1
	bnez  t2, c8a_backc
	 lui  t1, 0x9E37
	ori   t1, t1, 0x79B1
	multu t0, t1
	srl   t2, t0, 4
	xor   t2, t2, t0
	andi  t2, t2, 15
	sll   t2, t2, 3
	lui   a2, %hi(s_lean_back)
	addu  a2, a2, t2
	mflo  t1
	xor   t1, t1, rA
	sll   t2, rX, 8
	xor   t1, t1, t2
	sll   t2, rY, 16
	xor   t1, t1, t2
	lw    t2, %lo(s_lean_back)(a2)
	beq   t1, t2, c8a_backc
	 srl  t2, t0, 16
	sw    t1, %lo(s_lean_back)(a2)
	sw    zero, %lo(s_lean_back + 4)(a2)
#ifdef C8A_LOG                                 /* (the test's: what was asked, and when) */
	lui   t1, %hi(g_nback)
	lw    a2, %lo(g_nback)(t1)
	addiu $2, a2, 1
	sw    $2, %lo(g_nback)(t1)
	andi  a2, a2, 0xffff
	sll   a2, a2, 2
	lui   t1, %hi(g_backlog)
	addu  t1, t1, a2
	sw    t0, %lo(g_backlog)(t1)
	lui   t1, %hi(g_backn)
	addu  t1, t1, a2
	sw    left, %lo(g_backn)(t1)
#endif
	mtc1  t2, hPB
	move  n4, a1
	addiu lxp, ip, -4
	lhu   t0, 0(ip)
	b     c8a_enter
	 move ip, t3
	.pushsection .text.compact.late, "ax", @progbits   /* (seldom: the handlers after this one keep their places) */
c8a_backc:
	lui   t0, %hi(c8h_back)
	b     c8a_call
	 addiu t0, t0, %lo(c8h_back)
	.popsection
	HX CH_JMPF, h_jmpf
	TARGET t1
	lui   t2, KEYS_HI                /* the target's bank, from its key */
	addu  t2, t2, t1
	lbu   t1, KEYS_LO + 1(t2)
	b     c8a_take
	 mtc1 t1, hPB
	HX CH_JSR, h_jsr
	addiu t0, rS, -2
	sltiu t1, t0, 0x1ffe             /* (S from 2 to $1FFF) */
	beqz  t1, c8a_genx
	 addu t2, rS, ram
	lhu   a1, 2(ip)                  /* the return address */
	srl   t3, a1, 8
	sb    t3, 0(t2)
	sb    a1, -1(t2)
	addiu wrote, wrote, 2
	move  rS, t0
c8a_call_to:                           /* (lxp: none, after a call or return) */
	subu  t1, ip, seg
	addu  n4, n4, t1
	b     c8a_to
	 move lxp, zero
	HX CH_JSL, h_jsl
	addiu t0, rS, -3
	sltiu t1, t0, 0x1ffd
	beqz  t1, c8a_genx
	 addu t2, rS, ram
	mfc1  t3, hPB
	lhu   a1, 2(ip)
	sb    t3, 0(t2)
	srl   t3, a1, 8
	sb    t3, -1(t2)
	sb    a1, -2(t2)
	addiu wrote, wrote, 3
	move  rS, t0
	TARGET t1
	lui   t2, KEYS_HI
	addu  t2, t2, t1
	lbu   t1, KEYS_LO + 1(t2)
	b     c8a_call_to
	 mtc1 t1, hPB
	RET RET, 0
	RET RTL, 1
c8a_retfull:                           /* (the count is c8h_ret's to make) */
	subu  t1, ip, seg
	subu  n4, n4, t1
	addiu rS, rS, -2
	lhu   t1, -4(ip)                 /* RTL took one more */
	lui   t2, %hi(s_c8_hx + 2 * CH_RTL)
	lhu   t2, %lo(s_c8_hx + 2 * CH_RTL)(t2)
	beql  t1, t2, c8a_ret
	 addiu rS, rS, -1
c8a_ret:
	lui   t0, %hi(c8h_ret)
	b     c8a_call
	 addiu t0, t0, %lo(c8h_ret)
	HX CH_CONT, h_cont                  /* (no instruction: the list goes on elsewhere) */
	addiu t0, ip, -4
	subu  t1, t0, seg
	addu  n4, n4, t1
	bnel  t0, seg, 1f
	 addiu lxp, ip, -8
1:	b     c8a_to
	 nop
	HX CH_PRE, h_pre                    /* (in a slow copy; no instruction) */
	addiu n4, n4, -4
	blez  left, c8a_leave
	 lhu  t0, K(ip)
	LDNH
	NX    dsubu left, left, t0

/* the rest in C: each gets the frame, with the registers in their homes */
.macro TOC l_, f
\l_:
	lui   t0, %hi(\f)
	b     c8a_call
	 addiu t0, t0, %lo(\f)
.endm
	ROW CH_GEN, -1, 0, c8a_gen1
	TOC c8a_gen1, c8h_gen
	ROW CH_GENX, -1, 0, c8a_genx
	TOC c8a_genx, c8h_genx
	ROW CH_MOVE, -1, 0, c8a_move
	TOC c8a_move, c8h_move
	ROW CH_PORT, -1, 0, c8a_port
	TOC c8a_port, c8h_port
	ROW CH_EXIT, -1, 0, c8a_before
	TOC c8a_before, c8h_before
	ROW CH_LINK, -1, 0, c8a_link
	TOC c8a_link, c8h_link
	ROW CH_PLB, -1, 0, c8a_plb
c8a_plb:
	b     h_plb
	 sltiu t1, rS, 0x1fff
	nop                              /* (the late handlers' entries here are as long as a TOC) */
	TOC c8a_leave, c8h_leave
c8a_slow4:
	addiu ip, ip, 4
c8a_slow:
	lui   t0, %hi(c8h_slow)
	addiu t0, t0, %lo(c8h_slow)
c8a_call:
	lw    a0, C8A_F(sp)
	mtc1  rA, hA
	mtc1  rX, hX
	mtc1  rY, hY
	mtc1  rS, hS
	mtc1  nz, hNZ
	mtc1  cy, hC
	sd    left, 0(a0)
	sw    ip, 8(a0)
	sw    seg, 12(a0)
	sw    lxp, 16(a0)
	sw    n4, 20(a0)
	sw    cx, 24(a0)
	jalr  t0
	 sw   wrote, 28(a0)
c8a_in:                                /* v0: 0 into the run at ip; 1 on at ip; 2 done */
	lw    a0, C8A_F(sp)
	li    t0, 2
	beq   nh, t0, c8a_out
	 lui  pages, %hi(g_cpu_fast_read_page)
	mfc1  rA, hA
	mfc1  rX, hX
	mfc1  rY, hY
	mfc1  rS, hS
	mfc1  rD, hD
	mfc1  nz, hNZ
	mfc1  cy, hC
	ld    left, 0(a0)
	lw    ip, 8(a0)
	lw    seg, 12(a0)
	lw    lxp, 16(a0)
	lw    n4, 20(a0)
	lw    cx, 24(a0)
	move  wrote, zero
	bnez  nh, 1f
	 addiu pages, pages, %lo(g_cpu_fast_read_page)
	lui   t0, KEYS_HI                /* the run's clocks: behind a second word, with its key (C8_KEY2) */
	addu  t0, t0, ip
	lw    t1, KEYS_LO - 4(t0)
	lui   t2, 0xffff
	sltu  t2, t2, t1
	bnezl t2, c8a_enter1
	 andi t0, t1, 0xffff
	lui   t2, CLKS_HI - KEYS_HI
	addu  t0, t0, t2
	b     c8a_enter1
	 lw   t0, CLKS_LO(t0)
1:	LDNH
	NX    nop
c8a_out:
	ld    $16, 48(sp)
	ld    $17, 56(sp)
	ld    $18, 64(sp)
	ld    $19, 72(sp)
	ld    $20, 80(sp)
	ld    $21, 88(sp)
	ld    $22, 96(sp)
	ld    $23, 104(sp)
	ld    $30, 112(sp)
	ld    ra, 120(sp)
	jr    ra
	 addiu sp, sp, C8A_FRAME

/* void c8a_run(C8Frame *f): from f's state to where c8h_* says it is done */
	.globl c8a_run
	.ent  c8a_run
c8a_run:
	addiu sp, sp, -C8A_FRAME
	sd    ra, 120(sp)
	sd    $30, 112(sp)
	sd    $23, 104(sp)
	sd    $22, 96(sp)
	sd    $21, 88(sp)
	sd    $20, 80(sp)
	sd    $19, 72(sp)
	sd    $18, 64(sp)
	sd    $17, 56(sp)
	sd    $16, 48(sp)
	sw    a0, C8A_F(sp)
	lw    t0, 32(a0)
	sw    t0, C8A_LIMIT(sp)
	lui   hb, %hi(c8a_base)
	addiu hb, hb, %lo(c8a_base)
	lui   ram, %hi(g_ram)
	addiu ram, ram, %lo(g_ram)
	b     c8a_in
	 move nh, zero
	.end  c8a_run

/* a2: a 24-bit address << 8. a0: its host address, or c8a_gen1. Fast ROM
 * takes 2 clocks less a byte than the entry's price. */
.macro ANYF W
c8a_any\W:
	srl   a2, a2, 8
	srl   t0, a2, 13
	sll   t0, t0, 2
	addu  t0, t0, pages
	lw    t0, 0(t0)
	andi  a0, a2, 0x1fff
	beqz  t0, c8a_gen1
	 srl  t2, a2, 23
.if \W == 2
	xori  t3, a0, 0x1fff
	beqz  t3, c8a_gen1
.endif
	 addu a0, a0, t0
	beqz  t2, 1f
	 srl  t2, a2, 22
	andi  t2, t2, 1
	srl   t3, a2, 15
	or    t2, t2, t3
	andi  t2, t2, 1
	beqz  t2, 1f
	 lui  t2, %hi(s_c8_memsel)
	lbu   t2, %lo(s_c8_memsel)(t2)
	bnezl t2, 1f
	 daddiu left, left, 2 * \W
1:	jr    ra
	 nop
.endm
	ANYF 1
	ANYF 2
/* the same for a store: WRAM, or c8a_gen1 */
c8a_anyw2:
	srl   t2, a2, 8
	andi  t2, t2, 0x1fff
	xori  t2, t2, 0x1fff
	beqz  t2, c8a_gen1
c8a_anyw1:
	 srl  a2, a2, 8
	srl   t0, a2, 17
	li    t1, 0x3f
	beq   t0, t1, 1f                 /* $7E, $7F */
	 srl  t0, a2, 22
	andi  t0, t0, 1
	andi  t1, a2, 0xe000
	or    t0, t0, t1
	bnez  t0, c8a_gen1
	 andi a0, a2, 0x1fff
	jr    ra
	 addu a0, a0, ram
1:	sll   a0, a2, 15
	srl   a0, a0, 15
	jr    ra
	 addu a0, a0, ram

/* ---- every form not in the hot part ---- */
	.section .text.compact.forms, "ax", @progbits
	.set noreorder
.macro R2 op, forms:vararg
	.irp m, \forms
	OPR \op, 8, \m
	OPR \op, 16, \m
	.endr
.endm
.macro W2 op, forms:vararg
	.irp m, \forms
	OPW \op, 8, \m
	OPW \op, 16, \m
	.endr
.endm
	.irp op, LDA, CMP, ADC, SBC, AND, ORA, EOR
	OPI  \op, 8
	OPI  \op, 16
	R2 \op, S, D, XLX, XLY, XHX, XHY, XRX, XRY, XLXC, XLYC, XHXC, XHYC, XRXC, XRYC, IDY, IDYC, ILY, IDL, IDP, AX, AY
	.endr
	.irp op, BIT, LDX, LDY, CPX, CPY
	OPI  \op, 8
	OPI  \op, 16
	R2 \op, S, D
	.endr
	R2 LDX, XLY, XHY, XRY, XLYC, XHYC, XRYC, AY
	R2 LDY, XLX, XHX, XRX, XLXC, XHXC, XRXC, AX
	W2 STA, S, D, XLX, XLY, XHX, XHY, IDY, ILY, IDL, IDP
	W2 STX, S, D, XLY
	W2 STY, S, D, XLX
	W2 STZ, S, D, XLX, XHX
	.irp op, INC, DEC, ASL, LSR, ROL, ROR
	.irp m, S, D, XLX, XHX
	OPM  \op, 8, \m
	OPM  \op, 16, \m
	.endr
	.endr
	.section .text.compact.tail, "ax", @progbits   /* (compact_order.ld has its place) */
	.irp w, 8, 16
	STEPR INX, \w, rX, 1
	STEPR INY, \w, rY, 1
	STEPR DEX, \w, rX, -1
	STEPR DEY, \w, rY, -1
	MOVR TAX, \w, rX, rA
	MOVR TAY, \w, rY, rA
	MOVR TXY, \w, rY, rX
	MOVR TYX, \w, rX, rY
	MOVR TSX, \w, rX, rS
	TOA TXA, \w, rX, 0
	TOA TYA, \w, rY, 0
	TOA INCA, \w, rA, 1
	TOA DECA, \w, rA, -1
	SHA ASL, \w
	SHA LSR, \w
	SHA ROL, \w
	SHA ROR, \w
	PUSHR PHA, \w, rA
	PUSHR PHX, \w, rX
	PUSHR PHY, \w, rY
	PULLR PLA, \w, rA
	PULLR PLX, \w, rX
	PULLR PLY, \w, rY
	.endr
	.irp i, XBA, TXS, TCS, TSC, TDC, NOP, CLC, SEC, CLV, CLI, SEI, SEP, REP, PHK, PHD, PHP
	OPO  \i
	.endr
	.irp n, 0, 1, 2, 3, 4, 5, 6, 7
	OPB  \n, f
	OPB  \n, b
	.endr
	ROW CH_JSRX, -1, 0, c8a_jsrx   /* (here, so that the handlers above keep their places) */
c8a_jsrx:
	addiu t1, rS, -2
	b     h_jsrx
	 sltiu t1, t1, 0x1ffe
	ROW CH_PORTW, -1, 0, c8a_portw
	TOC c8a_portw, c8h_portw
	ROW CH_PLP, -1, 0, c8a_plp
c8a_plp:
	b     h_plp
	 sltiu t1, rS, 0x1fff
	nop
	ROW CH_JMPI, -1, 0, c8a_jmpi
	TOC c8a_jmpi, c8h_jmpi
	ROW CH_REGX, -1, 0, c8a_regx
	TOC c8a_regx, c8h_regx
	ROW CH_REGR, -1, 0, c8a_regr
	TOC c8a_regr, c8h_regr
	ROW CH_REGW, -1, 0, c8a_regw
	TOC c8a_regw, c8h_regw
/* 16-bit stores to a host address as the host has them (c8_regs: a DMA
 * channel's registers), in the table's place for a store's "immediate" */
.macro OPSH op, r
	ROW CO_\op, 0, CM_IMM, \op\()16_IMM
\op\()16_IMM:
	b     c8a_sh
	 move a1, \r
.endm
	OPSH STA, rA
	OPSH STX, rX
	OPSH STY, rY
	OPSH STZ, zero
c8a_sh:
	.set W, 8
	lw    a0, 0(ip)
	LDNH
	addiu wrote, wrote, 2
	NX    sh a1, 0(a0)
	.set W, 4
/* The forms with a second word, and BIT, TSB and TRB, after the rest, which keep their places. */
	.section .text.compact.forms2, "ax", @progbits
	.irp op, LDA, CMP, ADC, SBC, AND, ORA, EOR
	R2 \op, SL, LX
	.endr
	.irp op, BIT, LDX, LDY, CPX, CPY
	R2 \op, SL
	.endr
	R2 BIT, XLX, XHX, XRX, XLXC, XHXC, XRXC, AX
	W2 STA, SL, LX, LY
	W2 STX, SL
	W2 STY, SL
	W2 STZ, SL, LX
	.irp op, INC, DEC, ASL, LSR, ROL, ROR
	.irp m, SL, LX
	OPM  \op, 8, \m
	OPM  \op, 16, \m
	.endr
	.endr
	.irp m, S, D, SL
	OPT TSB, 8, \m
	OPT TSB, 16, \m
	OPT TRB, 8, \m
	OPT TRB, 16, \m
	.endr
	.section .text.compact.tail, "ax", @progbits
/* ---- late handlers: their bodies lie in the late section, so that the block
 * above keeps its size; the two or three instructions in it go there ---- */
	.pushsection .text.compact.late, "ax", @progbits
.macro TOCL l_, f
\l_:
	lui   t0, %hi(\f)
	b     c8a_call
	 addiu t0, t0, %lo(\f)
.endm
	TOCL c8a_jsrx_c, c8h_jsrx
	TOCL c8a_plb_c, c8h_plb
	TOCL c8a_plp_c, c8h_plp
/* JSR (a,X): the table on one page of plain memory, the stack in the first
 * 8 KB and the target in the return table; else c8h_jsrx, which has changed
 * nothing yet. */
h_jsrx:                                /* t1: S is from 2 to $1FFF */
	beqz  t1, c8a_jsrx_c
	 lui  a1, KEYS_HI
	addu  a1, a1, ip
	lw    a1, KEYS_LO - 4(a1)                 /* its address, and the context */
	lhu   a0, K(ip)
	addu  a0, a0, rX
	andi  a0, a0, 0xffff
	sll   a2, a1, 8
	srl   a2, a2, 24
	sll   a2, a2, 16                 /* the bank */
	or    a0, a0, a2                 /* the table's entry */
	srl   t2, a0, 13
	sll   t2, t2, 2
	addu  t2, t2, pages
	lw    t2, 0(t2)
	andi  t1, a0, 0x1fff
	beqz  t2, c8a_jsrx_c
	 xori t3, t1, 0x1fff
	beqz  t3, c8a_jsrx_c             /* (its second byte on another page) */
	 addu t2, t2, t1
	lbu   t1, 1(t2)
	lbu   t3, 0(t2)
	sll   t1, t1, 8
	or    t3, t3, t1
	or    t3, t3, a2
	or    t3, t3, cx                 /* the target's key (in the table: it is ROM's, and has a list) */
	srl   t1, t3, 8
	xor   t1, t1, t3
	andi  t1, t1, 0x3ff              /* (kC8Ret) */
	sll   t1, t1, 3
	lui   t2, %hi(s_c8_ret)
	addu  t2, t2, t1
	lw    t1, %lo(s_c8_ret)(t2)
	bne   t1, t3, c8a_jsrx_c
	 subu t0, ip, seg
	addu  t0, n4, t0
	srl   t1, t0, 16                 /* (4 kC8Run words: c8h_jsrx's to leave) */
	bnez  t1, c8a_jsrx_c
	 lw   t3, %lo(s_c8_ret + 4)(t2)
	move  n4, t0
	srl   t1, a0, 23
	beqz  t1, 1f
	 daddiu left, left, -16          /* the table's two bytes, 8 clocks each */
	srl   t1, a0, 22
	srl   t2, a0, 15
	or    t1, t1, t2
	andi  t1, t1, 1
	beqz  t1, 1f
	 lui  t1, %hi(s_c8_memsel)
	lbu   t1, %lo(s_c8_memsel)(t1)
	bnezl t1, 1f
	 daddiu left, left, 4            /* (6 in fast ROM) */
1:	addiu a1, a1, 2                  /* the return address less 1 */
	srl   t1, a1, 8
	addu  t2, rS, ram
	sb    t1, 0(t2)
	sb    a1, -1(t2)
	addiu rS, rS, -2
	addiu wrote, wrote, 2
	b     c8a_num
	 andi t0, t3, 0xffff
/* PLB and PLP change the context, and nothing else of it than DB, or than m
 * and x: with the same value as last time the run goes on in the same place,
 * which their entry keeps (k: 0 until c8h_plb, c8h_plp have looked it up).
 * a0: that place's context, t2: its s_c8_ctx. */
.macro MEMO fail
	beqz  t1, \fail                  /* (t1: S is below $1FFF) */
	 lh   t3, K(ip)
	beqz  t3, \fail
	 sll  t3, t3, 2
	addu  t3, t3, ip
	lui   a0, KEYS_HI
	addu  a0, a0, t3
	lbu   a0, KEYS_LO(a0)
	addu  t1, rS, ram
	lbu   a1, 1(t1)
	sll   t2, a0, 1
	addu  t2, t2, a0
	lui   t1, %hi(s_c8_ctx)
	addiu t1, t1, %lo(s_c8_ctx)
	addu  t2, t2, t1
.endm
.macro MEMO_GO
	subu  t1, ip, seg
	addu  n4, n4, t1
	addiu rS, rS, 1
	sll   cx, a0, 24
	addiu lxp, ip, -4
	lhu   t0, 0(ip)
	b     c8a_enter
	 move ip, t3
.endm
h_plb:
	MEMO  c8a_plb_c
	lbu   t1, 2(t2)                  /* (db) */
	bne   t1, a1, c8a_plb_c
	 nop
	mtc1  a1, hDB
	sll   nz, a1, 8
	MEMO_GO
h_plp:
	MEMO  c8a_plp_c
	lbu   t1, 0(t2)                  /* (mx) */
	srl   t0, a1, 4
	andi  t0, t0, 3
	bne   t0, t1, c8a_plp_c
	 andi t1, a1, 8                  /* (D set: a step's) */
	bnez  t1, c8a_plp_c
	 andi t1, a1, 0x34
	mtc1  t1, hMXID
	andi  cy, a1, 1
	srl   t1, a1, 6
	andi  t1, t1, 1
	mtc1  t1, fV
	andi  nz, a1, 0x80
	sll   nz, nz, 9
	srl   t1, a1, 1
	xori  t1, t1, 1
	andi  t1, t1, 1
	or    nz, nz, t1
	andi  t1, a1, 0x10
	beqz  t1, 1f
	 nop
	andi  rX, rX, 0xff
	andi  rY, rY, 0xff
1:	MEMO_GO
	.popsection
	.balign 4
	.pushsection .rodata.c8tab, "a", @progbits   /* (the table's end) */
	.2byte -1, 0, 0, 0
	.4byte 0
	.popsection
