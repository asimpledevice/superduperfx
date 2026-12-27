"""The 65816's opcode table: mnemonic, addressing mode and length of each of
the 256 opcodes. snes_cycles.py prices them."""

# Addressing modes
(IMP, ACC, IMM, DP, DP_X, DP_Y, ABS, ABS_X, ABS_Y,
 LONG, LONG_X, REL, REL16, STK, INDIR, INDIR_X, INDIR_Y, INDIR_LY,
 INDIR_L, INDIR_DPX, DP_INDIR, STK_IY) = range(22)


def _build_opcode_table() -> dict:
    fixed = [
        # Implied / accumulator
        (0xAA,'TAX',IMP,1),(0x8A,'TXA',IMP,1),(0xA8,'TAY',IMP,1),(0x98,'TYA',IMP,1),
        (0x9B,'TXY',IMP,1),(0xBB,'TYX',IMP,1),(0xBA,'TSX',IMP,1),(0x9A,'TXS',IMP,1),
        (0x5B,'TCD',IMP,1),(0x7B,'TDC',IMP,1),(0x1B,'TCS',IMP,1),(0x3B,'TSC',IMP,1),
        (0xDA,'PHX',IMP,1),(0xFA,'PLX',IMP,1),(0x5A,'PHY',IMP,1),(0x7A,'PLY',IMP,1),
        (0x48,'PHA',IMP,1),(0x68,'PLA',IMP,1),(0x08,'PHP',IMP,1),(0x28,'PLP',IMP,1),
        (0x8B,'PHB',IMP,1),(0xAB,'PLB',IMP,1),(0x0B,'PHD',IMP,1),(0x2B,'PLD',IMP,1),
        (0x4B,'PHK',IMP,1),
        (0xE8,'INX',IMP,1),(0xC8,'INY',IMP,1),(0xCA,'DEX',IMP,1),(0x88,'DEY',IMP,1),
        (0x1A,'INC',ACC,1),(0x3A,'DEC',ACC,1),
        (0x18,'CLC',IMP,1),(0x38,'SEC',IMP,1),(0x58,'CLI',IMP,1),(0x78,'SEI',IMP,1),
        (0xD8,'CLD',IMP,1),(0xF8,'SED',IMP,1),(0xB8,'CLV',IMP,1),
        (0xFB,'XCE',IMP,1),(0xEB,'XBA',IMP,1),
        (0x0A,'ASL',ACC,1),(0x4A,'LSR',ACC,1),(0x2A,'ROL',ACC,1),(0x6A,'ROR',ACC,1),
        (0x60,'RTS',IMP,1),(0x6B,'RTL',IMP,1),(0x40,'RTI',IMP,1),(0xEA,'NOP',IMP,1),
        (0xDB,'STP',IMP,1),(0xCB,'WAI',IMP,1),
        # Direct page (2 bytes)
        (0x64,'STZ',DP,2),(0x74,'STZ',DP_X,2),
        (0xA5,'LDA',DP,2),(0xB5,'LDA',DP_X,2),(0xB2,'LDA',DP_INDIR,2),(0xB1,'LDA',INDIR_Y,2),
        (0xA7,'LDA',INDIR_L,2),(0xB7,'LDA',INDIR_LY,2),
        (0x85,'STA',DP,2),(0x95,'STA',DP_X,2),(0x92,'STA',DP_INDIR,2),(0x91,'STA',INDIR_Y,2),
        (0x87,'STA',INDIR_L,2),(0x97,'STA',INDIR_LY,2),
        (0xA6,'LDX',DP,2),(0xB6,'LDX',DP_Y,2),
        (0xA4,'LDY',DP,2),(0xB4,'LDY',DP_X,2),
        (0x86,'STX',DP,2),(0x96,'STX',DP_Y,2),(0x84,'STY',DP,2),(0x94,'STY',DP_X,2),
        (0x25,'AND',DP,2),(0x35,'AND',DP_X,2),(0x21,'AND',INDIR_DPX,2),
        (0x27,'AND',INDIR_L,2),(0x37,'AND',INDIR_LY,2),
        (0x05,'ORA',DP,2),(0x15,'ORA',DP_X,2),(0x01,'ORA',INDIR_DPX,2),
        (0x07,'ORA',INDIR_L,2),(0x17,'ORA',INDIR_LY,2),
        (0x45,'EOR',DP,2),(0x55,'EOR',DP_X,2),(0x41,'EOR',INDIR_DPX,2),
        (0x47,'EOR',INDIR_L,2),(0x57,'EOR',INDIR_LY,2),
        (0x65,'ADC',DP,2),(0x75,'ADC',DP_X,2),(0x61,'ADC',INDIR_DPX,2),
        (0x67,'ADC',INDIR_L,2),(0x77,'ADC',INDIR_LY,2),
        (0xE5,'SBC',DP,2),(0xF5,'SBC',DP_X,2),(0xE1,'SBC',INDIR_DPX,2),
        (0xE7,'SBC',INDIR_L,2),(0xF7,'SBC',INDIR_LY,2),
        (0xC5,'CMP',DP,2),(0xD5,'CMP',DP_X,2),(0xC1,'CMP',INDIR_DPX,2),
        (0xC7,'CMP',INDIR_L,2),(0xD7,'CMP',INDIR_LY,2),
        (0xA1,'LDA',INDIR_DPX,2),(0x81,'STA',INDIR_DPX,2),
        # (dp) indirect
        (0x12,'ORA',DP_INDIR,2),(0x32,'AND',DP_INDIR,2),(0x52,'EOR',DP_INDIR,2),
        (0x72,'ADC',DP_INDIR,2),(0xD2,'CMP',DP_INDIR,2),(0xF2,'SBC',DP_INDIR,2),
        # (dp),Y
        (0x11,'ORA',INDIR_Y,2),(0x31,'AND',INDIR_Y,2),(0x51,'EOR',INDIR_Y,2),
        (0x71,'ADC',INDIR_Y,2),(0xD1,'CMP',INDIR_Y,2),(0xF1,'SBC',INDIR_Y,2),
        # (stk,S),Y and BRL
        (0x93,'STA',STK_IY,2),(0x13,'ORA',STK_IY,2),(0x33,'AND',STK_IY,2),
        (0x53,'EOR',STK_IY,2),(0x73,'ADC',STK_IY,2),(0xB3,'LDA',STK_IY,2),
        (0xD3,'CMP',STK_IY,2),(0xF3,'SBC',STK_IY,2),
        (0x82,'BRL',REL16,3),
        (0xC6,'DEC',DP,2),(0xD6,'DEC',DP_X,2),(0xE6,'INC',DP,2),(0xF6,'INC',DP_X,2),
        (0x26,'ROL',DP,2),(0x36,'ROL',DP_X,2),(0x66,'ROR',DP,2),(0x76,'ROR',DP_X,2),
        (0x06,'ASL',DP,2),(0x16,'ASL',DP_X,2),(0x46,'LSR',DP,2),(0x56,'LSR',DP_X,2),
        (0x24,'BIT',DP,2),(0x34,'BIT',DP_X,2),(0x04,'TSB',DP,2),(0x14,'TRB',DP,2),
        (0x03,'ORA',STK,2),(0x23,'AND',STK,2),(0x43,'EOR',STK,2),(0x63,'ADC',STK,2),
        (0x83,'STA',STK,2),(0xA3,'LDA',STK,2),(0xC3,'CMP',STK,2),(0xE3,'SBC',STK,2),
        (0xD4,'PEI',DP,2),(0xC2,'REP',IMM,2),(0xE2,'SEP',IMM,2),
        (0x00,'BRK',IMM,2),(0x02,'COP',IMM,2),(0x42,'WDM',IMM,2),
        (0x10,'BPL',REL,2),(0x30,'BMI',REL,2),(0xF0,'BEQ',REL,2),(0xD0,'BNE',REL,2),
        (0x90,'BCC',REL,2),(0xB0,'BCS',REL,2),(0x50,'BVC',REL,2),(0x70,'BVS',REL,2),
        (0x80,'BRA',REL,2),
        # Absolute (3 bytes)
        (0x9C,'STZ',ABS,3),(0x9E,'STZ',ABS_X,3),
        (0xAD,'LDA',ABS,3),(0xBD,'LDA',ABS_X,3),(0xB9,'LDA',ABS_Y,3),
        (0x8D,'STA',ABS,3),(0x9D,'STA',ABS_X,3),(0x99,'STA',ABS_Y,3),
        (0xAE,'LDX',ABS,3),(0xBE,'LDX',ABS_Y,3),
        (0xAC,'LDY',ABS,3),(0xBC,'LDY',ABS_X,3),
        (0x8E,'STX',ABS,3),(0x8C,'STY',ABS,3),
        (0xEC,'CPX',ABS,3),(0xE4,'CPX',DP,2),
        (0xCC,'CPY',ABS,3),(0xC4,'CPY',DP,2),
        (0x2D,'AND',ABS,3),(0x3D,'AND',ABS_X,3),(0x39,'AND',ABS_Y,3),
        (0x0D,'ORA',ABS,3),(0x1D,'ORA',ABS_X,3),(0x19,'ORA',ABS_Y,3),
        (0x4D,'EOR',ABS,3),(0x5D,'EOR',ABS_X,3),(0x59,'EOR',ABS_Y,3),
        (0x6D,'ADC',ABS,3),(0x7D,'ADC',ABS_X,3),(0x79,'ADC',ABS_Y,3),
        (0xED,'SBC',ABS,3),(0xFD,'SBC',ABS_X,3),(0xF9,'SBC',ABS_Y,3),
        (0xCD,'CMP',ABS,3),(0xDD,'CMP',ABS_X,3),(0xD9,'CMP',ABS_Y,3),
        (0xCE,'DEC',ABS,3),(0xDE,'DEC',ABS_X,3),(0xEE,'INC',ABS,3),(0xFE,'INC',ABS_X,3),
        (0x2E,'ROL',ABS,3),(0x3E,'ROL',ABS_X,3),(0x6E,'ROR',ABS,3),(0x7E,'ROR',ABS_X,3),
        (0x0E,'ASL',ABS,3),(0x1E,'ASL',ABS_X,3),(0x4E,'LSR',ABS,3),(0x5E,'LSR',ABS_X,3),
        (0x2C,'BIT',ABS,3),(0x3C,'BIT',ABS_X,3),(0x0C,'TSB',ABS,3),(0x1C,'TRB',ABS,3),
        (0x4C,'JMP',ABS,3),(0x6C,'JMP',INDIR,3),(0x7C,'JMP',INDIR_X,3),(0xDC,'JMP',INDIR,3),
        (0x20,'JSR',ABS,3),(0xFC,'JSR',INDIR_X,3),(0xF4,'PEA',ABS,3),
        (0x62,'PER',REL16,3),(0x44,'MVP',IMM,3),(0x54,'MVN',IMM,3),
        # Long (4 bytes)
        (0xAF,'LDA',LONG,4),(0xBF,'LDA',LONG_X,4),
        (0x8F,'STA',LONG,4),(0x9F,'STA',LONG_X,4),
        (0x0F,'ORA',LONG,4),(0x1F,'ORA',LONG_X,4),
        (0x2F,'AND',LONG,4),(0x3F,'AND',LONG_X,4),
        (0x4F,'EOR',LONG,4),(0x5F,'EOR',LONG_X,4),
        (0x6F,'ADC',LONG,4),(0x7F,'ADC',LONG_X,4),
        (0xCF,'CMP',LONG,4),(0xDF,'CMP',LONG_X,4),
        (0xEF,'SBC',LONG,4),(0xFF,'SBC',LONG_X,4),
        (0x5C,'JMP',LONG,4),(0x22,'JSL',LONG,4),
    ]

    m_dep = [(0xA9,'LDA'),(0x09,'ORA'),(0x29,'AND'),(0x49,'EOR'),
             (0x69,'ADC'),(0xE9,'SBC'),(0xC9,'CMP'),(0x89,'BIT')]
    x_dep = [(0xA2,'LDX'),(0xA0,'LDY'),(0xE0,'CPX'),(0xC0,'CPY')]

    table = {}
    for op, mn, mode, length in fixed:
        if op not in table:
            table[op] = (mn, mode, length)
    for op, mn in m_dep:
        table[op] = (mn, IMM, lambda m, x, _l=None: 2 if m else 3)
    for op, mn in x_dep:
        table[op] = (mn, IMM, lambda m, x, _l=None: 2 if x else 3)
    return table

_OPCODES = _build_opcode_table()


def opcode_table() -> dict:
    """Public accessor for the canonical opcode -> (mnem, mode, length) map.

    The value's third field (length) may be an int or a callable
    ``(m, x, _l=None) -> int`` for the (M,X)-width-dependent immediates.
    Cost modelling (``snes_cycles.py``) consumes only (mnem, mode).
    """
    return _OPCODES
