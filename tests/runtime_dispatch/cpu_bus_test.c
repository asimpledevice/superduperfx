/* cpu_state.c's bus routing: open bus, SRAM and ROM windows per mapper, and
 * the interrupt frame. Built with section GC, so the harness needs only what
 * those use. */
#include <stdio.h>
#include <string.h>

#include "cpu_state.h"
#include "snes/cart.h"
#include "snes/snes.h"
#include "snes/superfx.h"
#include "snes/sa1.h"

uint32_t g_interp_wlog_pc24 = 0;
uint8 g_memsel;

int snes_frame_counter;
const char *g_last_recomp_func = "cpu_bus_test";
uint8 *g_sram;
int g_sram_size;
uint64_t g_main_cpu_cycles_estimate;
uint64_t g_apu_pace_cycles_estimate;
Snes *g_snes;
uint8 g_ram[0x20000];

static uint8 g_test_rom[0x400000];

uint8 ReadReg(uint16 reg) { (void)reg; return 0; }
uint16 ReadRegWord(uint16 reg) { (void)reg; return 0; }
uint8 ReadRegOpenBus(uint16 reg, uint8 open_bus) {
    (void)reg;
    return open_bus;
}
void WriteReg(uint16 reg, uint8 value) { (void)reg; (void)value; }
void WriteRegWord(uint16 reg, uint16 value) { (void)reg; (void)value; }
uint8 *RomPtr(uint32 addr) {
    return cart_getRomPtr(g_snes->cart, (uint8)(addr >> 16), (uint16)addr);
}
SuperFx *superfx_create(uint8_t *rom, uint32_t rom_size, uint8_t *ram,
                        uint32_t ram_size) {
    (void)rom; (void)rom_size; (void)ram; (void)ram_size; return NULL;
}
void superfx_destroy(SuperFx *fx) { (void)fx; }
void superfx_reset(SuperFx *fx) { (void)fx; }
/* Cart serialization now consults these, although this LoROM dispatch test
 * never saves a machine and deliberately does not link either subsystem. */
uint32_t snes_saveload_get_version(void) { return 5; }
void superfx_saveload(SuperFx *fx, struct SaveLoadInfo *sli) { (void)fx; (void)sli; }
void superfx_sync(SuperFx *fx, uint64_t master_clock) {
    (void)fx; (void)master_clock;
}
uint8_t superfx_cpu_read_io(SuperFx *fx, uint16_t address) {
    (void)fx; (void)address; return 0;
}
void superfx_cpu_write_io(SuperFx *fx, uint16_t address, uint8_t data) {
    (void)fx; (void)address; (void)data;
}
uint8_t superfx_cpu_read_rom(SuperFx *fx, uint32_t address, uint8_t open_bus) {
    (void)fx; (void)address; return open_bus;
}
uint8_t superfx_cpu_read_ram(SuperFx *fx, uint32_t address, uint8_t open_bus) {
    (void)fx; (void)address; return open_bus;
}
void superfx_cpu_write_ram(SuperFx *fx, uint32_t address, uint8_t data) {
    (void)fx; (void)address; (void)data;
}
void debug_on_wram_write_byte(uint32 addr, uint8 old_value, uint8 new_value) {
    (void)addr; (void)old_value; (void)new_value;
}
void debug_on_wram_write_word(uint32 addr, uint16 old_value, uint16 new_value) {
    (void)addr; (void)old_value; (void)new_value;
}

static int check(int cond, const char *what) {
    if (!cond) fprintf(stderr, "FAIL: %s\n", what);
    return cond ? 0 : 1;
}

int main(void) {
    /* The runtime's one CPU state: the register accessors read g_cpu. */
    Snes snes;
    Cart cart;
    uint8 sram[0x8000];
    int fails = 0;

    memset(&snes, 0, sizeof snes);
    memset(&cart, 0, sizeof cart);
    memset(g_ram, 0, sizeof g_ram);
    memset(sram, 0, sizeof sram);
    snes.cart = &cart;
    cart.rom = g_test_rom;
    cart.romSize = (int)sizeof g_test_rom;
    cart.ram = sram;
    cart.ramSize = (int)sizeof sram;
    g_snes = &snes;
    g_sram = sram;
    g_sram_size = (int)sizeof sram;
    cpu_state_init(&g_cpu);

    cart.type = CART_LOROM;

    /* SMK indexes $7F:5000 by $FA78, carrying into unmapped $80:4A78.
     * Its final operand byte leaves $7F on the data bus. */
    g_open_bus = 0x7f;
    fails += check(cpu_read16(&g_cpu, 0x80, 0x4a78) == 0x7f7f,
                   "unmapped word read retains the CPU data bus");
    fails += check(g_open_bus == 0x7f,
                   "unmapped word read leaves its high byte on the bus");
    cpu_write8(&g_cpu, 0x7e, 0x1234, 0xa5);
    fails += check(g_open_bus == 0xa5,
                   "byte write drives the CPU data bus");
    cpu_write16(&g_cpu, 0x7e, 0x1234, 0x5aa5);
    fails += check(g_open_bus == 0x5a,
                   "word write leaves its high byte on the CPU data bus");

    /* $F0:0000-$7FFF is LoROM SRAM but full-address HiROM ROM. The runtime
     * must select only the active cartridge's SRAM window. */
    g_test_rom[0x3009fe] = 0x1c;
    g_test_rom[0x3009ff] = 0x00;
    sram[0x09fe] = 0x34;
    sram[0x09ff] = 0x12;
    cart.type = CART_HIROM;
    fails += check(cpu_read16(&g_cpu, 0xf0, 0x09fe) == 0x001c,
                   "HiROM low address reads ROM, not LoROM SRAM");
    cart.type = CART_LOROM;
    fails += check(cpu_read16(&g_cpu, 0xf0, 0x09fe) == 0x1234,
                   "LoROM low address still reads SRAM");
    fails += check(cart_getRomPtr(&cart, 0xf0, 0x09fe) == NULL,
                   "LoROM direct ROM pointer rejects active SRAM window");

    cart.type = CART_HIROM;
    fails += check(cart_getRomPtr(&cart, 0xc1, 0x1234) ==
                       g_test_rom + 0x11234,
                   "HiROM full-bank pointer uses 64 KiB bank stride");
    fails += check(cart_getRomPtr(&cart, 0x00, 0x2000) == NULL,
                   "HiROM pointer rejects low-bank I/O window");
    cart.type = CART_LOROM;
    fails += check(cart_getRomPtr(&cart, 0x00, 0x8000) == g_test_rom,
                   "LoROM pointer preserves historical half-bank mapping");

    cart.type = CART_DSP1;
    cart.ramSize = 0x800;
    g_sram_size = 0x800;
    sram[0x0123] = 0x78;
    sram[0x0124] = 0x56;
    fails += check(cpu_read16(&g_cpu, 0x20, 0x6123) == 0x5678,
                   "SHVC-1K1X SRAM uses the $20-$3F:$6000 window");
    fails += check(cpu_read16(&g_cpu, 0xa0, 0x6923) == 0x5678,
                   "SHVC-1K1X SRAM mirrors by address and bank");
    cart_write(&cart, 0x3f, 0x67ff, 0xa5);
    fails += check(cart_read(&cart, 0xbf, 0x6fff) == 0xa5,
                   "cart bus mirrors SHVC-1K1X SRAM");
    fails += check(cart_getRomPtr(&cart, 0x00, 0x6000) == NULL,
                   "DSP-1 host-port window is not a ROM pointer");
    fails += check(cart_getRomPtr(&cart, 0x20, 0x6000) == NULL,
                   "SHVC-1K1X SRAM window is not a ROM pointer");
    fails += check(cart_getRomPtr(&cart, 0x20, 0x8000) ==
                       g_test_rom + 0x100000,
                   "SHVC-1K1X upper half-bank remains ROM");
    fails += check(cart_is_dsp1_window(&cart, 0x00, 0x6000),
                   "DSP-1 host-port decode");
    fails += check(cart_dsp1_register(0x6000) == 0 &&
                       cart_dsp1_register(0x6fff) == 0,
                   "DSP-1 $6000-$6fff selects the data register");
    fails += check(cart_dsp1_register(0x7000) == 1 &&
                       cart_dsp1_register(0x7fff) == 1,
                   "DSP-1 $7000-$7fff selects the status register");
    fails += check(cart_is_dsp1_sram_window(&cart, 0x20, 0x6000),
                   "SHVC-1K1X SRAM decode");
    fails += check(!cart_is_dsp1_window(&cart, 0x20, 0x8000),
                   "SHVC-1K1X ROM is not mistaken for a DSP port");

    cart.type = CART_DSP1_HIROM;
    fails += check(cart_getRomPtr(&cart, 0xc0, 0x1234) ==
                       g_test_rom + 0x1234,
                   "converted SMK DSP-1 cart uses HiROM ROM translation");
    fails += check(cart_getRomPtr(&cart, 0x00, 0x6000) == NULL,
                   "converted SMK keeps the DSP-1 host port");
    fails += check(cart_getRomPtr(&cart, 0x20, 0x6000) == NULL,
                   "converted SMK keeps the DSP-1 SRAM window");

    cpu_state_init(&g_cpu);
    cpu_set_S(0x01f0);
    cpu_set_emulation(false);
    cpu_set_P(0x34);
    cpu_push_interrupt_frame_at(&g_cpu, 0xabcdef);
    fails += check(cpu_S() == 0x01ec, "native interrupt frame consumes four bytes");
    fails += check(g_ram[0x01f0] == 0xab && g_ram[0x01ef] == 0xcd &&
                       g_ram[0x01ee] == 0xef,
                   "interrupt frame preserves supplied 24-bit return PC");
    fails += check(g_ram[0x01ed] == 0x34,
                   "interrupt frame materializes processor status");

    cpu_state_init(&g_cpu);
    cart.type = CART_LOROM;
    g_open_bus = 0xa5;
    fails += check(cpu_read8(&g_cpu, 0x1e, 0x7f99) == 0xa5,
                   "unmapped LoROM byte preserves open bus");
    fails += check(cpu_read16(&g_cpu, 0x9e, 0x7f99) == 0xa5a5,
                   "unmapped mirrored LoROM word preserves latch");
    g_test_rom[0xf0000] = 0x3c;
    fails += check(cpu_read16(&g_cpu, 0x1e, 0x7fff) == 0x3ca5,
                   "LoROM open bus to ROM word crosses mapping boundary");
    fails += check(g_open_bus == 0x3c, "word high byte updates latch");

    if (fails) return 1;
    puts("cpu_bus_test: PASS");
    return 0;
}
