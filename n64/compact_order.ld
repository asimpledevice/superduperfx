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
  . += 0x60;   /* (the waits for the sound CPU, c8h_poll and c8h_port, where the layout search had them) */
  *(.text.compact)
  *(.text.compact.last)   /* (what came later: the rest keeps its place) */
  . = __c8_text + ALIGN(. - __c8_text, 0x4000);
}
