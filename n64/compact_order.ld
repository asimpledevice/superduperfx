/* COMPACT=1: the compact interpreter's code (runner/src/snes/compact816.inc),
 * after the pinned code and before the rest, in a block of whole 16 KB, as
 * Tier 1's (tier1_order.ld). */
.text : {
  . = ALIGN(0x4000);
  __c8_text = .;
  *(.text.compact)
  . = __c8_text + ALIGN(. - __c8_text, 0x4000);
}
