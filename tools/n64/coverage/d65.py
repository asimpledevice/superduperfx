import sys
# minimal 65816 disassembler (mode letters: i=imm(M) x=imm(X) b=imm8 d=dp a=abs l=long r=rel R=rel16 n=none)
T={}
def g(op,m,mode):T[op]=(m,mode)
ALU=['ORA','AND','EOR','ADC','STA','LDA','CMP','SBC']
for k,n in enumerate(ALU):
    b=k*0x20
    for off,mode in [(1,'(d,X)'),(3,'d,S'),(5,'d'),(7,'[d]'),(9,'#M'),(0xd,'a'),(0xf,'l'),(0x11,'(d),Y'),(0x12,'(d)'),(0x13,'(d,S),Y'),(0x15,'d,X'),(0x17,'[d],Y'),(0x19,'a,Y'),(0x1d,'a,X'),(0x1f,'l,X')]:
        g(b+off,n,mode)
del T[0x89];g(0x89,'BIT','#M')
for op,m,mode in [(0x06,'ASL','d'),(0x0e,'ASL','a'),(0x16,'ASL','d,X'),(0x1e,'ASL','a,X'),(0x0a,'ASL',''),(0x26,'ROL','d'),(0x2e,'ROL','a'),(0x36,'ROL','d,X'),(0x3e,'ROL','a,X'),(0x2a,'ROL',''),
 (0x46,'LSR','d'),(0x4e,'LSR','a'),(0x56,'LSR','d,X'),(0x5e,'LSR','a,X'),(0x4a,'LSR',''),(0x66,'ROR','d'),(0x6e,'ROR','a'),(0x76,'ROR','d,X'),(0x7e,'ROR','a,X'),(0x6a,'ROR',''),
 (0xc6,'DEC','d'),(0xce,'DEC','a'),(0xd6,'DEC','d,X'),(0xde,'DEC','a,X'),(0x3a,'DEC',''),(0xe6,'INC','d'),(0xee,'INC','a'),(0xf6,'INC','d,X'),(0xfe,'INC','a,X'),(0x1a,'INC',''),
 (0x24,'BIT','d'),(0x2c,'BIT','a'),(0x34,'BIT','d,X'),(0x3c,'BIT','a,X'),(0x04,'TSB','d'),(0x0c,'TSB','a'),(0x14,'TRB','d'),(0x1c,'TRB','a'),
 (0x64,'STZ','d'),(0x74,'STZ','d,X'),(0x9c,'STZ','a'),(0x9e,'STZ','a,X'),(0x86,'STX','d'),(0x8e,'STX','a'),(0x96,'STX','d,Y'),(0x84,'STY','d'),(0x8c,'STY','a'),(0x94,'STY','d,X'),
 (0xa2,'LDX','#X'),(0xa6,'LDX','d'),(0xae,'LDX','a'),(0xb6,'LDX','d,Y'),(0xbe,'LDX','a,Y'),(0xa0,'LDY','#X'),(0xa4,'LDY','d'),(0xac,'LDY','a'),(0xb4,'LDY','d,X'),(0xbc,'LDY','a,X'),
 (0xe0,'CPX','#X'),(0xe4,'CPX','d'),(0xec,'CPX','a'),(0xc0,'CPY','#X'),(0xc4,'CPY','d'),(0xcc,'CPY','a'),
 (0x10,'BPL','r'),(0x30,'BMI','r'),(0x50,'BVC','r'),(0x70,'BVS','r'),(0x90,'BCC','r'),(0xb0,'BCS','r'),(0xd0,'BNE','r'),(0xf0,'BEQ','r'),(0x80,'BRA','r'),(0x82,'BRL','R'),
 (0x4c,'JMP','a'),(0x5c,'JML','l'),(0x6c,'JMP','(a)'),(0x7c,'JMP','(a,X)'),(0xdc,'JML','[a]'),(0x20,'JSR','a'),(0x22,'JSL','l'),(0xfc,'JSR','(a,X)'),(0x60,'RTS',''),(0x6b,'RTL',''),(0x40,'RTI',''),
 (0xc2,'REP','#b'),(0xe2,'SEP','#b'),(0x18,'CLC',''),(0x38,'SEC',''),(0x58,'CLI',''),(0x78,'SEI',''),(0xb8,'CLV',''),(0xd8,'CLD',''),(0xf8,'SED',''),(0xea,'NOP',''),(0xfb,'XCE',''),
 (0xaa,'TAX',''),(0xa8,'TAY',''),(0x8a,'TXA',''),(0x98,'TYA',''),(0x9a,'TXS',''),(0xba,'TSX',''),(0x9b,'TXY',''),(0xbb,'TYX',''),(0x5b,'TCD',''),(0x7b,'TDC',''),(0x1b,'TCS',''),(0x3b,'TSC',''),(0xeb,'XBA',''),
 (0xca,'DEX',''),(0x88,'DEY',''),(0xe8,'INX',''),(0xc8,'INY',''),
 (0x48,'PHA',''),(0x68,'PLA',''),(0xda,'PHX',''),(0xfa,'PLX',''),(0x5a,'PHY',''),(0x7a,'PLY',''),(0x08,'PHP',''),(0x28,'PLP',''),(0x8b,'PHB',''),(0xab,'PLB',''),(0x4b,'PHK',''),(0x0b,'PHD',''),(0x2b,'PLD',''),
 (0xf4,'PEA','a'),(0xd4,'PEI','(d)'),(0x62,'PER','R'),(0x00,'BRK','#b'),(0x02,'COP','#b'),(0x42,'WDM','#b'),(0xdb,'STP',''),(0xcb,'WAI',''),(0x54,'MVN','bb'),(0x44,'MVP','bb')]:
    g(op,m,mode)
rom=open(sys.argv[1],'rb').read()
if len(rom)%0x8000==512: rom=rom[512:]
pc=int(sys.argv[2],16); n=int(sys.argv[3]); M=int(sys.argv[4]); X=int(sys.argv[5])
def off(a): return ((a>>16)&0x7f)*0x8000+(a&0x7fff)
for _ in range(n):
    o=off(pc); op=rom[o]; m,mode=T[op]
    if 'M' in mode: L=1+(1 if M else 2)
    elif 'X' in mode and mode.startswith('#'): L=1+(1 if X else 2)
    elif mode in ('#b','r') or mode.startswith('d') or mode.startswith('(d') or mode.startswith('[d'): L=2
    elif mode in ('l','l,X'): L=4
    elif mode=='': L=1
    else: L=3
    b=rom[o+1:o+L]; v=int.from_bytes(b,'little') if b else 0
    if mode=='r': s=f'${(pc&0xff0000)|((pc+2+(v-256 if v>127 else v))&0xffff):06X}'
    elif mode=='R': s=f'${(pc&0xff0000)|((pc+3+(v-65536 if v>32767 else v))&0xffff):06X}'
    elif mode=='': s=''
    else:
        w={1:2,2:4,3:6}[L-1]; s=mode.replace('#M','#$%0*X'%(w,v)).replace('#X','#$%0*X'%(w,v)).replace('#b','#$%02X'%v)
        for t in ('l','a','d'):
            if s.startswith(t) or s[1:].startswith(t): s=s.replace(t,'$%0*X'%(w,v),1); break
    print(f'{pc:06X}  {m} {s}')
    if m=='REP': M&=~(v>>5)&1; X&=~(v>>4)&1
    if m=='SEP': M|=(v>>5)&1; X|=(v>>4)&1
    pc=(pc&0xff0000)|((pc+L)&0xffff)
    if m in('RTS','RTL','JMP','JML','BRA'): break
