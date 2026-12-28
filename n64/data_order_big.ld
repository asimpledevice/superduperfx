/* LAYOUT=0: the large data, by hand (LAYOUT=1 places it from dcache_pos.txt). */
.bss : {
  /* The lifted sound driver's stack and state (by hand, 2026-12-25): the
   * stack's top is lines 164-195 of the data cache (it grows down from the
   * end of its 32 KB) and the state 196-215, which the three games' profiles
   * leave quiet. Unpinned, a few new variables put both on the lines of the
   * driver's descriptor and Pitfall's loading screens took 23% longer. */
  . = ALIGN(8192);
  . += 0xc40;
  *(.bss.s_hle_stack)
  *(.bss.s_hle)
  /* (by simulation of access traces, 2026-12-27, dcache_sim.c: in the gap
   * here, so nothing after moves. Unpinned, the sound trace's counters fell
   * on the Blue thread's stack and the port heads on the SPC tables: 11,000
   * and 2,600 misses a frame in Pitfall's loading screens. The jump tables
   * and kApuWaitRead below go with them.) */
  . = ALIGN(8192) - 0x2000 + 0x1d50;
  *(.bss.s_stats)
  . = ALIGN(8192) - 0x2000 + 0x1f80;
  *(.bss.s_port_heads)
  . = ALIGN(8192);
  . += 0x540;
  *(.bss.lowpri)
  *(.bss.g_spc_dbt_chainend)
  *(.bss.g_jit816_stats)
  *(.bss.g_apu_dsp_records)
  *(.bss.s_lean_back)
  *(.bss.__vi_cfg)
  *(.bss.g_interp_edges)
  *(.bss.g_spc_dbt_stats)
  *(.bss.joypad_read_output)
  *(.bss.joybus_outbuf)
  *(.bss.g_jp)
  *(.bss.joypad_read_input)
  *(.bss.g_recomp_stack)
  *(.bss.s_wlog)
  *(.bss.s_objscene)
  *(.bss.g_ppu_reg_stamp)
}
.rodata : {
  /* The opcode tables of the SPC700 and 65816 cores, placed by hand
   * (2026-11-19): unpinned, they moved with every change to read-only data
   * and twice landed on the cache lines of the hot stack frames (offsets
   * 0x1000-0x11ff of each 8 KB). Offsets 0x100-0x5ff and 0x700-0xaff had the
   * fewest misses in the Super Mario World and Joe & Mac 2 profiles. */
  . = ALIGN(8192);
  . += 0x100;
  *(.rodata.k_spc_op)
  *(.rodata.k_spc_mode)
  *(.rodata.k_spc_cycles)
  *(.rodata.cyclesPerOpcode)
  *(.rodata.k_i816_op)
  . += 0x100;
  *(.rodata.k_i816_mode)
  *(.rodata.k_bridge_op_class)
  *(.rodata.transferLength)
  *(.rodata.bAdrOffsets)
  *(.rodata.bootRom)
  /* (the lifted sound driver's descriptor, after its state: lines 216-218
   * of this same 8 KB) */
  . = ALIGN(8192) - 0x2000 + 0xd80;
  *(.rodata.auto_drv)
  . = ALIGN(8192) - 0x2000 + 0x13d0;
  *(.rodata.interp816_runOpcode)
  . = ALIGN(8192) - 0x2000 + 0x1950;
  *(.rodata.kApuWaitRead)
  . = ALIGN(8192);
  . += 0x690;
  *(.rodata.spc_runOpcode)
}
