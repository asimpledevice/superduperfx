/* COMPACT=1: the compact interpreter's code (runner/src/snes/compact816.inc,
 * compact816_core.S), after the pinned code and before the rest, in a block
 * of whole 16 KB: the handlers in use, the
 * single step, the other forms, the maker of lists. It starts on the cache
 * line after the reference interpreter's switch (interp816m_runOpcode, which
 * every single step runs), so that a step leaves the handlers in the cache. */
.text : {
  . = ALIGN(0x4000);
  __c8_text = .;
  . += 0x1980;
  *(.text.compact.hot)
  . = __c8_text + 0x3d00;
  *(.text.compact.step)
  . = __c8_text + 0x5240;
  *(.text.compact.step2)
  *(.text.compact.forms)
  . = __c8_text + 0xe4fc;   /* (a few handlers used often, on their lines) */
  *(.text.compact.tail)
  *(.text.compact.forms2)
  /* What is run often in C, where the layout search had it, each in a place of its own, so that what grows before it does not
   * move it (c8h_port 32 bytes off: SMW's loading took 2 ms a frame more). The link stops when one is too late for its place. */
  . = __c8_text + 0x12840;
  *(.text.compact)
  . = __c8_text + 0x12fc0;
  *(.text.compact.wait)
  *(.text.c8ram.make)   /* (seldom run: it fills the gap) */
  . = __c8_text + 0x15600;
  *(.text.compact.look)
  . = __c8_text + 0x15b20;
  *(.text.compact.port)
  . = __c8_text + 0x16620;
  *(.text.compact.last)
  . = __c8_text + 0x16f40;
  *(.text.compact.reg)
  . = __c8_text + 0x17200;
  *(.text.compact.jsrx)
  . = __c8_text + 0x177c0;
  *(.text.compact.jmpi)
  . = __c8_text + 0x17b80;
  *(.text.compact.regw)
  . = __c8_text + 0x182e0;
  *(.text.compact.late)
  *(.text.compact.end)   /* (what came later, or runs once for each list) */
  *(.text.compact.make)
  . = __c8_text + ALIGN(. - __c8_text, 0x4000);
}
