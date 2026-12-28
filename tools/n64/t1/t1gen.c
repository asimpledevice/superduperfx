/* t1gen: a game's Tier 1 as C for the N64 build (docs/n64/TIER1_C.md).
 *
 *   t1gen ROM COV FACTS SITES OUT.c [OPT [KEEP [COLD.c [UNIT]]]]
 *
 * From the ROM and the coverage runs' files (cov.bin, facts.bin, sites.txt;
 * FACTS and SITES may be "-" for none) it builds the whole program
 * (t1prog) and writes it as C, without cycle counts (the HLE draft's: the
 * 65816's work costs no clock), or with T1_MASTER=1 in the environment
 * keeping main's clock (t1c.h, g_t1c_master). OPT is the passes (t1opt.h; default all).
 * KEEP, in thousandths: write only the hottest functions that take that
 * share of the coverage runs' region entries (t1p_keep; 1000: every function
 * entered; default: every function). Code left out goes to the JIT; with COLD.c it
 * is written there all the same (t1p_emit_cold), for the build to compile
 * apart from what it keeps in RAM, in load units of UNIT instructions at
 * most (default: one unit).
 * The N64 build includes OUT.c into interp_bridge.c through
 * runner/src/snes/t1_bind.inc, which binds its macros to the runtime.
 *
 * The output is the game's code: it stays in the build directory, never in
 * the repository. A cartridge the program's ROM map does not describe
 * (only LoROM, without a coprocessor, so far) gets an empty program. */
#include "t1src.inc"

int main(int argc, char **argv) {
  if (argc < 6) { fprintf(stderr, "usage: t1gen ROM COV FACTS SITES OUT.c [OPT [KEEP [COLD.c [UNIT]]]]\n"); return 2; }
  const uint32_t opt = argc > 6 ? (uint32_t)strtoul(argv[6], 0, 0) : OPT_ALL;
  /* T1_MASTER=1 (main, which keeps the SNES's clock): C with main's clock
   * (t1c.h, g_t1c_master), every access kept for its price; else without
   * cycle counts (the HLE draft's) */
  g_t1c_master = getenv("T1_MASTER") && atoi(getenv("T1_MASTER"));
  g_t1c_run = getenv("T1_RUN") ? atoi(getenv("T1_RUN")) : 0;   /* (n64 T1RUN) */
  g_t1c_notime = !g_t1c_master;
  g_t1o_timed = g_t1c_master;
  T1Src src;
  t1src_open(argv[1], argv[2], strcmp(argv[3], "-") ? argv[3] : NULL, strcmp(argv[4], "-") ? argv[4] : NULL, opt, &src);
  FILE *f = fopen(argv[5], "w");
  if (!f) { perror(argv[5]); return 2; }
  /* the header's map mode and chip set (at $00:FFD5, $00:FFD6) */
  const uint8_t mode = fetch(NULL, 0x00ffd5), chips = fetch(NULL, 0x00ffd6);
  if ((mode & 0x0f) != 0 || chips > 0x02) {
    fprintf(stderr, "t1gen: map mode %02x, chips %02x: not plain LoROM, so no Tier 1\n", mode, chips);
    fprintf(f, "/* no Tier 1: map mode %02x, chips %02x */\nconst T1Entry t1_table[1];\nconst unsigned t1_ntable = 0;\n", mode, chips);
    fclose(f);
    if (argc > 8) {
      FILE *c = fopen(argv[8], "w");
      if (!c) { perror(argv[8]); return 2; }
      fprintf(c, "/* no Tier 1 */\nconst T1Entry t1c_table[1];\nconst unsigned t1c_ntable = 0;\n");
      fclose(c);
    }
    return 0;
  }
  T1Prog P;
  if (t1p_build(&P, &src)) { fprintf(stderr, "t1gen: build failed\n"); return 2; }
  if (argc > 7) t1p_keep(&P, (uint32_t)strtoul(argv[7], 0, 0));
  /* T1_FAR=1 (n64 T1FAR): calls and jumps to functions left out of RAM, or
   * in another load unit, are far calls (T1_FAR) instead of leaving */
  P.far = argc > 8 && getenv("T1_FAR") && atoi(getenv("T1_FAR"));
  if (t1p_emit(&P, f)) { fprintf(stderr, "t1gen: emit failed\n"); return 2; }
  const long bytes = ftell(f);
  if (fclose(f)) { perror(argv[5]); return 2; }
  long cbytes = 0;
  uint32_t nunits = 0;
  if (argc > 8) {
    FILE *c = fopen(argv[8], "w");
    if (!c) { perror(argv[8]); return 2; }
    if (t1p_emit_cold(&P, c, argc > 9 ? (uint32_t)strtoul(argv[9], 0, 0) : 0, &nunits)) { fprintf(stderr, "t1gen: emit failed\n"); return 2; }
    cbytes = ftell(c);
    if (fclose(c)) { perror(argv[8]); return 2; }
  }
  fprintf(stderr, "t1gen: opt %#x, keys %u, regions %u, functions %u (written %u), instructions %u, C bytes %ld, left out's %ld in %u units\n",
          opt, src.nkeys, P.nreg, P.nfn, P.nemit, P.lifted_insns, bytes, cbytes, nunits);
  t1p_free(&P);
  return 0;
}
