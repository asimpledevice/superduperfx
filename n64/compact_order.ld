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
  *(.text.compact.step)
  *(.text.compact.forms)
  /* The waits for the sound CPU, c8h_poll and c8h_port, where the layout search had them: a place of its own, so that a
   * handler added above does not move them (32 bytes off, SMW's loading took 2 ms a frame more). The link stops when it is too
   * late for that. */
  . = __c8_text + 0xe840;
  *(.text.compact)
  *(.text.compact.last)   /* (what came later: the rest keeps its place) */
  . = __c8_text + ALIGN(. - __c8_text, 0x4000);
}
