/* The 65816's opcodes: what each does and how its operand is addressed.
 * Included by the compact interpreter's bridge (interp_bridge.c) and its test
 * (tools/n64/compact/cp_test.c). */
enum { OM_NONE, OM_IMM, OM_DP, OM_ABS, OM_ABX, OM_ABY, OM_REL, OM_ALX, OM_ILY, OM_IMM8, OM_XABS, OM_XLONG,
       OM_DPX, OM_DPY,
       OM_AL, OM_IDL, OM_IDP, OM_IDY, OM_IDX, OM_SR, OM_ISY };   /* al, [dp], (dp), (dp),Y, (dp,X), sr,S, (sr,S),Y */
enum { OP_NONE, OP_LDA, OP_LDX, OP_LDY, OP_STA, OP_STX, OP_STY, OP_STZ, OP_AND, OP_ORA, OP_EOR, OP_CMP,
       OP_CPX, OP_CPY, OP_INX, OP_INY, OP_DEX, OP_DEY, OP_TAX, OP_TAY, OP_TXA, OP_TYA, OP_CLC, OP_SEC,
       OP_BR, OP_BRA,
       OP_ADC, OP_SBC, OP_INC, OP_DEC,                       /* INC/DEC: memory */
       OP_ASL, OP_LSR, OP_ROL, OP_ROR, OP_TSB, OP_TRB,       /* memory, as INC/DEC */
       OP_TXY, OP_TYX,
       OP_PHB, OP_PHK, OP_PHD, OP_PHP, OP_PLB, OP_PLD, OP_PLP,
       OP_CLI, OP_SEI, OP_CLD, OP_SED, OP_CLV, OP_NOP,
       OP_TDC, OP_TSC, OP_TCD, OP_TCS, OP_TXS, OP_TSX,
       OP_ASLA, OP_LSRA, OP_ROLA, OP_RORA, OP_INCA, OP_DECA, OP_XBA,
       OP_SEP, OP_REP, OP_PHA, OP_PHX, OP_PHY, OP_PLA, OP_PLX, OP_PLY, OP_BIT,
       OP_JMP, OP_JML, OP_JSR, OP_JSL, OP_RTS, OP_RTL, OP_JIND };   /* transfers: they end a block */
typedef struct { uint8_t op, mode; } Op816;
static Op816 op816_decode(uint8_t opc) {
    static const struct { uint8_t opc, op, mode; } k[] = {
        {0xa9, OP_LDA, OM_IMM}, {0xa5, OP_LDA, OM_DP}, {0xad, OP_LDA, OM_ABS}, {0xbd, OP_LDA, OM_ABX}, {0xb9, OP_LDA, OM_ABY},
        {0xa2, OP_LDX, OM_IMM}, {0xa6, OP_LDX, OM_DP}, {0xae, OP_LDX, OM_ABS}, {0xbe, OP_LDX, OM_ABY},
        {0xa0, OP_LDY, OM_IMM}, {0xa4, OP_LDY, OM_DP}, {0xac, OP_LDY, OM_ABS}, {0xbc, OP_LDY, OM_ABX},
        {0x85, OP_STA, OM_DP}, {0x8d, OP_STA, OM_ABS}, {0x9d, OP_STA, OM_ABX}, {0x99, OP_STA, OM_ABY},
        {0x86, OP_STX, OM_DP}, {0x8e, OP_STX, OM_ABS}, {0x84, OP_STY, OM_DP}, {0x8c, OP_STY, OM_ABS},
        {0x64, OP_STZ, OM_DP}, {0x9c, OP_STZ, OM_ABS}, {0x9e, OP_STZ, OM_ABX},
        {0x29, OP_AND, OM_IMM}, {0x25, OP_AND, OM_DP}, {0x2d, OP_AND, OM_ABS}, {0x3d, OP_AND, OM_ABX}, {0x39, OP_AND, OM_ABY},
        {0x09, OP_ORA, OM_IMM}, {0x05, OP_ORA, OM_DP}, {0x0d, OP_ORA, OM_ABS}, {0x1d, OP_ORA, OM_ABX}, {0x19, OP_ORA, OM_ABY},
        {0x49, OP_EOR, OM_IMM}, {0x45, OP_EOR, OM_DP}, {0x4d, OP_EOR, OM_ABS}, {0x5d, OP_EOR, OM_ABX}, {0x59, OP_EOR, OM_ABY},
        {0xc9, OP_CMP, OM_IMM}, {0xc5, OP_CMP, OM_DP}, {0xcd, OP_CMP, OM_ABS}, {0xdd, OP_CMP, OM_ABX}, {0xd9, OP_CMP, OM_ABY},
        {0xe0, OP_CPX, OM_IMM}, {0xe4, OP_CPX, OM_DP}, {0xec, OP_CPX, OM_ABS},
        {0xc0, OP_CPY, OM_IMM}, {0xc4, OP_CPY, OM_DP}, {0xcc, OP_CPY, OM_ABS},
        {0xe8, OP_INX, OM_NONE}, {0xc8, OP_INY, OM_NONE}, {0xca, OP_DEX, OM_NONE}, {0x88, OP_DEY, OM_NONE},
        {0xaa, OP_TAX, OM_NONE}, {0xa8, OP_TAY, OM_NONE}, {0x8a, OP_TXA, OM_NONE}, {0x98, OP_TYA, OM_NONE},
        {0x18, OP_CLC, OM_NONE}, {0x38, OP_SEC, OM_NONE},
        {0x10, OP_BR, OM_REL}, {0x30, OP_BR, OM_REL}, {0x50, OP_BR, OM_REL}, {0x70, OP_BR, OM_REL},
        {0x90, OP_BR, OM_REL}, {0xb0, OP_BR, OM_REL}, {0xd0, OP_BR, OM_REL}, {0xf0, OP_BR, OM_REL},
        {0x80, OP_BRA, OM_REL},
        {0x69, OP_ADC, OM_IMM}, {0x65, OP_ADC, OM_DP}, {0x6d, OP_ADC, OM_ABS}, {0x7d, OP_ADC, OM_ABX}, {0x79, OP_ADC, OM_ABY},
        {0x7f, OP_ADC, OM_ALX}, {0x77, OP_ADC, OM_ILY},
        {0xe9, OP_SBC, OM_IMM}, {0xe5, OP_SBC, OM_DP}, {0xed, OP_SBC, OM_ABS}, {0xfd, OP_SBC, OM_ABX}, {0xf9, OP_SBC, OM_ABY},
        {0xff, OP_SBC, OM_ALX}, {0xf7, OP_SBC, OM_ILY},
        {0xbf, OP_LDA, OM_ALX}, {0xb7, OP_LDA, OM_ILY}, {0x9f, OP_STA, OM_ALX}, {0x97, OP_STA, OM_ILY},
        {0xdf, OP_CMP, OM_ALX}, {0xd7, OP_CMP, OM_ILY}, {0x3f, OP_AND, OM_ALX}, {0x37, OP_AND, OM_ILY},
        {0x1f, OP_ORA, OM_ALX}, {0x17, OP_ORA, OM_ILY}, {0x5f, OP_EOR, OM_ALX}, {0x57, OP_EOR, OM_ILY},
        {0xe6, OP_INC, OM_DP}, {0xee, OP_INC, OM_ABS}, {0xfe, OP_INC, OM_ABX},
        {0xc6, OP_DEC, OM_DP}, {0xce, OP_DEC, OM_ABS}, {0xde, OP_DEC, OM_ABX},
        {0x0a, OP_ASLA, OM_NONE}, {0x4a, OP_LSRA, OM_NONE}, {0x2a, OP_ROLA, OM_NONE}, {0x6a, OP_RORA, OM_NONE},
        {0x1a, OP_INCA, OM_NONE}, {0x3a, OP_DECA, OM_NONE}, {0xeb, OP_XBA, OM_NONE},
        {0xe2, OP_SEP, OM_IMM8}, {0xc2, OP_REP, OM_IMM8},
        {0x89, OP_BIT, OM_IMM}, {0x24, OP_BIT, OM_DP}, {0x2c, OP_BIT, OM_ABS}, {0x3c, OP_BIT, OM_ABX},
        {0x48, OP_PHA, OM_NONE}, {0xda, OP_PHX, OM_NONE}, {0x5a, OP_PHY, OM_NONE},
        {0x68, OP_PLA, OM_NONE}, {0xfa, OP_PLX, OM_NONE}, {0x7a, OP_PLY, OM_NONE},
        /* direct page indexed */
        {0x15, OP_ORA, OM_DPX}, {0x35, OP_AND, OM_DPX}, {0x55, OP_EOR, OM_DPX}, {0x75, OP_ADC, OM_DPX},
        {0x95, OP_STA, OM_DPX}, {0xb5, OP_LDA, OM_DPX}, {0xd5, OP_CMP, OM_DPX}, {0xf5, OP_SBC, OM_DPX},
        {0x74, OP_STZ, OM_DPX}, {0x94, OP_STY, OM_DPX}, {0xb4, OP_LDY, OM_DPX}, {0x34, OP_BIT, OM_DPX},
        {0xf6, OP_INC, OM_DPX}, {0xd6, OP_DEC, OM_DPX}, {0xb6, OP_LDX, OM_DPY}, {0x96, OP_STX, OM_DPY},
        /* shifts and bit tests of memory */
        {0x06, OP_ASL, OM_DP}, {0x0e, OP_ASL, OM_ABS}, {0x16, OP_ASL, OM_DPX}, {0x1e, OP_ASL, OM_ABX},
        {0x26, OP_ROL, OM_DP}, {0x2e, OP_ROL, OM_ABS}, {0x36, OP_ROL, OM_DPX}, {0x3e, OP_ROL, OM_ABX},
        {0x46, OP_LSR, OM_DP}, {0x4e, OP_LSR, OM_ABS}, {0x56, OP_LSR, OM_DPX}, {0x5e, OP_LSR, OM_ABX},
        {0x66, OP_ROR, OM_DP}, {0x6e, OP_ROR, OM_ABS}, {0x76, OP_ROR, OM_DPX}, {0x7e, OP_ROR, OM_ABX},
        {0x04, OP_TSB, OM_DP}, {0x0c, OP_TSB, OM_ABS}, {0x14, OP_TRB, OM_DP}, {0x1c, OP_TRB, OM_ABS},
        {0x9b, OP_TXY, OM_NONE}, {0xbb, OP_TYX, OM_NONE},
        /* absolute long, the pointer modes, stack relative */
        {0x0f, OP_ORA, OM_AL}, {0x2f, OP_AND, OM_AL}, {0x4f, OP_EOR, OM_AL}, {0x6f, OP_ADC, OM_AL},
        {0x8f, OP_STA, OM_AL}, {0xaf, OP_LDA, OM_AL}, {0xcf, OP_CMP, OM_AL}, {0xef, OP_SBC, OM_AL},
        {0x07, OP_ORA, OM_IDL}, {0x27, OP_AND, OM_IDL}, {0x47, OP_EOR, OM_IDL}, {0x67, OP_ADC, OM_IDL},
        {0x87, OP_STA, OM_IDL}, {0xa7, OP_LDA, OM_IDL}, {0xc7, OP_CMP, OM_IDL}, {0xe7, OP_SBC, OM_IDL},
        {0x12, OP_ORA, OM_IDP}, {0x32, OP_AND, OM_IDP}, {0x52, OP_EOR, OM_IDP}, {0x72, OP_ADC, OM_IDP},
        {0x92, OP_STA, OM_IDP}, {0xb2, OP_LDA, OM_IDP}, {0xd2, OP_CMP, OM_IDP}, {0xf2, OP_SBC, OM_IDP},
        {0x11, OP_ORA, OM_IDY}, {0x31, OP_AND, OM_IDY}, {0x51, OP_EOR, OM_IDY}, {0x71, OP_ADC, OM_IDY},
        {0x91, OP_STA, OM_IDY}, {0xb1, OP_LDA, OM_IDY}, {0xd1, OP_CMP, OM_IDY}, {0xf1, OP_SBC, OM_IDY},
        {0x01, OP_ORA, OM_IDX}, {0x21, OP_AND, OM_IDX}, {0x41, OP_EOR, OM_IDX}, {0x61, OP_ADC, OM_IDX},
        {0x81, OP_STA, OM_IDX}, {0xa1, OP_LDA, OM_IDX}, {0xc1, OP_CMP, OM_IDX}, {0xe1, OP_SBC, OM_IDX},
        {0x03, OP_ORA, OM_SR}, {0x23, OP_AND, OM_SR}, {0x43, OP_EOR, OM_SR}, {0x63, OP_ADC, OM_SR},
        {0x83, OP_STA, OM_SR}, {0xa3, OP_LDA, OM_SR}, {0xc3, OP_CMP, OM_SR}, {0xe3, OP_SBC, OM_SR},
        {0x8b, OP_PHB, OM_NONE}, {0x4b, OP_PHK, OM_NONE}, {0x0b, OP_PHD, OM_NONE}, {0x08, OP_PHP, OM_NONE},
        {0xab, OP_PLB, OM_NONE}, {0x2b, OP_PLD, OM_NONE}, {0x28, OP_PLP, OM_NONE},
        {0x58, OP_CLI, OM_NONE}, {0x78, OP_SEI, OM_NONE}, {0xd8, OP_CLD, OM_NONE}, {0xf8, OP_SED, OM_NONE},
        {0xb8, OP_CLV, OM_NONE}, {0xea, OP_NOP, OM_NONE},
        {0x7b, OP_TDC, OM_NONE}, {0x3b, OP_TSC, OM_NONE}, {0x5b, OP_TCD, OM_NONE}, {0x1b, OP_TCS, OM_NONE},
        {0x9a, OP_TXS, OM_NONE}, {0xba, OP_TSX, OM_NONE},
        {0x13, OP_ORA, OM_ISY}, {0x33, OP_AND, OM_ISY}, {0x53, OP_EOR, OM_ISY}, {0x73, OP_ADC, OM_ISY},
        {0x93, OP_STA, OM_ISY}, {0xb3, OP_LDA, OM_ISY}, {0xd3, OP_CMP, OM_ISY}, {0xf3, OP_SBC, OM_ISY},
        {0x4c, OP_JMP, OM_XABS}, {0x5c, OP_JML, OM_XLONG}, {0x20, OP_JSR, OM_XABS}, {0x22, OP_JSL, OM_XLONG},
        {0x60, OP_RTS, OM_NONE}, {0x6b, OP_RTL, OM_NONE},
    };
    /* (by opcode, filled on first use: the lean loop asks for every
     * opcode it would otherwise stop at) */
    static Op816 tab[256];
    static bool ready;
    if (!ready) {
        for (unsigned i = 0; i < sizeof k / sizeof k[0]; i++) { tab[k[i].opc].op = k[i].op; tab[k[i].opc].mode = k[i].mode; }
        ready = true;
    }
    return tab[opc];
}
static bool op816_x(int op) {   /* width from X (index registers) rather than M */
    return op == OP_LDX || op == OP_LDY || op == OP_STX || op == OP_STY || op == OP_CPX || op == OP_CPY ||
           op == OP_PHX || op == OP_PHY || op == OP_PLX || op == OP_PLY;
}
static bool op816_xfer(int op) { return op >= OP_JMP && op <= OP_JIND; }
/* A direct or read-ahead transfer's target that is ROM (so what is known of it now holds). */
static bool op816_rom_target(uint32_t target) {
    const uint32_t bank = target >> 16;
    return bank != 0x7E && bank != 0x7F && (target & 0xFFFFu) >= 0x8000u;
}
