/* The sound driver's interpreter, the common instructions (spc_int.c says
 * what it is and has every instruction in C, spci_step).
 *
 * A handler is entered with ip past the opcode. It finds out whether its
 * case is plain before it changes anything; if not it goes to `gen`, which
 * runs the instruction in C. Stores end in `sttail`, whose own slow path is
 * a call (spci_store), as a read's is (ioread, ldslow: spci_load); so an
 * access to a register does not leave the assembly. The end, the main loop's wait, is looked for where a
 * branch or a jump lands, and in `gen`. (Come to from the instruction before
 * it, a wait in assembly is run like any other: its turn, or the pass its
 * count starts, is then part of this one.) Order in this file is order in memory. */
	.set noreorder
	.set noat
#define ip   $16   /* s0: host address of the next byte of the driver's code */
#define rA   $17
#define rX   $18
#define rY   $19
#define nz   $20   /* Z: the low byte is 0; N: bit 7, or bit 15 where Z is set too */
#define cy   $21   /* 0 or 1 */
#define left $22   /* g_spc_hle_left */
#define hb   $23   /* the handlers: a line each */
#define ram  $30
/* (the rest are lost in a C call: RELOAD) */
#define chg  $11   /* t3: what stores changed, for g_spc_hle_changed */
#define wt   $12   /* t4: the wait's host address */
#define vmap $13   /* t5: g_spci_vars */
#define wsyn $14   /* t6: dspWatchSync */
#define dp   $24   /* t8: ram + the direct page */
#define rS   $25   /* t9: SP */
#define op   $2    /* v0 */
#define v1   $3
#define a0   $4
#define a1   $5
#define a2   $6
#define a3   $7
#define t0   $8
#define t1   $9
#define t2   $10
#define at   $1
#define ra   $31
#define sp   $29
#define zero $0
#define R_A 0
#define R_X 1
#define R_Y 2
#define R_SP 3
#define R_C 4
#define R_Z 5
#define R_N 6
#define R_V 7
#define FRAME 160
#define IO_MIN 0                  /* (g_spci_io: spc_int.c) */
#define IO_VAL 4
#define IO_SEEN 8
#define IO_ADR 12
#define IO_REGS 16
#define IO_FE 20
#define F_WT 40
#define F_CHG 44
#define F_CYC 48
#define F_WS 52
#define F_RA 128
#define F_OP 136
#define F_V1 140
#define F_A0 144
#define F_IO 148
#define F_LO 152

	.section .text.spci, "ax", @progbits
	.balign 32
	.globl spci_base
spci_base:
/* An opcode's handler starts at base + 32 * opcode: a line of the
 * instruction cache each, eight instructions (a subsection each, so that
 * they can be written in any order; the end of this file fills them up, and
 * the assembler refuses one that is too long). What does not fit goes on
 * (MORE) after them, and so do the parts that are shared (SHARED). */
.macro H op_
	.subsection \op_
h_\op_:
.endm
.macro SHARED
	.subsection 512
.endm
.macro MORE x_:vararg             /* x_: the instruction the branch there takes along */
	b     90f
	 \x_
	SHARED
90:
.endm
	SHARED

/* the opcode n bytes past this one's operands' start */
.macro FETCH n
	lbu   op, (\n - 1)(ip)
.endm
/* on to it: n bytes, c cycles */
.macro GO n, c, last:vararg
	sll   op, op, 5
	addiu ip, ip, \n
	addu  op, op, hb
	addiu left, left, -\c
	jr    op
	 \last
.endm
/* the same shared by all that end so (id_ names `last`), eight instructions
 * being too few: x_ is done on the way there */
.macro GOTO n, c, id_, x_:vararg
	b     go_\n\()_\c\()_\id_
	 \x_
	.ifndef go_\n\()_\c\()_\id_
	.subsection 513
	.balign 32
go_\n\()_\c\()_\id_:
	GO    \n, \c, END_\id_
	.endif
.endm
.macro END_A
	move  nz, rA
.endm
.macro END_X
	move  nz, rX
.endm
.macro END_Y
	move  nz, rY
.endm
.macro END_S
	andi  rS, rS, 0xff
.endm
/* CMP: the register in r_, the byte in v1 */
.macro CMPTO n, c, r_
	b     cmp_\n\()_\c
	 subu nz, \r_, v1
	.ifndef cmp_\n\()_\c
	.subsection 513
	.balign 32
cmp_\n\()_\c:
	srl   cy, nz, 31
	xori  cy, cy, 1
	GO    \n, \c, andi nz, nz, 0xff
	.endif
.endm

/* ---- the shared parts ---- */
/* a store: a0 the host address (not an I/O register), a1 the byte, a2 the
 * instruction's cycles; ip at the next instruction (sttail1: a byte before
 * it). tost1, to the direct page: a0 the offset, at that less $F0. */
	.balign 32
tost1:	bltz  at, sttail1
	 addu a0, a0, dp
	b     stio1
	 xori at, at, 2
sttail1:
	addiu ip, ip, 1
sttail:
	lui   at, %hi(g_apu_vars_plain)
	lbu   at, %lo(g_apu_vars_plain)(at)
	subu  t2, a0, ram
	srl   t0, t2, 3
	addiu at, at, -1
	bnez  at, stslow
	 addu t0, t0, vmap
	blez  left, stslow
	 lbu  t0, 0(t0)
	andi  t1, t2, 7
	srlv  t0, t0, t1
	andi  t0, t0, 1
#if SNESRECOMP_SPC_PLAIN == 2     /* (each such store is checked: spc_hle_var_store) */
	move  t0, zero
#endif
	beqz  t0, stslow
	 lbu  t1, 0(a0)
	sb    a1, 0(a0)
	xor   t1, t1, a1
	or    chg, chg, t1
stnext:
	subu  left, left, a2
	lbu   op, 0(ip)
next1:
	sll   op, op, 5
	addu  op, op, hb
	jr    op
	 addiu ip, ip, 1
/* a branch taken: a0 its displacement, ip at the next instruction, cycles
 * off (taken2: but for the two that taking it costs; bra: ip at the
 * displacement, all of its four cycles to take off) */
	.balign 32
bra:	lb    a0, 0(ip)
	addiu ip, ip, 1
	addiu left, left, -2
taken2:	addiu left, left, -2
taken:
	slti  at, left, -32000      /* (kSpciFar) */
	bnez  at, far
	 addu ip, ip, a0
	bne   ip, wt, next1
	 lbu  op, 0(ip)
	b     done
	 nop

/* a0: a 16-bit address, read into v1, a0 to its host address; the I/O
 * registers, a page the echo is near and page $FF (the boot ROM) by a call */
rd_ab:                            /* (v1: the index) */
	lbu   a0, 1(ip)
	lbu   a1, 0(ip)
	sll   a0, a0, 8
	addu  a1, a1, v1
	addu  a0, a0, a1
rd_a0:
	andi  a0, a0, 0xffff
	srl   a1, a0, 8
	addiu at, a1, -1
	sltiu at, at, 0xfe
	beqz  at, 1f
	 srl  v1, a1, 3
2:	addu  v1, v1, wsyn
	lbu   v1, 0(v1)
	andi  a1, a1, 7
	srlv  v1, v1, a1
	andi  v1, v1, 1
	bnez  v1, ldslow
	 addu a0, a0, ram
	jr    ra
	 lbu  v1, 0(a0)
1:	sltiu at, a0, 0xf0
	bnez  at, 2b
	 nop
	b     ldslow
	 addu a0, a0, ram

/* ---- operands ---- */
.macro DPIO                       /* a0: a direct page offset; to its host address */
	sltiu at, a0, 0xf0
	beqz  at, gen
	 addu a0, a0, dp
.endm
.macro DPR                        /* the same to read once: a register's value is put where a0 then points */
	addiu at, a0, -0xf0
	bgezal at, ioread
	 addu a0, a0, dp
.endm
.macro EA_D                       /* d */
	lbu   a0, 0(ip)
	FETCH 2
	DPR
.endm
.macro EA_DR r                    /* d+X, d+Y (goes on in SHARED) */
	lbu   a0, 0(ip)
	FETCH 2
	addu  a0, a0, \r
	andi  a0, a0, 0xff
	MORE  addiu at, a0, -0xf0
	bgezal at, ioread
	 addu a0, a0, dp
.endm

/* ---- moves: to a register ---- */
H 0xe4
	EA_D
	GOTO  2, 3, A, lbu rA, 0(a0)
H 0xf4
	EA_DR rX
	lbu   rA, 0(a0)
	GO    2, 4, move nz, rA
H 0xf5
	jal   rd_ab
	 move v1, rX
	FETCH 3
	GOTO  3, 5, A, move rA, v1
H 0xf6
	jal   rd_ab
	 move v1, rY
	FETCH 3
	GOTO  3, 5, A, move rA, v1
H 0xe5
	jal   rd_ab
	 move v1, zero
	FETCH 3
	GOTO  3, 4, A, move rA, v1
H 0xe6
	FETCH 1
	move  a0, rX
	DPR
	GOTO  1, 3, A, lbu rA, 0(a0)
.macro IDY                        /* [d]+Y: v1 */
	lbu   a0, 0(ip)
	sltiu at, a0, 0xef
	beqz  at, gen
	 addu a0, a0, dp
	lbu   a1, 1(a0)
	lbu   a0, 0(a0)
	MORE  sll a1, a1, 8
	or    a0, a0, a1
.endm
H 0xf7
	IDY
ldind:	jal   rd_a0
	 addu a0, a0, rY
	move  rA, v1
	FETCH 2
	GO    2, 6, move nz, v1
H 0xe7                            /* MOV A,[d+X] */
	lbu   a0, 0(ip)
	addu  a0, a0, rX
	andi  a0, a0, 0xff
	sltiu at, a0, 0xef
	beqz  at, gen
	 addu a0, a0, dp
	MORE  lbu a1, 1(a0)
	lbu   a0, 0(a0)
	sll   a1, a1, 8
	or    a0, a0, a1
	b     ldind
	 subu a0, a0, rY
H 0xe8
	FETCH 2
	lbu   rA, 0(ip)
	GO    2, 2, move nz, rA
H 0xeb
	EA_D
	GOTO  2, 3, Y, lbu rY, 0(a0)
H 0xf8
	EA_D
	GOTO  2, 3, X, lbu rX, 0(a0)
H 0xfb
	EA_DR rX
	lbu   rY, 0(a0)
	GO    2, 4, move nz, rY
H 0xec
	jal   rd_ab
	 move v1, zero
	FETCH 3
	GOTO  3, 4, Y, move rY, v1
H 0xe9
	jal   rd_ab
	 move v1, zero
	FETCH 3
	GOTO  3, 4, X, move rX, v1
H 0xf9
	EA_DR rY
	lbu   rX, 0(a0)
	GO    2, 4, move nz, rX
H 0x8d
	FETCH 2
	lbu   rY, 0(ip)
	GO    2, 2, move nz, rY
H 0xcd
	FETCH 2
	lbu   rX, 0(ip)
	GO    2, 2, move nz, rX
.macro MOVR op_, d_, s_
H \op_
	FETCH 1
	move  \d_, \s_
	GO    1, 2, move nz, \s_
.endm
	MOVR 0x5d, rX, rA
	MOVR 0x7d, rA, rX
	MOVR 0xdd, rA, rY
	MOVR 0xfd, rY, rA
	MOVR 0x9d, rX, rS
H 0xbd
	FETCH 1
	GO    1, 2, move rS, rX

/* ---- moves: to memory ---- */
.macro STD op_, r_, c_            /* d */
H \op_
	lbu   a0, 0(ip)
	li    a2, \c_
	addiu at, a0, -0xf0
	move  a1, \r_
	bltz  at, sttail1
	 addu a0, a0, dp
	b     stio1
	 xori at, at, 2
.endm
.macro STDR op_, i_, r_, c_       /* d+X */
H \op_
	lbu   a0, 0(ip)
	li    a2, \c_
	addu  a0, a0, \i_
	andi  a0, a0, 0xff
	move  a1, \r_
	b     tost1
	 addiu at, a0, -0xf0
.endm
	STD  0xc4, rA, 4
	STD  0xcb, rY, 4
	STD  0xd8, rX, 4
	STDR 0xd4, rX, rA, 5
	STDR 0xdb, rX, rY, 5
	STDR 0xd9, rY, rX, 5
.macro STA op_, i_, r_, c_        /* !a, !a+X, !a+Y */
H \op_
	li    a2, \c_
	move  a1, \r_
	b     stabs
	 move v1, \i_
.endm
	STA  0xc5, zero, rA, 5
	STA  0xd5, rX, rA, 6
	STA  0xd6, rY, rA, 6
	STA  0xcc, zero, rY, 5
	STA  0xc9, zero, rX, 5
	SHARED
	.balign 32
stabs:
	lbu   a0, 0(ip)
	lbu   t0, 1(ip)
	addiu ip, ip, 2
	sll   t0, t0, 8
	or    a0, a0, t0
	addu  a0, a0, v1
stab2:	andi  a0, a0, 0xffff
	addiu at, a0, -0xf0
	sltiu at, at, 0x10
	beqz  at, sttail
	 addu a0, a0, ram
	b     stslow
	 nop
H 0xd7                            /* MOV [d]+Y,A */
	IDY
	addu  a0, a0, rY
	addiu ip, ip, 1
	move  a1, rA
	b     stab2
	 li   a2, 7
H 0x8f                            /* MOV d,#i */
	lbu   a0, 1(ip)
	lbu   a1, 0(ip)
	li    a2, 5
	addiu ip, ip, 1
	b     tost1
	 addiu at, a0, -0xf0
H 0xfa                            /* MOV d,d (its destination is not read) */
	lbu   a0, 0(ip)
	DPR
	lbu   a1, 0(a0)
	MORE  lbu a0, 1(ip)
	li    a2, 5
	addiu ip, ip, 2
tost0:	addiu at, a0, -0xf0
	bltz  at, sttail
	 addu a0, a0, dp
	b     stslow0
	 nop
H 0xaf                            /* MOV (X)+,A */
	move  a0, rX
	addiu rX, rX, 1
	andi  rX, rX, 0xff
	move  a1, rA
	b     tost0
	 li   a2, 4

/* ---- the accumulator's operations ---- */
/* ADC (V stays in memory): v1 the byte, op fetched and shifted; SBC the
 * same with the byte turned round, an instruction before */
.macro ADCTO how_, n, c
	b     \how_\()_\n\()_\c
	 sll  op, op, 5
	.ifndef adc_\n\()_\c
	.subsection 513
	.balign 32
sbc_\n\()_\c:
	xori  v1, v1, 0xff
adc_\n\()_\c:
	addu  a1, rA, v1
	addu  a1, a1, cy
	xor   a2, rA, a1
	xor   a3, v1, a1
	and   a2, a2, a3
	srl   a2, a2, 7
	andi  a2, a2, 1
	lui   at, %hi(g_spc_hle_regs + R_V)
	sb    a2, %lo(g_spc_hle_regs + R_V)(at)
	srl   cy, a1, 8
	andi  rA, a1, 0xff
	addu  op, op, hb
	addiu ip, ip, \n
	addiu left, left, -\c
	jr    op
	 move nz, rA
	.endif
.endm
.macro ADDS name_, imm_, d_, dx_
H \imm_
	lbu   v1, 0(ip)
	FETCH 2
	ADCTO \name_, 2, 2
H \d_
	EA_D
	lbu   v1, 0(a0)
	ADCTO \name_, 2, 3
H \dx_
	EA_DR rX
	lbu   v1, 0(a0)
	ADCTO \name_, 2, 4
.endm
	ADDS adc, 0x88, 0x84, 0x94
	ADDS sbc, 0xa8, 0xa4, 0xb4
.macro ADDA name_, op_, how_, c_
H \op_
	jal   rd_ab
	 move v1, \how_
	FETCH 3
	ADCTO \name_, 3, \c_
.endm
	ADDA adc, 0x95, rX, 5
	ADDA adc, 0x96, rY, 5
	ADDA sbc, 0xb5, rX, 5
	ADDA sbc, 0xb6, rY, 5
	ADDA adc, 0x85, zero, 4
	ADDA sbc, 0xa5, zero, 4
.macro ADDI name_, op_
H \op_
	IDY
	jal   rd_a0
	 addu a0, a0, rY
	FETCH 2
	ADCTO \name_, 2, 6
.endm
	ADDI adc, 0x97
	ADDI sbc, 0xb7
.macro LOGIC ins_, imm_, d_, dx_
H \imm_
	lbu   v1, 0(ip)
	FETCH 2
	GOTO  2, 2, A, \ins_ rA, rA, v1
H \d_
	EA_D
	lbu   v1, 0(a0)
	GOTO  2, 3, A, \ins_ rA, rA, v1
H \dx_
	EA_DR rX
	lbu   v1, 0(a0)
	GOTO  2, 4, A, \ins_ rA, rA, v1
.endm
	LOGIC or,  0x08, 0x04, 0x14
	LOGIC and, 0x28, 0x24, 0x34
	LOGIC xor, 0x48, 0x44, 0x54
.macro LOGICA ins_, abs_, abx_, aby_, idy_
H \abs_
	jal   rd_ab
	 move v1, zero
	FETCH 3
	GOTO  3, 4, A, \ins_ rA, rA, v1
H \abx_
	jal   rd_ab
	 move v1, rX
	FETCH 3
	GOTO  3, 5, A, \ins_ rA, rA, v1
H \aby_
	jal   rd_ab
	 move v1, rY
	FETCH 3
	GOTO  3, 5, A, \ins_ rA, rA, v1
H \idy_
	IDY
	jal   rd_a0
	 addu a0, a0, rY
	FETCH 2
	GOTO  2, 6, A, \ins_ rA, rA, v1
.endm
	LOGICA or,  0x05, 0x15, 0x16, 0x17
	LOGICA and, 0x25, 0x35, 0x36, 0x37
	LOGICA xor, 0x45, 0x55, 0x56, 0x57
/* the same in memory, d,d and d,#i: a1 the destination's byte, v1 the other */
.macro MEMMEM op_, imm_, f_
H \op_
	lbu   a0, 0(ip)
	DPIO
	lbu   v1, 0(a0)
	MORE  lbu a0, 1(ip)
	DPIO
	lbu   a1, 0(a0)
	li    a2, 6
	\f_
H \imm_
	lbu   a0, 1(ip)
	DPIO
	lbu   a1, 0(a0)
	lbu   v1, 0(ip)
	MORE  li a2, 5
	\f_
.endm
.macro M_or
	or    a1, a1, v1
	addiu ip, ip, 1
	b     sttail1
	 move nz, a1
.endm
.macro M_and
	and   a1, a1, v1
	addiu ip, ip, 1
	b     sttail1
	 move nz, a1
.endm
.macro M_xor
	xor   a1, a1, v1
	addiu ip, ip, 1
	b     sttail1
	 move nz, a1
.endm
.macro M_adc
	b     adcmem
	 addiu ip, ip, 1
.endm
.macro M_sbc
	xori  v1, v1, 0xff
	b     adcmem
	 addiu ip, ip, 1
.endm
	MEMMEM 0x09, 0x18, M_or
	MEMMEM 0x29, 0x38, M_and
	MEMMEM 0x49, 0x58, M_xor
	MEMMEM 0x89, 0x98, M_adc
	MEMMEM 0xa9, 0xb8, M_sbc
	SHARED
	.balign 32
adcmem:	addu  t0, a1, v1
	addu  t0, t0, cy
	xor   t1, a1, t0
	xor   t2, v1, t0
	and   t1, t1, t2
	srl   t1, t1, 7
	andi  t1, t1, 1
	lui   at, %hi(g_spc_hle_regs + R_V)
	sb    t1, %lo(g_spc_hle_regs + R_V)(at)
	srl   cy, t0, 8
	andi  a1, t0, 0xff
	b     sttail1
	 move nz, a1
.macro CMPI op_, r_
H \op_
	lbu   v1, 0(ip)
	FETCH 2
	CMPTO 2, 2, \r_
.endm
	CMPI 0x68, rA
	CMPI 0xc8, rX
	CMPI 0xad, rY
.macro CMPD op_, r_
H \op_
	EA_D
	lbu   v1, 0(a0)
	CMPTO 2, 3, \r_
.endm
	CMPD 0x64, rA
	CMPD 0x3e, rX
	CMPD 0x7e, rY
H 0x74
	EA_DR rX
	lbu   v1, 0(a0)
	CMPTO 2, 4, rA
.macro CMPA op_, how_, c_, r_
H \op_
	jal   rd_ab
	 move v1, \how_
	FETCH 3
	CMPTO 3, \c_, \r_
.endm
	CMPA 0x65, zero, 4, rA
	CMPA 0x75, rX, 5, rA
	CMPA 0x76, rY, 5, rA
	CMPA 0x5e, zero, 4, rY
	CMPA 0x1e, zero, 4, rX
H 0x78                            /* CMP d,#i */
	lbu   a0, 1(ip)
	DPR
	lbu   v1, 0(ip)
	MORE  lbu a0, 0(a0)
	FETCH 3
	CMPTO 3, 5, a0
H 0x69                            /* CMP d,d */
	lbu   a0, 0(ip)
	DPR
	lbu   v1, 0(a0)
	MORE  lbu a0, 1(ip)
	DPR
	lbu   a0, 0(a0)
	FETCH 3
	CMPTO 3, 6, a0

/* ---- C ---- */
	.subsection 514
.macro RELOAD                     /* what a C call loses and the interpreter only reads */
	lw    wsyn, F_WS(sp)
	lw    wt, F_WT(sp)
	lui   vmap, %hi(g_spci_vars)
	addiu vmap, vmap, %lo(g_spci_vars)
	lw    chg, F_CHG(sp)
	lui   at, %hi(g_spci_p)
	lw    dp, %lo(g_spci_p)(at)
	addu  dp, dp, ram
	lui   at, %hi(g_spc_hle_left)
	lw    left, %lo(g_spc_hle_left)(at)
.endm
.macro PUTL                       /* what the host looks at, and what it may lose */
	lui   at, %hi(g_spc_hle_left)
	sw    left, %lo(g_spc_hle_left)(at)
	sw    chg, F_CHG(sp)
	lui   at, %hi(g_spc_hle_regs + R_SP)
	sb    rS, %lo(g_spc_hle_regs + R_SP)(at)
.endm
.macro GETL
	RELOAD
	lui   at, %hi(g_spc_hle_regs + R_SP)
	lbu   rS, %lo(g_spc_hle_regs + R_SP)(at)
.endm
/* The registers a driver uses most, as the host has them (spc_hle_io_read,
 * spc_hle_io_write), where nothing but the driver can have a part in it.
 * The direct page is 0 where dp is ram.
 * $F2 written, the variables plain and the mark not reached: only the
 * driver sees it, and the byte of sound RAM under it. at: 0 for $F2. */
stio1:	addiu ip, ip, 1
stio:
#if SNESRECOMP_SPC_PLAIN == 2     /* (each store is checked) */
	b     stslow
	 nop
#endif
	bnez  at, stslow
	 lui  t2, %hi(g_apu_vars_plain)
	lbu   t2, %lo(g_apu_vars_plain)(t2)
	bne   dp, ram, stslow
	 addiu t2, t2, -1
	bnez  t2, stslow
	 lui  t2, %hi(g_spci_io + IO_ADR)
	blez  left, stslow
	 lw   t2, %lo(g_spci_io + IO_ADR)(t2)
	sb    a1, 0(a0)
	li    chg, 1
	b     stnext
	 sb   a1, 0(t2)
stslow0:                          /* (its instruction does not read the place first) */
	b     1f
	 move v1, zero
stslow:
	li    v1, 1
1:	PUTL
	sw    a2, F_CYC(sp)
	move  a2, v1
#if SNESRECOMP_SPC_LEARN              /* (op is still where the store's own handler is) */
	subu  a3, op, hb
	srl   a3, a3, 5
#endif
	jal   spci_store
	 subu a0, a0, ram
stsame:	GETL
	b     stnext
	 lw   a2, F_CYC(sp)
stwslow:
	PUTL
	sw    a3, F_CYC(sp)
	jal   spci_storew
	 subu a0, a0, ram
	b     stsame
	 nop
/* A read that is not plain, of host address a0; op, v1 and a0 itself as
 * they were, except: ldslow gives the byte in v1, ioread its place in a0.
 * (The pass has read the ports for too long: spci_step hands it over. Its
 * instruction starts again there, which only a port's own read can have
 * gone before.) */
ioread:                           /* (at: the register, from $F0) */
	bne   dp, ram, 3f
	 lui  t2, %hi(g_spci_io)
	addiu t2, t2, %lo(g_spci_io)
	addiu t0, at, -4
	sltiu t1, t0, 4
	beqz  t1, 2f
	 lw   t1, IO_MIN(t2)
	/* A port the turn has read, before anything can have changed it. */
	slt   t1, t1, left
	beqz  t1, 1f
	 addu t0, t2, t0
	lbu   t1, IO_SEEN(t0)
	lui   a1, %hi(g_spci_ports)
	beqz  t1, 1f
	 lw   at, %lo(g_spci_ports)(a1)
	blez  at, 1f
	 addiu at, at, -1
	sw    at, %lo(g_spci_ports)(a1)
	jr    ra
	 addiu a0, t0, IO_VAL
	/* $F3: a register of the S-DSP's that only the driver writes. */
2:	addiu t0, t0, 1
	bnez  t0, 1f
	 lw   t0, IO_FE(t2)
	lw    t1, IO_ADR(t2)
	lbu   t0, 0(t0)
	lbu   t1, 0(t1)
	beqz  t0, 1f              /* (the read is to start the front end) */
	 andi t0, t1, 0xe
	xori  t0, t0, 8
	beqz  t0, 1f              /* ENVX, OUTX */
	 andi t1, t1, 0x7f
	xori  t0, t1, 0x7c
	beqz  t0, 1f              /* ENDX */
	 lw   t2, IO_REGS(t2)
	li    chg, 1
	jr    ra
	 addu a0, t2, t1
3:	jr    ra
	 nop
1:	li    t0, 1
ldany:	addiu at, ip, -1          /* the wait's read, come to from the instruction before it (Joe & Mac 2's driver, */
	beq   at, wt, done        /* when a tick is longer than the timer's: it never turns back there) */
	 lui  at, %hi(g_spci_ports)
	lw    at, %lo(g_spci_ports)(at)
	blez  at, gen
	 nop
	PUTL
	sd    ra, F_RA(sp)
	sw    op, F_OP(sp)
	sw    v1, F_V1(sp)
	sw    a0, F_A0(sp)
	sw    t0, F_CYC(sp)
	jal   spci_load
	 subu a0, a0, ram
	sb    op, F_IO(sp)
	GETL
	lw    t0, F_CYC(sp)
	ld    ra, F_RA(sp)
	beqz  t0, 1f
	 lw   op, F_OP(sp)
	lw    v1, F_V1(sp)
	jr    ra
	 addiu a0, sp, F_IO
1:	lw    a0, F_A0(sp)
	jr    ra
	 lbu  v1, F_IO(sp)
ldslow:
	b     ldany
	 li   t0, 0
.macro SAVE
	lui   t0, %hi(g_spc_hle_regs)
	addiu t0, t0, %lo(g_spc_hle_regs)
	sb    rA, R_A(t0)
	sb    rX, R_X(t0)
	sb    rY, R_Y(t0)
	sb    rS, R_SP(t0)
	sb    cy, R_C(t0)
	sb    nz, R_Z(t0)
	srl   at, nz, 8
	or    at, at, nz
	sb    at, R_N(t0)
	lui   at, %hi(g_spc_hle_left)
	sw    left, %lo(g_spc_hle_left)(at)
.endm
far:
	beq   ip, wt, done
	 nop
	SAVE
	sw    chg, F_CHG(sp)
	jal   spci_far
	 subu a0, ip, ram
	b     enter
	 nop
gen:
	addiu a0, ip, -1
	beq   a0, wt, done        /* (the wait, come to from the instruction before it) */
	 nop
gen1:
	SAVE
	sw    chg, F_CHG(sp)
	jal   spci_step
	 subu a0, a0, ram
enter:                            /* v0: where to go on */
	RELOAD
	lui   t0, %hi(g_spc_hle_regs)
	addiu t0, t0, %lo(g_spc_hle_regs)
	lbu   rA, R_A(t0)
	lbu   rX, R_X(t0)
	lbu   rY, R_Y(t0)
	lbu   rS, R_SP(t0)
	lbu   cy, R_C(t0)
	lbu   t1, R_N(t0)
	lbu   at, R_Z(t0)
	sltu  cy, zero, cy
	andi  t1, t1, 0x80
	bnez  at, 1f
	 ori  nz, t1, 1
	sll   nz, t1, 8
1:	ori   at, zero, 0xffc0
	sltu  at, $2, at
	addu  ip, ram, $2
	beqz  at, gen1
	 move a0, ip
	bne   ip, wt, next1
	 lbu  op, 0(ip)
done:
	SAVE
	lui   t0, %hi(g_spc_hle_changed)
	lbu   at, %lo(g_spc_hle_changed)(t0)
	or    at, at, chg
	sb    at, %lo(g_spc_hle_changed)(t0)
	ld    $16, 56(sp)
	ld    $17, 64(sp)
	ld    $18, 72(sp)
	ld    $19, 80(sp)
	ld    $20, 88(sp)
	ld    $21, 96(sp)
	ld    $22, 104(sp)
	ld    $23, 112(sp)
	ld    $30, 120(sp)
	ld    ra, 32(sp)
	jr    ra
	 addiu sp, sp, FRAME

/* void spci_core(uint32_t pc, uint32_t wait, uint8_t *ram, const uint8_t *watch) */
	.globl spci_core
	.type spci_core, @function
spci_core:
	addiu sp, sp, -FRAME
	sd    ra, 32(sp)
	sd    $16, 56(sp)
	sd    $17, 64(sp)
	sd    $18, 72(sp)
	sd    $19, 80(sp)
	sd    $20, 88(sp)
	sd    $21, 96(sp)
	sd    $22, 104(sp)
	sd    $23, 112(sp)
	sd    $30, 120(sp)
	move  ram, a2
	addu  a1, a1, a2
	sw    a1, F_WT(sp)
	sw    a3, F_WS(sp)
	sw    zero, F_CHG(sp)
	lui   hb, %hi(spci_base)
	addiu hb, hb, %lo(spci_base)
	b     enter
	 move $2, a0
	.size spci_core, . - spci_core

/* ---- registers by one, shifts of A ---- */
.macro INCR op_, r_, id_, by_
H \op_
	FETCH 1
	addiu \r_, \r_, \by_
	GOTO  1, 2, \id_, andi \r_, \r_, 0xff
.endm
	INCR 0x1d, rX, X, -1
	INCR 0x3d, rX, X, 1
	INCR 0xdc, rY, Y, -1
	INCR 0xfc, rY, Y, 1
	INCR 0x9c, rA, A, -1
	INCR 0xbc, rA, A, 1
H 0x1c
	FETCH 1
	srl   cy, rA, 7
	sll   rA, rA, 1
	GOTO  1, 2, A, andi rA, rA, 0xff
H 0x3c
	FETCH 1
	sll   rA, rA, 1
	or    rA, rA, cy
	srl   cy, rA, 8
	GOTO  1, 2, A, andi rA, rA, 0xff
H 0x5c
	FETCH 1
	andi  cy, rA, 1
	GOTO  1, 2, A, srl rA, rA, 1
H 0x7c
	FETCH 1
	sll   cy, cy, 8
	or    rA, rA, cy
	andi  cy, rA, 1
	GOTO  1, 2, A, srl rA, rA, 1
H 0x9f
	FETCH 1
	srl   a0, rA, 4
	sll   rA, rA, 4
	or    rA, rA, a0
	GOTO  1, 5, A, andi rA, rA, 0xff

/* ---- memory: shifts, by one, bits ---- */
.macro RMWD op_, c_, f_:vararg    /* d: a1 the byte to its result */
H \op_
	lbu   a0, 0(ip)
	DPIO
	lbu   a1, 0(a0)
	MORE  li a2, \c_
	\f_
	b     sttail1
	 move nz, a1
.endm
.macro F_inc
	addiu a1, a1, 1
	andi  a1, a1, 0xff
.endm
.macro F_dec
	addiu a1, a1, -1
	andi  a1, a1, 0xff
.endm
.macro F_asl
	srl   cy, a1, 7
	sll   a1, a1, 1
	andi  a1, a1, 0xff
.endm
.macro F_rol
	sll   a1, a1, 1
	or    a1, a1, cy
	srl   cy, a1, 8
	andi  a1, a1, 0xff
.endm
.macro F_lsr
	andi  cy, a1, 1
	srl   a1, a1, 1
.endm
.macro F_ror
	sll   cy, cy, 8
	or    a1, a1, cy
	andi  cy, a1, 1
	srl   a1, a1, 1
.endm
	RMWD 0xab, 4, F_inc
	RMWD 0x8b, 4, F_dec
	RMWD 0x0b, 4, F_asl
	RMWD 0x2b, 4, F_rol
	RMWD 0x4b, 4, F_lsr
	RMWD 0x6b, 4, F_ror
.macro RMWX op_, c_, f_:vararg
H \op_
	lbu   a0, 0(ip)
	addu  a0, a0, rX
	andi  a0, a0, 0xff
	DPIO
	MORE  lbu a1, 0(a0)
	li    a2, \c_
	\f_
	b     sttail1
	 move nz, a1
.endm
	RMWX 0xbb, 5, F_inc
	RMWX 0x9b, 5, F_dec
H 0x2c                            /* ROL !a */
	jal   rd_ab
	 move v1, zero
	MORE  move a1, v1
	F_rol
	b     rmwabs
	 move nz, a1
H 0xac
	jal   rd_ab
	 move v1, zero
	addiu a1, v1, 1
	andi  a1, a1, 0xff
	b     rmwabs
	 move nz, a1
H 0x8c
	jal   rd_ab
	 move v1, zero
	addiu a1, v1, -1
	andi  a1, a1, 0xff
	b     rmwabs
	 move nz, a1
	SHARED
rmwabs:	subu  at, a0, ram
	addiu at, at, -0xf0
	sltiu at, at, 0x10
	addiu ip, ip, 2
	beqz  at, sttail
	 li   a2, 5
	b     stslow0
	 nop
/* SET1, CLR1, BBS, BBC, for each bit */
.macro BITS b_, set_, clr_, bbs_, bbc_
H \set_
	lbu   a0, 0(ip)
	DPIO
	lbu   a1, 0(a0)
	li    a2, 4
	b     sttail1
	 ori  a1, a1, 1 << \b_
H \clr_
	lbu   a0, 0(ip)
	DPIO
	lbu   a1, 0(a0)
	li    a2, 4
	b     sttail1
	 andi a1, a1, 0xff ^ (1 << \b_)
H \bbs_
	lbu   a0, 0(ip)
	DPR
	lbu   a1, 0(a0)
	lb    a0, 1(ip)
	b     bb
	 andi a1, a1, 1 << \b_
H \bbc_
	lbu   a0, 0(ip)
	DPR
	lbu   a1, 0(a0)
	lb    a0, 1(ip)
	b     bbn
	 andi a1, a1, 1 << \b_
.endm
	BITS 0, 0x02, 0x12, 0x03, 0x13
	BITS 1, 0x22, 0x32, 0x23, 0x33
	BITS 2, 0x42, 0x52, 0x43, 0x53
	BITS 3, 0x62, 0x72, 0x63, 0x73
	BITS 4, 0x82, 0x92, 0x83, 0x93
	BITS 5, 0xa2, 0xb2, 0xa3, 0xb3
	BITS 6, 0xc2, 0xd2, 0xc3, 0xd3
	BITS 7, 0xe2, 0xf2, 0xe3, 0xf3
	SHARED
	.balign 32
bbn:	sltiu a1, a1, 1
bb:	addiu left, left, -5
	bnez  a1, taken2
	 addiu ip, ip, 2
	b     next1
	 lbu  op, 0(ip)

/* ---- branches ---- */
.macro BR op_, t_, r_             /* taken when \t_ (a branch on zero) of r_ */
	\t_   \r_, bra
	 FETCH 2
	sll   op, op, 5
	addiu ip, ip, 2
	addu  op, op, hb
	jr    op
	 addiu left, left, -2
.endm
H 0xd0
	andi  at, nz, 0xff
	BR    0xd0, bnez, at
H 0xf0
	andi  at, nz, 0xff
	BR    0xf0, beqz, at
H 0x10
	andi  at, nz, 0x8080
	BR    0x10, beqz, at
H 0x30
	andi  at, nz, 0x8080
	BR    0x30, bnez, at
H 0x90
	BR    0x90, beqz, cy
H 0xb0
	BR    0xb0, bnez, cy
.macro VBR
	lui   at, %hi(g_spc_hle_regs + R_V)
	MORE  lbu at, %lo(g_spc_hle_regs + R_V)(at)
.endm
H 0x2f
	b     bra
	 nop
H 0xfe                            /* DBNZ Y,r */
	addiu rY, rY, -1
	lb    a0, 0(ip)
	andi  rY, rY, 0xff
	addiu left, left, -4
	bnez  rY, taken2
	 addiu ip, ip, 1
	b     next1
	 lbu  op, 0(ip)
H 0x2e                            /* CBNE d,r */
	lbu   a0, 0(ip)
	DPR
	lbu   a1, 0(a0)
	lb    a0, 1(ip)
	b     bb
	 xor  a1, a1, rA
H 0xde                            /* CBNE d+X,r */
	lbu   a0, 0(ip)
	addu  a0, a0, rX
	andi  a0, a0, 0xff
	MORE  addiu at, a0, -0xf0
	bgezal at, ioread
	 addu a0, a0, dp
	lbu   a1, 0(a0)
	lb    a0, 1(ip)
	addiu left, left, -1
	b     bb
	 xor  a1, a1, rA

/* ---- jumps, the stack ---- */
.macro HIGH r_                    /* the boot ROM's place: C hands over */
	ori   at, zero, 0xffc0
	sltu  at, \r_, at
	beqz  at, gen
.endm
H 0x5f
	lbu   a0, 0(ip)
	lbu   a1, 1(ip)
	sll   a1, a1, 8
	MORE  or a0, a0, a1
	HIGH  a0
	 addiu a1, left, -3
	move  left, a1
	b     taken
	 move ip, ram
H 0x3f                            /* CALL !a */
	blez  left, gen
	 lbu  a0, 0(ip)
	lbu   a1, 1(ip)
	sll   a1, a1, 8
	MORE  or a0, a0, a1
	HIGH  a0
	 subu a2, ip, ram
	addiu a2, a2, 2
	srl   a3, a2, 8
	addu  t0, ram, rS
	sb    a3, 0x100(t0)
	addiu rS, rS, -1
	andi  rS, rS, 0xff
	addu  t0, ram, rS
	sb    a2, 0x100(t0)
	addiu rS, rS, -1
	andi  rS, rS, 0xff
	addiu left, left, -8
	b     taken
	 move ip, ram
H 0x6f                            /* RET */
	addiu a2, rS, 1
	andi  a2, a2, 0xff
	addu  t0, ram, a2
	lbu   a0, 0x100(t0)
	MORE  addiu a2, a2, 1
	andi  a2, a2, 0xff
	addu  t0, ram, a2
	lbu   a1, 0x100(t0)
	sll   a1, a1, 8
	or    a0, a0, a1
	HIGH  a0
	 nop
	move  rS, a2
	addiu left, left, -5
	b     taken
	 move ip, ram
.macro PUSHR op_, r_
H \op_
	blez  left, gen
	 FETCH 1
	addu  t0, ram, rS
	sb    \r_, 0x100(t0)
	GOTO  1, 4, S, addiu rS, rS, -1
.endm
	PUSHR 0x2d, rA
	PUSHR 0x4d, rX
	PUSHR 0x6d, rY
.macro POPR op_, r_
H \op_
	FETCH 1
	addiu rS, rS, 1
	andi  rS, rS, 0xff
	addu  t0, ram, rS
	MORE  lbu \r_, 0x100(t0)
	GO    1, 4, nop
.endm
	POPR 0xae, rA
	POPR 0xce, rX
	POPR 0xee, rY

/* ---- words ---- */
.macro EA_W                       /* a0: the low byte's; v1 the word */
	lbu   a0, 0(ip)
	sltiu at, a0, 0xef        /* (the high byte an I/O register, or round the page) */
	beqz  at, gen
	 addu a0, a0, dp
	lbu   v1, 0(a0)
	lbu   a1, 1(a0)
	MORE  sll a1, a1, 8
	or    v1, v1, a1
.endm
.macro NZW r_                     /* from a 16-bit result */
	andi  at, \r_, 0xff
	sltu  at, zero, at
	srl   nz, \r_, 8
	or    nz, nz, at
.endm
H 0xba
	EA_W
	FETCH 2
	andi  rA, v1, 0xff
	srl   rY, v1, 8
	NZW   v1
	GO    2, 5, nop
H 0x7a
	EA_W
	sll   a1, rY, 8
	or    a1, a1, rA
	addu  a2, a1, v1
addw:	xor   a3, a1, a2
	xor   t0, v1, a2
	and   a3, a3, t0
	srl   a3, a3, 15
	andi  a3, a3, 1
	lui   at, %hi(g_spc_hle_regs + R_V)
	sb    a3, %lo(g_spc_hle_regs + R_V)(at)
	srl   cy, a2, 16
	andi  a2, a2, 0xffff
	andi  rA, a2, 0xff
	srl   rY, a2, 8
	FETCH 2
	NZW   a2
	GO    2, 5, nop
H 0x9a
	EA_W
	xori  v1, v1, 0xffff
	sll   a1, rY, 8
	or    a1, a1, rA
	addu  a2, a1, v1
	b     addw
	 addiu a2, a2, 1
H 0x3a                            /* INCW d */
	EA_W
	b     incw
	 addiu v1, v1, 1
H 0x1a                            /* DECW d */
	EA_W
	addiu v1, v1, -1
incw:	andi  v1, v1, 0xffff
	NZW   v1
	andi  a1, v1, 0xff
	srl   a2, v1, 8
	addiu ip, ip, 1
	b     stw
	 li   a3, 6
H 0xda                            /* MOVW d,YA */
	lbu   a0, 0(ip)
	li    a3, 5
	move  a1, rA
	move  a2, rY
	addiu ip, ip, 1
	MORE  sltiu at, a0, 0xef
	beqz  at, stwslow
	 addu a0, a0, dp
/* a word to a0: a1 its low byte, a2 the high one, a3 the cycles */
	SHARED
stw:	lui   t1, %hi(g_apu_vars_plain)
	lbu   t1, %lo(g_apu_vars_plain)(t1)
	subu  t2, a0, ram
	addiu v1, t2, 1
	addiu t1, t1, -1
	bnez  t1, stwslow
	 srl  t0, t2, 3
	blez  left, stwslow
	 addu t0, t0, vmap
	lbu   t0, 0(t0)
	andi  t1, t2, 7
	srlv  t0, t0, t1
	srl   at, v1, 3
	addu  at, at, vmap
	lbu   at, 0(at)
	andi  t1, v1, 7
	srlv  at, at, t1
	and   t0, t0, at
	andi  t0, t0, 1
#if SNESRECOMP_SPC_PLAIN == 2
	move  t0, zero
#endif
	beqz  t0, stwslow
	 lbu  t0, 0(a0)
	lbu   t1, 1(a0)
	sb    a1, 0(a0)
	sb    a2, 1(a0)
	xor   t0, t0, a1
	xor   t1, t1, a2
	or    chg, chg, t0
	or    chg, chg, t1
	b     stnext
	 move a2, a3
H 0xcf                            /* MUL YA */
	multu rY, rA
	FETCH 1
	mflo  a0
	andi  rA, a0, 0xff
	GOTO  1, 9, Y, srl rY, a0, 8

H 0x9e                            /* DIV YA,X */
	FETCH 1
	sll   a0, rY, 8
	or    a0, a0, rA
	beqz  rX, gen
	 divu $0, a0, rX
	MORE  mflo a1
	mfhi  rY
	sltiu at, a1, 0x100
	xori  a2, at, 1
	lui   at, %hi(g_spc_hle_regs + R_V)
	sb    a2, %lo(g_spc_hle_regs + R_V)(at)
	GOTO  1, 12, A, andi rA, a1, 0xff
H 0x6e                            /* DBNZ d,r: the store last, from where it goes on */
	lbu   a0, 0(ip)
	DPIO
	lbu   a1, 0(a0)
	lb    t0, 1(ip)
	MORE  addiu t1, ip, 2
	li    a2, 5
	addiu a1, a1, -1
	beqz  a1, 1f
	 andi a1, a1, 0xff
	addu  t1, t1, t0
	beq   t1, wt, gen
	 li   a2, 7
1:	b     sttail
	 move ip, t1

H 0x1f                            /* JMP [!a+X] */
	jal   rd_ab
	 move v1, rX
	sw    v1, F_LO(sp)
	subu  a0, a0, ram
	MORE  addiu a0, a0, 1
	jal   rd_a0
	 nop
	lw    a0, F_LO(sp)
	sll   v1, v1, 8
	or    a0, a0, v1
	HIGH  a0
	 nop
	addiu left, left, -6
	b     taken
	 move ip, ram

/* ---- flags ---- */
H 0x00
	FETCH 1
	GO    1, 2, nop
.macro SETP v_
	FETCH 1
	li    a0, \v_
	lui   at, %hi(g_spci_p)
	MORE  sw a0, %lo(g_spci_p)(at)
	GO    1, 2, addu dp, ram, a0
.endm
H 0x20
	SETP  0
H 0x40
	SETP  0x100
H 0x50
	VBR
	BR    0x50, beqz, at
H 0x70
	VBR
	BR    0x70, bnez, at
H 0x60
	FETCH 1
	GO    1, 2, move cy, zero
H 0x80
	FETCH 1
	GO    1, 2, li cy, 1
H 0xed
	FETCH 1
	GO    1, 3, xori cy, cy, 1

/* ---- the lines filled up; an opcode without a handler: C ---- */
.macro FILL hi_
	.irp lo_, 0,1,2,3,4,5,6,7,8,9,a,b,c,d,e,f
	.subsection 0x\hi_\lo_
	.ifndef h_0x\hi_\lo_
h_0x\hi_\lo_:
	b     gen
	 nop
	.endif
	.org  h_0x\hi_\lo_ + 32, 0
	.endr
.endm
	.irp hi_, 0,1,2,3,4,5,6,7,8,9,a,b,c,d,e,f
	FILL  \hi_
	.endr
