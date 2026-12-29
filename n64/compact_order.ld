/* COMPACT=1: the compact interpreter's code (runner/src/snes/compact816.inc,
 * compact816_core.S), after the pinned code and before the rest, in a block
 * of whole 16 KB, as Tier 1's (tier1_order.ld): the handlers in use, the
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
  *(.text.compact.fill)
  *(.text.compact)
  . = __c8_text + ALIGN(. - __c8_text, 0x4000);
}
