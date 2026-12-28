/* TIER1=1: Tier 1's code, data and table (runner/src/snes/t1_bind.inc), after the
 * pinned code (icache_order.ld) and before the rest, each in a block of
 * whole 16 KB: everything after keeps the address it has, modulo the
 * caches' 16 KB and 8 KB, in a build without Tier 1. */
.text : {
  __t1_text = .;
  *(.text.tier1)
  *(tier1.data)
  . = __t1_text + ALIGN(. - __t1_text, 0x4000);
}
.rodata : {
  . = ALIGN(8192);   /* (so that the tables lie on the same data-cache lines in every build) */
  __t1_rodata = .;
  *(.rodata.tier1)
  . = __t1_rodata + ALIGN(. - __t1_rodata, 0x4000);
}
