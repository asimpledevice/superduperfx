# General-purpose static binary translation and binary lifting systems: how they handle the hard cases

## Verification pass (2026-12-14)

Six primary sources were downloaded and read in full in this pass: BinRec
([EuroSys 2020, VUSec copy](https://download.vusec.net/papers/binrec_eurosys20.pdf)), rev.ng function isolation ([BAR 2019](https://www.ndss-symposium.org/wp-content/uploads/bar2019_93_Gussoni_paper.pdf)), FX!32
([Chernoff & Hookway, USENIX NT Workshop 1997](https://www.usenix.org/legacy/publications/library/proceedings/usenix-nt97/full_papers/chernoff/chernoff.pdf)), Rosetta 2 ([Johnson 2022, with its comment
thread](https://dougallj.wordpress.com/2022/11/09/why-is-rosetta-2-fast/)), Multiverse ([NDSS 2018](https://www.ndss-symposium.org/wp-content/uploads/2018/02/ndss2018_05A-4_Bauman_paper.pdf)) and MirrorBall ([arXiv 2609.16423v1](https://arxiv.org/pdf/2609.16423)).
Marks used below: **[Read]** = the claim was checked against the full text (section given);
**[Corrected]** = the earlier wording was wrong or misattributed and has been changed; **[Unverified]** =
looked for and not reachable or not found. A finding with no mark is unchanged: it still rests on a
search excerpt only.

Confirmed first-hand
- BinRec: observed-edge rule, miss handlers, S2E/QEMU recorder, 0.98x / 1.29x, limits (sections 1, 2, 4, 5).
- rev.ng: 3.20x without isolation, 2.25x with it, QEMU 6.11x, 1.42x speedup, the four exception counts,
  CSVs as globals, `root` function and dispatcher (sections 2, 3, 5).
- FX!32 (USENIX 1997 paper): the three profile items, "routines" built by the "regionizer" from profile call
  targets, permanent register mapping, "up to ten times faster" than the emulator (sections 1, 3, 5).
- Rosetta 2 (Johnson): whole-text AOT plus a rarely used JIT, call/return pairing with a side stack,
  unused-flag elimination, FlagM use, prologue/epilogue combining (sections 1, 2, 3, 5).
- Multiverse: 60.42% average overhead, 4-5x text growth, "slightly more than 4MB" global mapping (section 5).

Corrected (old -> what the source says)
1. rev.ng CSV promotion. Old (recalled): in isolated functions the compiler can promote CSVs. Source:
   promoting CSV globals to locals is listed as *future work* (BAR 2019, section V); the 42% comes from the
   simpler control flow alone.
2. rev.ng returns. Old (my inference): rev.ng assumes well-behaved returns and unwinds on violation.
   Source: after every call the translated code *checks* that the return target equals the call's
   fall-through address and throws if not (section III-B, "Bad return address"). It is a guarded form.
3. Rosetta 2 indirect branches. Old (recalled, and section 2 grouped Rosetta 2 with "full address-to-code
   table" systems): every x86 instruction has a table entry. Source: the author retracted exactly that; the
   x86-to-ARM table holds "all function starts, and other basic blocks that are otherwise not referenced",
   and a miss ("for example while handling a switch-statement") falls back to the JIT.
4. Rosetta 2 code size. Old (recalled): "AOT output is larger", no figure. Source: ~1.64x for an sqlite3
   binary (1.05 MB x86 -> 1.72 MB ARM).
5. Multiverse mapping table. Old: one global old-to-new table of about 4 MB consulted for indirect
   transfers. Source: the old-to-new table is a per-module *local* mapping with a 4-byte entry for every
   byte of the old text (4x the text size); the ~4 MB *global* mapping only finds, per page, which module's
   lookup function to call. Text + local mapping is "around 9 times" the original text (section VI).
6. BinRec stack and unit. Old (recalled): the guest stack is the real stack, switched around library calls;
   traces are merged into one function. Source: two stacks at all times (native stack for spills and return
   addresses, a separate emulated stack and register set); the paper says traces are merged into "a single
   LLVM module" and that function boundaries are recorded; it does not say "one function".
7. BinRec fallback handler. Old: attributed only to the FEAST 2018 workshop paper. Source: the EuroSys 2020
   paper itself defines three handlers (log-and-abort, fallback to original code, incremental lifting) in
   section 3.5, plus the option of removing the handler.
8. FX!32 source attribution. Old: the "three parts" quotation and "all of the application is emulated" were
   cited to the USENIX NT 1997 paper. Source: that paper lists *seven* components and does not contain
   either sentence (they are presumably from IEEE Micro 1998, not reachable). Old: "the USENIX paper names
   emulation overhead for indirect branches, and translation overhead for rarely executed code, as the main
   costs". Source: no such statement in the USENIX paper; now marked unverified.
9. FX!32 speed. Old: only secondary figures. Source (USENIX 1997, abstract and section 10): translated
   code on a 500 MHz Alpha runs about as fast as a 200 MHz Pentium Pro on the Byte benchmark, the native
   Alpha build of that benchmark is twice as fast, and applications "consistently" land between a 200 MHz
   Pentium and a 200 MHz Pentium Pro.
10. Task wording: "FX!32: A Profile-Directed Binary Translator" is the IEEE Micro 1998 article; the USENIX
    1997 paper is "DIGITAL FX!32 Running 32-Bit x86 Applications on Alpha NT". Only the latter was read.

Still unverified (not reachable from the allowed hosts in this pass)
- FX!32 DTJ 1997 article and IEEE Micro 1998 article: emulator re-entry on an unknown indirect target, the
  shadow stack for returns, profile growth as the re-translation cue, code expansion, lazy condition codes.
- UQBT (all claims), Horspool & Marovac 1980 (academic.oup.com blocked), Sites et al. 1993.
- rev.ng CC 2017 paper (nebelwelt.net redirects to www.nebelwelt.net, which is blocked).
- Lasagne, llvm-mctoll, RetDec, McSema, Remill, LLBT, SecondWrite, HQEMU, reassembly papers: dl.acm.org,
  github.com and the university hosts are not allowed; no arXiv copy of Lasagne was found. Unchanged.
- BinRec: which miss handler was active in the Table 1 measurements (not stated in the paper).
- Rosetta 2: how the JIT detects self-modifying code (not in Johnson's post); TSO being enabled per process
  (the post says only "when enabled").

## Original method note

Method note (read first; superseded in part by the verification pass above). In the first session only
web *search* worked; every direct page fetch failed
(download.vusec.net, www.usenix.org, www.ndss-symposium.org, dougallj.wordpress.com, academic.oup.com and
arxiv.org are outside the session's allowed network hosts). So each "Cited Findings" item below rests on
search-result excerpts of the linked source, not on a full reading of it. Quotation marks are used only for
text that appeared verbatim in an excerpt. Items I know from earlier reading but could not see in an excerpt
are listed under "Gaps" as "Recalled, not verified", with the place to check. Sources are primary unless
marked (secondary).

## 1. For each system: is the lifted unit a function, a basic block, or a trace? How are entry points decided?

### Takeaway
The systems split into three groups: profile- or trace-driven ones that translate only what was executed
(FX!32, BinRec), whole-text ones that translate every byte or every instruction so no entry point can be
missed (Rosetta 2, Multiverse), and static CFG-recovery ones that depend on a disassembler's guess at
functions (McSema, mctoll, Lasagne, RetDec, SecondWrite, rev.ng, UQBT). Only the first two groups avoid
entry-point heuristics; the third group is where reported lifting failures come from.

### Cited Findings
- FX!32 (DEC, 1997-98): three parts, "run-time environment that provides the transparent execution, a binary
  translator (the background optimizer) that provides the high performance, and a server that coordinates
  them". "The first time an x86 application is run, all of the application is emulated", and the emulator
  writes an execution profile; later runs use Alpha code generated from that profile. —
  **[Corrected: attribution]** these two quotations are *not* in the USENIX NT 1997 paper (probably IEEE
  Micro 1998; unverified). What the USENIX paper says, **[Read]** sections 1, 2, 5: "No translation is done
  while the application is executing. Rather, the emulator captures an execution profile. Later, a binary
  translator uses the profile to translate the parts of the application that have been executed into
  native Alpha code"; it lists seven components (emulator, translator, agent, runtime, database, server,
  manager); "The first time any x86 image executes under DIGITAL FX!32, it is executed by the emulator." —
  [Chernoff & Hookway, USENIX NT 1997](https://www.usenix.org/legacy/publications/library/proceedings/usenix-nt97/full_papers/chernoff/chernoff.pdf)
- FX!32 unit and entry points, **[Read]** USENIX 1997 section 6 (was "recalled" in Gaps): a front-end
  component, the "regionizer", divides the image into "routines", "units of translation which approximate
  real routines in source programs". "Each call target in the profile is used to generate an entry to a
  routine." A routine is a collection of "regions", each "a contiguous range of addresses" reachable from
  the routine entry; "Unlike basic blocks, regions can have multiple entry points." The regionizer follows
  control flow statically from the entry and uses the profile's target list at each indirect jump;
  "Without this information ... they would have to be treated as returns from the routine." —
  [same](https://www.usenix.org/legacy/publications/library/proceedings/usenix-nt97/full_papers/chernoff/chernoff.pdf)
- FX!32 switch from emulator to translated code, **[Read]** USENIX 1997 section 5: it happens at CALL.
  The loader fills a hash table mapping translated x86 routine addresses to Alpha code; "When the emulator
  interprets a CALL instruction, it looks for the target address in the hash table" and transfers if found.
  The same hash table collects the profile. Translated images are ordinary NT DLLs with extra sections for
  this mapping, stored in a database keyed by an image id "obtained by hashing the image's header". —
  [same](https://www.usenix.org/legacy/publications/library/proceedings/usenix-nt97/full_papers/chernoff/chernoff.pdf)
- FX!32 profile contents: call targets, source/target pairs for indirect jumps, and addresses of unaligned
  memory references. So entry points are the call targets seen by the emulator. **[Read]** verbatim list in
  [USENIX 1997](https://www.usenix.org/legacy/publications/library/proceedings/usenix-nt97/full_papers/chernoff/chernoff.pdf) section 5: "addresses which are the targets of CALL instructions", "source address,
  target address pairs for indirect jumps", and addresses of instructions which make unaligned references
  to memory. The profile is written to a file when the image is unloaded or the application exits. —
  [Chernoff et al., IEEE Micro 18(2), 1998 (Stanford copy)](https://web.stanford.edu/class/cs343/resources/fx32.pdf);
  also [Real World Tech, "Wolves in CISC Clothing" (secondary)](https://www.realworldtech.com/x86-translation/2/)
- FX!32: the translator runs in the background, not while the program runs, so it "can use computationally
  intensive algorithms to improve the quality of the generated code". **[Read]** the same sentence is in
  [USENIX 1997](https://www.usenix.org/legacy/publications/library/proceedings/usenix-nt97/full_papers/chernoff/chernoff.pdf) section 1; the DTJ article itself was not reachable. —
  [Hookway & Herdeg, Digital Technical Journal 9(1), 1997](https://www.zx.net.nz/mirror/digital/DTJ/www.hpl.hp.com/hpjournal/dtj/vol9num1/vol9num1art1.pdf)
- BinRec (EuroSys 2020): "lifts dynamic traces of a binary to a compiler-level IR and lowers the IR back to a
  'recovered' binary"; described by its authors as heuristic-free. The recovered binary "only supports code
  paths for which all control flow edges are present in the code path observed during lifting". New traces
  are merged with existing ones. —
  [Altinay et al., EuroSys 2020](https://people.cs.kuleuven.be/~stijn.volckaert/papers/2020_EuroSys_BinRec.pdf)
  **[Read]** [VUSec copy of the same paper](https://download.vusec.net/papers/binrec_eurosys20.pdf), abstract and section 1. Details, sections 3.2-3.3 and
  4: the recorder is S2E (QEMU plus KLEE), so the captured unit is the executed basic block, lifted to LLVM
  IR as it runs; BinRec records "which instructions were executed, where the function boundaries are, and
  the observed targets of each branch instruction". Traces from N runs are merged into "a single LLVM
  module"; "The code of the combined program is the union of all basic blocks observed", and each branch's
  allowed targets are the union of its observed targets (path-insensitive on purpose: a path-sensitive
  version "would have a code size explosion"). Entry points from outside (callbacks) are only those
  observed being invoked; "Creating many entry points to recovered code is deleterious to performance, as
  it increases code size and forces variables to be stored and reloaded."
- Rosetta 2: "Rosetta 2 translates the entire text segment of the binary from x86 to ARM up-front", each
  instruction translated once, staying close to one ARM instruction per x86 instruction. **[Read]** sections
  "Ahead-of-time translation" and "Usually one-to-one translation": "It also supports just-in-time (JIT)
  translation, but that is used relatively rarely"; NOPs are dropped; the author says his view is "mostly
  based on reading the ahead-of-time translated code, and making inferences about the runtime from that". —
  [Dougall Johnson, "Why is Rosetta 2 fast?", 2022 (secondary: reverse engineering, not Apple)](https://dougallj.wordpress.com/2022/11/09/why-is-rosetta-2-fast/)
- Rosetta 2 mechanics: a daemon (oahd) checks for an AOT file for the x86-64 binary and, if none exists, runs
  oahd-helper, which translates x86-64 code to arm64 and saves it as an AOT file; the runtime maps the AOT
  file segment by segment. —
  [FFRI Project Champollion, part 1 (secondary: reverse engineering)](https://ffri.github.io/ProjectChampollion/part1/);
  [part 2](https://ffri.github.io/ProjectChampollion/part2/)
- Multiverse (NDSS 2018), "Superset Disassembly: Statically Rewriting x86 Binaries Without Heuristics":
  disassembles at every byte offset so that "any valid offset an indirect jump could target is treated as
  real code". **[Read]** [NDSS 2018 paper](https://www.ndss-symposium.org/wp-content/uploads/2018/02/ndss2018_05A-4_Bauman_paper.pdf), sections II-III: 32-bit x86 ELF; the disassembler starts at
  every byte offset and stops a sequence when it reaches an offset already disassembled (then emits a jmp to
  it) or an invalid encoding; the original text is kept as non-executable data for reads such as jump
  tables. —
  [Bauman, Lin, Hamlen, NDSS 2018 (ResearchGate record)](https://www.researchgate.net/publication/323249543_Superset_Disassembly_Statically_Rewriting_x86_Binaries_Without_Heuristics);
  characterization quoted from [a 2025 follow-up paper (secondary)](https://arxiv.org/html/2506.09426v1)
- McSema / Remill: "Control flow recovery is performed using the mcsema-disass tool, which relies on IDA Pro
  to disassemble a binary file and produce a control flow graph"; Remill covers instruction semantics only.
  In Remill each lifted basic block becomes an LLVM function taking the State pointer, the block's entry PC
  and an opaque Memory pointer. —
  [McSema repository](https://github.com/lifting-bits/mcsema);
  [Remill, LIFE_OF_AN_INSTRUCTION.md](https://github.com/lifting-bits/remill/blob/master/docs/LIFE_OF_AN_INSTRUCTION.md)
- rev.ng: built on QEMU (front end) and LLVM; handles all CPU architectures QEMU supports ("22+"). The 2019
  work adds *function isolation*: "Each function is cloned, isolated and disentangled from the rest of the
  executable code", giving an isolated realm and a non-isolated realm. The authors state the technique works
  "independently from the quality of the functions boundaries detection". **[Read]** abstract and sections
  I-III. QEMU is used as a library to lift each basic block to tiny code, which is then translated to LLVM
  IR. Before isolation all blocks are in "a single LLVM function known as root". Isolation clones each
  detected function's blocks into its own LLVM function (a block claimed by several functions is cloned
  into each); inside clones, returns become LLVM `ret` and calls become LLVM `call`. —
  [Gussoni, Di Federico, Fezzardi, Agosta, BAR 2019](https://www.ndss-symposium.org/wp-content/uploads/bar2019_93_Gussoni_paper.pdf)
- RetDec (Avast): recursive-traversal decoding into LLVM IR with a priority queue that takes "control flow
  targets, entry point, debug, symbols first". —
  [Křoustek & Matula, Pass the SALT 2018 slides](https://2018.pass-the-salt.org/files/talks/04-retdec.pdf);
  [decoder.cpp](https://github.com/avast/retdec/blob/master/src/bin2llvmir/optimizations/decoder/decoder.cpp)
- llvm-mctoll (LCTES 2019, WIP paper, Yadavalli & Smith): a static raiser of Arm32 and x64 binaries to LLVM
  IR, function by function; the project page says x86-64 support is the more mature and that Windows, OS X
  and C++ binaries are not yet handled. —
  [ACM DL](https://dl.acm.org/doi/10.1145/3316482.3326354); [repository](https://github.com/microsoft/llvm-mctoll)
- Lasagne (PLDI 2022): "implemented on top of Microsoft's mctoll binary lifting tool and the LLVM compiler
  framework"; so it inherits mctoll's function-level static lifting. —
  [Rocha et al., PLDI 2022](https://dl.acm.org/doi/pdf/10.1145/3519939.3523719)
- SecondWrite (EuroSys 2013): x86 to LLVM IR without symbol, relocation or debug information; it
  "speculatively" disassembles unknown portions of the binary and uses "binary characterization" to bound
  the guesses. —
  [Anand et al., EuroSys 2013](https://terpconnect.umd.edu/~barua/anand-EUROSYS-2013.pdf)
- LLBT (CASES 2012; TECS 2014 extended version): static translator that lifts ARM binaries to LLVM IR and
  retargets to x86, x86-64, ARM, MIPS. —
  [Shen et al., "A Retargetable Static Binary Translator for the ARM Architecture", ACM TECS 2014](https://dl.acm.org/doi/pdf/10.1145/2629335)
- Reassembleable disassembly (Uroboros 2015, Ramblr 2017, Ddisasm 2020) does not lift to an IR: it produces
  assembly that can be reassembled, so the "unit" is the whole section and the hard step is symbolization
  (deciding which constants are addresses). "The successful operation of Uroboros depends on the perfect
  execution of its symbolization step." —
  [Wang, Wang, Wu, USENIX Security 2015](https://www.cse.ust.hk/~shuaiw/papers/uroboros.pdf);
  [Ramblr, NDSS 2017](https://sefcom.asu.edu/publications/ramblr-making-reassembly-great-again-ndss2017.pdf);
  [Flores-Montoya & Schulte, "Datalog Disassembly", USENIX Security 2020](https://arxiv.org/pdf/1906.03969v4)

### Inferences
- The reader's design (lift coverage-recorded straight-line regions, keep a JIT for the rest) sits in the
  FX!32 / BinRec group. Both of those systems took entry points from execution records and neither tried to
  discover unexecuted code statically; that is the precedent for not attempting 65816 static discovery.
- The whole-text approach (Rosetta 2, Multiverse) is not available for 65816 code as-is: instruction length
  depends on the M and X flag state, so each byte offset has up to four decodings, and bank-switched ROM is
  mixed with data. A superset translation would multiply code size by offsets times flag states. (My
  inference; no source addresses 65816.)
- Remill's "one LLVM function per basic block, uniform signature" and rev.ng's "one root function plus
  isolated clones" are two ends of a range; the reader's "straight-line region" unit is between a block and a
  trace.

### Gaps
- UQBT's translation unit and entry-point policy: not seen in any excerpt. Recalled, not verified: UQBT
  (Cifuentes & Van Emmerik, IEEE Computer 33(3), 2000) decodes procedures by recursive traversal from the
  binary's entry point and symbols, raises RTLs to a higher-level form (HRTL) with procedure abstraction
  recovery, and emitted low-level C as one of its back ends. Check
  [the Computer 2000 article record](https://www.researchgate.net/publication/2955218_UQBT_Adaptable_binary_translation_at_low_cost).
- FX!32's exact unit: **[Read; resolved]** confirmed from the USENIX 1997 paper section 6, now under Cited
  Findings above ("routines" made of "regions", entries from profile call targets). The DTJ article was
  not reachable.
- BinRec's trace recorder: **[Read; partly corrected]** S2E confirmed ([EuroSys 2020](https://download.vusec.net/papers/binrec_eurosys20.pdf), section 4:
  "Our dynamic lifting engine is built on top of S2E"). The paper says the captured code is merged "into a
  single LLVM module"; "one function" is not stated there and stays unverified (it may be true of the
  implementation).
- HQEMU and HERMES: only HQEMU was seen, as "a trace-based dynamic binary translator that combines QEMU's
  translator with an LLVM-based optimizer" (from the LLBT paper). Nothing was retrieved on HERMES.

## 2. How are indirect jumps resolved, and what happens at run time when a target was not predicted?

### Takeaway
Every system that stays correct keeps some run-time route for an unpredicted target: re-enter an emulator
(FX!32), a control-flow-miss handler that falls back to the original code or lifts more (BinRec), unwind
into a slower catch-all copy (rev.ng), an address-mapping table over all possible targets (LLBT,
Multiverse), or a partial table backed by a JIT (Rosetta 2; corrected in the verification pass). Purely static lifters without such a route (McSema, mctoll,
RetDec) depend on jump-table recovery and fail or miscompile when it is wrong.

### Cited Findings
- FX!32: the profile supplies the possible targets of each indirect jump seen during emulation; translated
  code re-enters the emulator when "the target of a translated indirect jump was unknown at translation
  time"; the emulator also remains to run code the translator has not handled, such as code generated at
  run time. **[Unverified: DTJ not reachable.]** The USENIX 1997 paper supports only the last part,
  **[Read]** section 5: the emulator is "a backup for translated code. In general it is impossible to
  statically determine all the code that can ever be executed by an application, especially for
  applications which generate code 'on the fly.'" It does not describe the re-entry path. —
  [Hookway & Herdeg, DTJ 1997 (VSI copy of the issue)](https://vmssoftware.com/docs/dtj-v09-01-1997.pdf)
- FX!32 returns: the emulator uses shadow-stack information to decide when it may go back to translated
  code on a return instruction; this is done only when the emulator knows the return address is valid.
  **[Unverified: DTJ not reachable; the USENIX 1997 paper does not mention a shadow stack.]** —
  [same DTJ issue](https://vmssoftware.com/docs/dtj-v09-01-1997.pdf)
- FX!32: the USENIX paper names emulation overhead for indirect branches, and translation overhead for
  rarely executed code, as the main costs. **[Corrected: not in the USENIX paper.]** I read the whole paper
  and found no such statement; the excerpt probably came from another FX!32 text. Treat as unverified. —
  [Chernoff & Hookway, USENIX NT 1997](https://www.usenix.org/legacy/publications/library/proceedings/usenix-nt97/full_papers/chernoff/chernoff.pdf)
- BinRec: "A control flow miss occurs when the recovered binary diverges the control flow to code that was
  not covered during lifting." Miss handlers are configurable: "The handler may be configured to disallow or
  ignore an unknown control flow transfer, or to incrementally recover the binary with the newly found code
  path." Incremental lifting captures a new trace for the missed edge and merges it. —
  [Altinay et al., EuroSys 2020](https://people.cs.kuleuven.be/~stijn.volckaert/papers/2020_EuroSys_BinRec.pdf)
  **[Read]** [same paper, VUSec copy](https://download.vusec.net/papers/binrec_eurosys20.pdf), sections 3.1 and 3.5. Section 3.5 names the handlers: the
  *log* handler "logs the instruction pointer value that is missing from the recovered binary, and then
  aborts execution"; the *fallback* handler (see next item); the *incremental lifting* handler feeds logged
  addresses back to the lifting engine "in an asynchronous background process" and a new binary is built
  (the prototype "lifts instructions until the next conditional control-flow transfer"; one cycle for bzip2
  took about 140 s, section 5.3). The handler can also be "optimized out completely" when coverage is
  believed complete, which lets the compiler prune the branch.
- BinRec indirect transfers and returns, **[Read]** sections 3.3.1 and 6.1: "we determine the address that
  original code would jump to, then use that address as a key to look up the recovered code target. This is
  represented as a switch table in LLVM IR" holding only the observed targets; the switches are lowered to
  "trees of compare and direct jump instructions". Returns are treated the same way: "The original return
  instruction is emulated using a switch statement" on the emulated return address, and a target that is
  not "one of the traced return sites" takes the error case. Median number of allowed targets per indirect
  branch/call on SPEC is about 3 (Table 3).
- BinRec fallback (earlier workshop paper): the fallback handler diverts execution from recovered code into
  the original code of the input binary, at the corresponding instruction; this is only available when the
  original and recovered binaries are for the same architecture. The authors expect fallbacks to be
  infrequent when tracing is done well. **[Read; attribution widened]** the EuroSys 2020 paper states the
  same in section 3.5 ([VUSec copy](https://download.vusec.net/papers/binrec_eurosys20.pdf)): the fallback handler marshals "the emulated CPU state in the
  recovered code into the physical state of the original binary" and jumps there; "only available when the
  original binary and recovered binary target the same architecture"; "the fallback code is not expected
  to be on the hot path". The FEAST paper itself was not re-read. —
  [Kroes et al., FEAST 2018](https://people.cs.kuleuven.be/~stijn.volckaert/papers/2018_FEAST_BinRec.pdf)
- rev.ng function isolation: "a mechanism based on stack unwinding allows seamless transition between the
  two realms when an isolated function unexpectedly jumps to an unforeseen target". Exceptions raised during
  SPECint 2006 runs: perlbench 8,444, gcc 329,261, omnetpp 2, xalancbmk 26,905; some attributed to
  setjmp-related functions. **[Read]** counts confirmed in section IV (the other 8 of 12 benchmarks raised
  none; "In several cases these exceptions were caused by the complementary functions setjmp and longjmp").
  Mechanism, section III-C: each function entry in `root` becomes a trampoline that calls the isolated
  function with an LLVM `invoke`; an isolated function that cannot continue calls `_Unwind_RaiseException`
  (libgcc, the ELF `.eh_frame` machinery used for C++ exceptions); the native stack is unwound to the last
  `invoke` in `root`, whose catch block jumps to `root`'s dispatcher. This is safe because the native stack
  holds nothing of the guest program: the guest stack is a separate emulated one (section II-A). Exits from
  an isolated function (section III-B): return; direct call; indirect call or indirect jump through a
  *function dispatcher* (a switch over function entry addresses only, default case throws); direct jump to
  another function's entry (emitted as a call, i.e. a tail call); direct jump to a non-entry address
  (throws); and a *bad return address* check after every call (throws if the callee did not return to the
  fall-through address). —
  [Gussoni et al., BAR 2019](https://www.ndss-symposium.org/wp-content/uploads/bar2019_93_Gussoni_paper.pdf)
- Rosetta 2 returns: it "takes advantage of this by rewriting x86 CALL and RET instructions to ARM BL and
  RET instructions", saving the expected x86 return address and the matching translated target on a separate
  stack and validating on return, so the ARM return predictor keeps working. **[Read]** section "Return
  address prediction": "saving the expected x86 return-address and the corresponding translated jump target
  on a special stack when calling, and validating them when returning". The guest's own stack still gets the
  x86 return address ("as well as the architectural loads/stores and stack-pointer adjustments"). The post
  notes the Dolphin emulator uses the same trick. —
  [Johnson 2022 (secondary)](https://dougallj.wordpress.com/2022/11/09/why-is-rosetta-2-fast/)
- Rosetta 2 indirect jumps and calls, **[Read; corrects the earlier recalled claim]** section "Usually
  one-to-one translation": "the runtime will look up the corresponding translated instruction, and branch
  there. This uses an x86 to ARM lookup table that contains all function starts, and other basic blocks that
  are otherwise not referenced. If it misses this, for example while handling a switch-statement, it can
  fall back to the JIT." The author's correction note says the tables do *not* make every instruction an
  entry point: "I believe this is an optimisation to keep the lookup size small." "Branch target results
  are cached in a hash-map"; in one binary the x86-to-ARM mapping "used a two-level binary search". —
  [Johnson 2022 (secondary)](https://dougallj.wordpress.com/2022/11/09/why-is-rosetta-2-fast/)
- Rosetta 2 fallback: static translation cached through oahd_helper where possible, JIT for the rest. —
  [kernelkennel blog (secondary, low authority)](https://kernelkennel.com/blog/summercon2026-rosetta/);
  [Wikipedia, "Rosetta (software)" (secondary)](https://en.wikipedia.org/wiki/Rosetta_(software))
- LLBT: "to handle indirect branches, LLBT prepares an Address Mapping Table (AMT) that maps each source
  address of an indirect branch to its translated destination"; it credits Cifuentes and Van Emmerik for
  jump-table recovery. —
  [Shen et al., ACM TECS 2014](https://dl.acm.org/doi/pdf/10.1145/2629335)
- UQBT: jump tables are recovered by slicing: "Slicing is used to determine the instructions that affect the
  computation of the indirect jump and determine the jump table." For indirect register jumps that are not
  analysed statically, UQBT relies on a run-time interpreter. —
  [Cifuentes & Van Emmerik, "Recovery of jump table case statements from binary code", Science of Computer Programming 40, 2001](https://www.sciencedirect.com/science/article/pii/S0167642301000144/pdf?md5=ed116622d77cdb914fb644cad3604bb3&pid=1-s2.0-S0167642301000144-main.pdf);
  interpreter statement from [Ung & Cifuentes, "Machine-Adaptable Dynamic Binary Translation", 2000](https://courses.cs.vt.edu/~cs5204/fall07-kafura/Papers/Virtualization/Binary-Translation.pdf)
- Multiverse: a global mapping table from old addresses to new ones, about 4 MB, consulted for indirect
  transfers. **[Corrected]** per the [NDSS 2018 paper](https://www.ndss-symposium.org/wp-content/uploads/2018/02/ndss2018_05A-4_Bauman_paper.pdf), sections III-C, III-D, IV and VI: each rewritten
  module has a *local* mapping with one 4-byte new-text offset per byte of the old text (0xffffffff for
  offsets that do not decode), "always 4 times larger than the original" text; the "slightly more than 4MB"
  *global* mapping is page-granular and only finds the local lookup function of the module that owns an
  address. Every indirect jmp/call and every `ret` is rewritten to call the lookup at run time; every call
  pushes the *old* return address so that position-independent code and data reads keep working. An invalid
  target jumps to a `hlt`. —
  [Chinese-language reading summary of the NDSS 2018 paper (secondary)](https://scubsrgroup.github.io/BinaryDatabase/Paper/ReverseEngineering/papers/Superset-Disassembly-Statically-Rewriting-X86-Binaries-Without-Heuristics-Disassembly.html)
- SecondWrite: "a call translator is inserted at every indirect call" (run-time translation of original
  code addresses to rewritten ones). —
  [Anand et al., EuroSys 2013](https://terpconnect.umd.edu/~barua/anand-EUROSYS-2013.pdf)
- Remill: indirect control flow is expressed as calls to declared-but-unimplemented intrinsics
  (`__remill_jump`, `__remill_function_call`, ...), which the downstream tool must give a meaning. —
  [Remill docs](https://github.com/lifting-bits/remill/blob/master/docs/LIFE_OF_AN_INSTRUCTION.md);
  [DeepWiki summary of remill (secondary)](https://deepwiki.com/lifting-bits/remill)
- McSema: indirect-jump recovery depends on the external disassembler's jump-table detection; an issue
  reports a crash in `get_jump_table` while lifting jump tables with IDA. —
  [McSema issue #603](https://github.com/lifting-bits/mcsema/issues/603)
- BinRec's authors report lifting code patterns in optimized SPEC CPU2006 binaries that both McSema and
  rev.ng failed to lift. — [Altinay et al., EuroSys 2020](https://ics.uci.edu/~dabrowsa/altinaydabrowski-eurosys20-binrec.pdf)
  **[Read]** [VUSec copy](https://download.vusec.net/papers/binrec_eurosys20.pdf), section 5.1 and Table 1: McSema (snapshot of 2019-07-25) produced correct
  binaries for 4 of 12 benchmarks at -O0 (bzip2 2.84x, mcf 2.31x, sjeng 3.43x, libquantum 2.07x) and 2 at -O3
  (mcf 1.41x, libquantum 1.04x); one McSema failure was an integer loop bound in libjpeg rewritten as if it
  were a code pointer. With rev.ng the authors got only mcf to run correctly on dynamically linked
  binaries; the rev.ng column of Table 1 is copied from the BAR 2019 paper (geomean 2.25x).

### Inferences
- The mechanisms form a short list the reader can choose from: (a) inline compare against the recorded
  targets, then fall to the JIT or interpreter (FX!32, BinRec; Rosetta 2 is close to this, with a table of
  function starts and otherwise-unreferenced blocks and the JIT on a miss); (b) a full address-to-code table
  (LLBT, Multiverse; MirrorBall 2026, see section 4); (c) assume the common case and repair by unwinding
  (rev.ng). [Rosetta 2 moved from (b) to (a) in the verification pass.] With 8 MB of RAM a
  full table over a multi-megabyte ROM is costly, so (a) with the existing JIT as the miss handler is the
  fitting one. This matches what the reader already does.
- Altered return addresses: three treatments appear. FX!32 and Rosetta 2 pair calls with returns through a
  shadow stack and check the guest return address before using the fast path (Rosetta 2 read first-hand;
  FX!32's shadow stack still unverified); rev.ng emits a native return but also checks, after each call,
  that the guest return target equals the fall-through address, and unwinds if not (corrected: it is a
  guarded form, not an assumption); BinRec treats a return as an indirect jump whose observed targets are
  the only allowed ones (confirmed, section 6.1); Multiverse and MirrorBall send every return through the
  table lookup. For hand-written 65816 code that pushes addresses and executes
  RTS/RTL as a computed jump, the guarded form (check the guest return address, else dispatch) is the only
  one that stays exact. (Inference.)
- The rev.ng exception counts show that "rare" depends on the program: gcc took 329,261 unwinds. A cheap
  miss path matters more than a low miss count.

### Gaps
- Rosetta 2's exact indirect-branch lookup: **[Read; corrected]** now under Cited Findings. The recalled
  claim that every x86 instruction has a table entry was wrong (the author retracted it); the table covers
  function starts and otherwise-unreferenced blocks, with the JIT on a miss. On the JIT the post says only
  that JIT translation time "is critical to the performance of applications that use JIT compilers"; how
  writes to already-translated code are detected is not described. **[Unverified]**; check
  [Project Champollion](https://ffri.github.io/ProjectChampollion/).
- mctoll / Lasagne / RetDec behaviour on an unresolved indirect jump: no excerpt. My expectation (not
  verified) is that mctoll raises recognized jump tables to `switch` and rejects or mis-raises others, and
  that RetDec output is for reading, not for re-execution.
- Whether BinRec's default in the evaluated configuration was fallback or abort: **[Read; still open]** the
  paper does not say which handler was active for Table 1. The introduction calls the measured binaries
  "hardened with control flow integrity", and section 6.1 describes the switch's error case as aborting,
  which suggests the log/abort handler, but this is my reading, not a statement in the paper.
- mctoll / Lasagne / RetDec / UQBT: **[Unverified]** no primary text reachable in the verification pass.
- HQEMU's and HERMES's indirect-branch handling: nothing retrieved.

## 3. How is CPU state (registers, flags) represented in the lifted code, and when is it written back?

### Takeaway
Lifters built on an emulator front end (rev.ng and BinRec on QEMU, Remill) start with guest state in memory
(globals or a State struct) and depend on later passes to promote it to SSA values; translators designed for
speed (FX!32, Rosetta 2) map guest registers to host registers directly and compute flags only when needed.
The write-back rules, read first-hand in the verification pass: BinRec and MirrorBall copy guest state to
host state only at calls into native code (and at the fallback handler); rev.ng keeps it in globals
throughout; FX!32 stores to its CONTEXT only what must survive calls to other parts of the system; Rosetta 2
never needs to, because every guest register lives in a host register and state is canonical between
instructions.

### Cited Findings
- Remill: two abstractions, the State structure and the Memory pointer; "all control-flow intrinsics and
  lifted basic block functions share the same argument structure" (State pointer, PC, Memory pointer). State
  is passed by pointer and accessed through loads and stores. —
  [Remill docs](https://github.com/lifting-bits/remill/blob/master/docs/LIFE_OF_AN_INSTRUCTION.md)
- A downstream tool built on Remill replaces the State struct with promoted SSA values and lowers
  `__remill_function_call`, `__remill_function_return` and `__remill_jump` to native calls and branches
  before recovering the CFG. — [omill README (third-party project)](https://github.com/binsnake/omill)
- FX!32, **[Read]** [USENIX 1997](https://www.usenix.org/legacy/publications/library/proceedings/usenix-nt97/full_papers/chernoff/chernoff.pdf) section 5 (was "recalled" in Gaps): "the state of the x86
  processor is kept partially in Alpha registers and partially in a per-thread data structure called the
  CONTEXT"; "x86 integer registers are permanently mapped to Alpha registers and the state of the x86
  condition codes is maintained in Alpha registers during execution of x86 code. Any part of the x86 state
  which must be maintained across calls to other parts of the system (for example on calls to Alpha APIs)
  is stored in the CONTEXT." Section 10: the NT Debug API is not supported because it "would require that
  the x86 state could be re-materialized after every x86 instruction, severely limiting optimizations".
- BinRec, **[Read]** [EuroSys 2020](https://download.vusec.net/papers/binrec_eurosys20.pdf) sections 3.3 and 4.2 (was "recalled" in Gaps): "S2E
  represents all instructions as modifications to a struct which stores the complete state of the original
  binary. This hinders existing LLVM passes"; BinRec turns registers, stack and memory into IR objects
  (globals), giving "two stacks and register sets": the native stack for "register spills and return
  addresses" and an emulated stack and register set for the original program's data. "The emulated state
  cannot be fully optimized into native state due to the lack of semantic information about the size and
  lifetime of stack allocations." Guest state is marshalled into real registers (up to "the full register
  set, including the stack pointer") before each external library call and reloaded after; with a known
  signature only the registers actually used are copied; the same stubs serve callback entry and exit.
  The guest PC is emulated and is the switch key for indirect transfers (section 6.1).
- rev.ng, **[Read]** [BAR 2019](https://www.ndss-symposium.org/wp-content/uploads/bar2019_93_Gussoni_paper.pdf) section II-A (was "recalled" in Gaps): "each part of the CPU
  state, such as registers, are represented as global variables, known as the CPU State Variables (CSV)
  ... The translated code reads and writes them with load and store operations." The guest PC is a CSV; the
  dispatcher is "a switch statement on the program counter". Two stacks, as in BinRec. **[Corrected]** the
  paper does *not* promote CSVs in isolated functions: "promoting the global variables representing the CSV
  to local variables" is future work (section V).
- MirrorBall (2026), **[Read]** [arXiv 2609.16423](https://arxiv.org/pdf/2609.16423) sections 4, 8.4, 9: same QEMU/S2E front end;
  registers, PC, EFLAGS and SIMD state are thread-local globals. The authors measure that this model is "the
  single largest source of the runtime overhead": two benchmarks with zero indirect dispatches still run
  1.89x and 5.13x slower, because "the unmodified optimization pipeline cannot promote them to SSA values
  across basic-block boundaries".
- Rosetta 2: uses the ARM flag-manipulation extensions (FEAT_FlagM, FEAT_FlagM2) to reproduce x86 flag
  behaviour, and avoids computing flags that are unused; it merges prologue/epilogue code, pairs loads and
  stores and delays stack-pointer updates. **[Read]** sections "ARM flag-manipulation extensions", "Unused
  flag optimisation", "Prologue/epilogue combining" and "Usually one-to-one translation". Details: Rosetta
  "guarantees that the state will be canonical between each instruction" (for precise exceptions and
  debugging), which "almost entirely prevents inter-instruction optimisations"; the only two are unused-flag
  elimination ("if they are not used before being overwritten on every path from a flag-setting
  instruction") and prologue/epilogue combining. All guest registers are held in host registers, possible
  because x86-64 has half as many registers as ARM64. The carry flag is stored inverted as the canonical
  form because subtraction/compare is the common producer. With unused-flag elimination "the vast majority
  of flag-setting x86 instructions can be translated to non-flag-setting ARM instructions". PF and AF are
  computed by an undocumented Apple CPU extension; in Linux VMs they are computed in software. —
  [Johnson 2022 (secondary)](https://dougallj.wordpress.com/2022/11/09/why-is-rosetta-2-fast/)
- Rosetta 2 and memory ordering: forum commentary says Apple's CPUs enable x86-style total store ordering
  only for Rosetta processes. **[Read; narrowed]** Johnson's post, section "Total store ordering (TSO)", says
  the M1 has "hardware support for TSO ... which, when enabled, gives regular ARM load-and-store instructions
  the same ordering guarantees" as x86. "Only for Rosetta processes" is not in the post; the forum thread
  (read) discusses TSO as a switchable mode but is not a source for the per-process detail. —
  [Hacker News discussion of the post (secondary, forum)](https://news.ycombinator.com/item?id=33533132)
- Lasagne: has a concurrency model for its IR with proved mappings to x86 and Arm; "The memory ordering is
  preserved by introducing fences in the translated code"; an IR refinement stage after lifting reduces the
  number of fences needed. — [Rocha et al., PLDI 2022](https://dl.acm.org/doi/pdf/10.1145/3519939.3523719)
- SecondWrite: tracks the x87 floating-point stack with a symbolic value per indirect and external call for
  the change in stack height; companion work recovers variables and data types from the stack frame. —
  [Anand et al., EuroSys 2013](https://terpconnect.umd.edu/~barua/anand-EUROSYS-2013.pdf);
  [ElWazeer et al., PLDI 2013](https://terpconnect.umd.edu/~barua/elwazeer-PLDI-2013.pdf)
- LLBT: performs LLVM optimizations and global register work offline, which the authors give as its
  advantage over HQEMU's run-time translation. — [Shen et al., ACM TECS 2014](https://dl.acm.org/doi/pdf/10.1145/2629335)

### Inferences
- The recurring cost in emulator-derived lifters is that guest registers live in memory across every unit
  boundary. rev.ng's function isolation and BinRec's merged single function both exist to enlarge the scope
  in which LLVM can keep state in SSA form. For a C-emitting recompiler the equivalent is: state in C locals
  inside a region, written back to the shared struct only at exits, calls into the runtime, and points where
  the fallback may take over.
- Unused-flag elimination is named explicitly for Rosetta 2 and is implied for the others via LLVM dead-store
  elimination once flags are SSA values. On the 65816 nearly every instruction sets N and Z, so this is
  likely the largest single saving available. (Inference from the pattern, not a measured claim.)

### Gaps
- rev.ng's representation: **[Read; one part corrected, one part still unverified]** CSVs as globals, the
  single `root` function and the PC-switch dispatcher are confirmed (BAR 2019 section II-A; now under Cited
  Findings). Corrected: CSV promotion in isolated functions is future work, not done. Still unverified: that
  QEMU helper functions are lifted and analysed for the CSVs they touch (not in the BAR paper; the CC 2017
  paper was not reachable). Original note: guest registers are LLVM global variables called CPU
  State Variables (CSVs), QEMU helper functions are lifted and analysed to see which CSVs they touch, and
  the non-isolated code is one large `root` function with a dispatcher switch on the program counter. In
  isolated functions the compiler can promote CSVs. Check
  [the BAR 2019 paper](https://www.ndss-symposium.org/wp-content/uploads/bar2019_93_Gussoni_paper.pdf) and
  [Di Federico, Payer, Agosta, CC 2017](https://www.nebelwelt.net/files/17CC.pdf).
- BinRec's representation: **[Read; corrected]** now under Cited Findings. Confirmed: state as IR globals,
  a "deinstrumentation" component that removes the emulator's run-time dependencies before LLVM
  optimization. Corrected: the guest stack is *not* the real stack; there are two stacks, and guest state
  is copied to real registers (including the stack pointer) only around external calls. Not stated in the
  paper: that the PC "is only materialised where needed".
- FX!32's register mapping: **[Read]** permanent mapping of x86 integer registers and condition-code state
  to Alpha registers is confirmed for the emulator (USENIX 1997 section 5; now under Cited Findings).
  **[Unverified]** that translated code uses the same mapping, and any lazy condition-code scheme: the
  USENIX paper does not say; check the DTJ article.
- McSema's write-back rule (State struct synchronised around calls to native code): not retrieved.

## 4. Which use recorded executions rather than static analysis, and what do they do for paths never seen?

### Takeaway
FX!32 and BinRec are the two recorded-execution systems in the list. FX!32 keeps its emulator permanently
and grows the profile on each run, re-translating in the background; BinRec offers a miss handler with
three policies (refuse, fall back to the original binary, lift incrementally). The others are static;
Rosetta 2 is static-first with a JIT.

### Cited Findings
- FX!32: profile data is generated only when the emulator runs code that has not been translated, so growth
  of the profile signals that new parts of the program ran (and is the cue for further translation).
  **[Unverified: DTJ not reachable.]** The USENIX 1997 paper says only (section 5, read): the profile is
  written when an image is unloaded, and "The server will process this profile and may invoke the
  translator to create a new translation of the image." —
  [Hookway & Herdeg, DTJ 1997](https://vmssoftware.com/docs/dtj-v09-01-1997.pdf)
- FX!32: the emulator is always present for untranslated code, including run-time-generated code. —
  [same](https://vmssoftware.com/docs/dtj-v09-01-1997.pdf)
- BinRec: recovered binaries support only observed paths; the miss handler is modelled on a page-fault
  handler and can refuse, ignore, or incrementally recover; "the recovered binary can be continuously
  updated". — [Altinay et al., EuroSys 2020](https://people.cs.kuleuven.be/~stijn.volckaert/papers/2020_EuroSys_BinRec.pdf)
  **[Read]** [VUSec copy](https://download.vusec.net/papers/binrec_eurosys20.pdf) sections 1 and 3.5. Also read, section 3.2: how the authors raise
  coverage: a test corpus, fuzzer inputs, concolic execution (which "become[s] untenable on programs with
  cryptography or hashing"), and deliberately varying *implicit* inputs (ASLR on, environment string lengths
  changed) because control flow in the Perl interpreter depended on the alignment of argv strings. A trace
  "is a stable artifact on disk that can be copied, shared, and reused".
- BinRec use of the restriction as a feature: the first BinRec paper presents trace-limited recovery as
  attack-surface reduction (unobserved code is simply absent). —
  [Kroes et al., FEAST 2018](https://dl.acm.org/doi/pdf/10.1145/3273045.3273050)
- A later paper characterises BinRec as having very high lifting overhead, especially when concolic
  execution is used to raise coverage. — [LeanBin, arXiv 2406.16162 (secondary)](https://arxiv.org/pdf/2406.16162)
- BinRec prototype limits: single-threaded 32-bit x86 Linux binaries. —
  [Altinay et al., EuroSys 2020](https://people.cs.kuleuven.be/~stijn.volckaert/papers/2020_EuroSys_BinRec.pdf)
  **[Read]** [VUSec copy](https://download.vusec.net/papers/binrec_eurosys20.pdf) sections 4 and 7. Also: "We did not implement handling of self-modifying
  code. To support it, we would need to add 'version labels' to each recovered code address"; floating
  point is emulated with integer code (inherited from S2E), so only SPEC CINT was measured.
- BinRec lifting cost, **[Read]** section 5.4, Table 2: tracing a SPEC reference input took a geometric
  mean of 178,480 s (-O0 inputs) and 138,379 s (-O3) per benchmark, against 371 s / 320 s for McSema's
  static lifting; the authors say a faster tracer (Pin, KVM, Intel PT) could replace S2E.
- MirrorBall, "No Bit Left Behind" (Huang, Chen, Baron, Franz; UC Irvine, the BinRec group), **[Read]**
  [arXiv 2609.16423v1, 14 Sep 2026](https://arxiv.org/pdf/2609.16423), whole paper. Method: fully static x86-64 ELF to LLVM IR with *no*
  run-time translator. Every byte offset of every executable section is decoded; each offset that starts a
  valid sequence becomes a candidate basic block (ending at jmp, call or ret) lifted by the S2E/QEMU front
  end into its own LLVM function. Direct branches become calls to the target block's function; every
  indirect jump, indirect call and every `ret` goes through one `dispatch_indirect` table over all surviving
  offsets (a `ret` cannot be a native return because the callee may have rewritten the emulated return
  address). All inter-block calls are `musttail` so the native stack does not grow. ELF symbols are used
  only as a performance hint to fold blocks reachable by direct edges into larger functions; a wrong hint
  costs speed, never correctness. The original binary is embedded as read-only data. Callbacks from native
  libraries: a trampoline exists for every superset block; unknown callback pointers are caught by making
  the old code segment non-executable and handling SIGSEGV. Results on SPECint 2006 (all 12 run their
  reference workloads correctly): basic-block count grows 19.3x to 155.4x (mean 49.6x); on-disk size grows
  9.3x to 491.7x (mean 73.5x, e.g. gcc 9.53 MiB to 503 MiB); same-ISA run time is 1.89x to 5.31x native
  (mean 3.74x); x86-64 to AArch64 is 6.64x mean on nine benchmarks and 12.33x on all twelve (three had to
  be compiled as split modules). Excluded: self-modifying or run-time-generated code ("a permanent
  limitation of the approach"), multithreading, C++ exception unwinding. The authors present it as "a
  deliberate negative result": they "do not think brute-force lifting, as built here, is the right
  engineering choice for a production deployment today", and for cross-ISA use it is slower than existing
  dynamic translators.
- Rosetta 2: AOT translation at install or first launch; a JIT for what static translation cannot cover. —
  [Wikipedia (secondary)](https://en.wikipedia.org/wiki/Rosetta_(software));
  [Project Champollion part 1 (secondary)](https://ffri.github.io/ProjectChampollion/part1/)
- HQEMU: a trace-based dynamic translator, QEMU's own translator plus an LLVM optimizer; in the LLBT
  comparison its main handicap against a static translator was start-up cost of the run-time LLVM
  component. — [Shen et al., ACM TECS 2014](https://dl.acm.org/doi/pdf/10.1145/2629335)

### Inferences
- FX!32 is the closest prior design to the reader's: record what ran, translate that offline with an
  expensive optimizer, keep a slower engine for the rest, and let the record grow. The difference is that
  FX!32 could re-translate on the user's machine between runs; a cartridge ROM for the N64 is fixed at build
  time, so coverage has to be gathered before shipping and the fallback has to be good enough for whatever
  is left.
- BinRec's same-architecture restriction on fallback (jump into the original code) shows why a
  cross-architecture system needs an interpreter or JIT as the fallback: there is no original code to jump
  to. The reader's JIT fills that role.
- The correctness condition BinRec states (an edge is valid only if it was observed) is the same condition a
  coverage-recorded region carries: every exit that was not observed must be a guarded side exit to the
  fallback, never an assumed fall-through.

### Gaps
- How much of a real program FX!32 left to the emulator after several runs (fraction of time or code) was
  not retrieved.
- BinRec's coverage numbers for SPEC (how many traces or inputs were needed) were not retrieved.
- A 2026 arXiv paper, "No Bit Left Behind: Using Brute-Force Lifting to Achieve Fully Static Binary
  Recompilation" ([arXiv 2609.16423](https://arxiv.org/pdf/2609.16423)): **[Read; resolved]** summarised
  under Cited Findings above (MirrorBall). Relevance: it is the measured cost of the alternative the reader
  did not take. Superset lifting with no fallback costs about 50x in blocks and 74x in file size on a
  fixed-decoding ISA; on the 65816 the decoding also depends on the M/X flags, so the factor would be
  larger, against an 8 MB target. (The last sentence is my inference.)
- BinRec coverage numbers: **[Read; still open]** Figure 4 plots instruction coverage against number of
  reference inputs (up to 9) but the paper gives no table; bzip2 is flat, gobmk and gcc keep rising. No
  figures can be quoted from the text.
- Search results in the verification pass also listed two 2026 arXiv papers that were *not* read:
  "Deterministic Fully-Static Whole-Binary Translation without Heuristics" (arXiv 2605.08419) and
  "ElevatorII: High-Performance Fully-Static Cross-ISA Binary Translation" (arXiv 2611.19577).

## 5. What overheads do they report, and which optimizations recovered the most?

### Takeaway
Reported results range from about native speed (BinRec: 0.98x to 1.29x of the input binary's run time) to
2x-3x native (rev.ng) and +60% (Multiverse). The largest reported gains come from giving the compiler a
larger scope with simple control flow (rev.ng isolation: 42%), from doing heavy optimization offline
(FX!32, LLBT), and from keeping host branch predictors effective (Rosetta 2).

### Cited Findings
- BinRec: "The geometric mean run time factor of BinRec binaries is 0.98x and 1.29x relative to unoptimized
  and optimized input binaries, respectively" (SPEC INT 2006; these recovered binaries are also
  CFI-hardened). All SPEC INT 2006 benchmarks were recovered. —
  [Altinay et al., EuroSys 2020](https://people.cs.kuleuven.be/~stijn.volckaert/papers/2020_EuroSys_BinRec.pdf)
  **[Read]** [VUSec copy](https://download.vusec.net/papers/binrec_eurosys20.pdf) sections 1, 5.2 and Table 1. Inputs are 32-bit x86 SPEC CINT2006 built
  with gcc 4.8.4 at -O0 and -O3; the numbers are run time relative to that input (so 0.98x means slightly
  faster than the -O0 input). Per benchmark (O0 / O3): perlbench 1.25 / 1.48, bzip2 0.76 / 1.05, gcc 1.26 /
  1.37, mcf 0.83 / 1.00, gobmk 1.04 / 1.56, hmmer 0.77 / 0.74, sjeng 0.77 / 1.08, libquantum 0.95 / 1.30,
  h264ref 0.80 / 1.24, omnetpp 1.92 / 3.09, astar 0.80 / 0.94, xalancbmk 1.12 / 1.66. The omnetpp figure
  is put down mainly to emulated floating point. Which optimizations mattered (section 4.2): (1)
  deinstrumentation, which lets LLVM do constant propagation and dead-code elimination at all; (2) telling
  alias analysis that "pointers to non-overlapping registers in the emulated register state cannot alias";
  (3) "aggressively promot[ing] global variables representing the client binary state to equivalent local
  variables; even inlining functions that use them". Figure 3 shows the gain from (2) and (3) per benchmark
  but only as a bar chart; the text gives no numbers for it. The remaining cost is attributed to emulated
  floating point and to the emulated stack, whose slots LLVM cannot turn into values.
- rev.ng: function isolation gives "an average of 42% improvement" on SPECint 2006 "while still passing the
  functional correctness tests". The excerpts give average slowdowns against native of 2.25x and 3.20x, and
  a QEMU figure of about 6.11x that I could not pair with a label reliably. **[Read; resolved]** section IV:
  rev.ng with isolation "now presents an average slowdown of 2.25x with respect to native code, while the
  code translated without function isolation presents an average slowdown of 3.20x. In other words,
  function isolation provides an average speedup of 1.42x"; "emulation with QEMU ... presents an average
  slowdown of 6.11x with respect to native code". So: QEMU 6.11x, rev.ng 3.20x, rev.ng + isolation 2.25x.
  Setup: SPECint 2006 built for x86-64 Linux with gcc 4.9.3 (translated x86-64 to x86-64), QEMU 2.5.0, LLVM
  7.0, Xeon L5420. The speedup is credited to "the optimizations that LLVM can apply thanks to the simpler
  and clearer control-flow in isolated functions"; CSVs are still globals. —
  [Gussoni et al., BAR 2019](https://www.ndss-symposium.org/wp-content/uploads/bar2019_93_Gussoni_paper.pdf)
- FX!32: translated code runs up to 10 times faster than pure emulation. **[Read]** primary: "The resulting
  translated application runs up to ten times faster than the same application running under the emulator"
  ([USENIX 1997](https://www.usenix.org/legacy/publications/library/proceedings/usenix-nt97/full_papers/chernoff/chernoff.pdf), section 2). Also primary, abstract and section 10: "After translation, x86
  applications run as fast under DIGITAL FX!32 on a 500Mz Alpha system as on a 200Mz Pentium-Pro"; on the
  Byte benchmark "the Alpha native version of the benchmark runs twice as fast as the Pentium Pro" (so
  translated code is at roughly half of native Alpha speed on that benchmark; the division is mine); "we
  have consistently measured performance between a 200Mz Pentium and a 200Mz Pentium Pro". The paper gives
  no code-expansion figure. —
  [Real World Tech (secondary)](https://www.realworldtech.com/x86-translation/2/). The 1.0 release reached
  40-50% of native x86 speed, with about 70% projected. — [Wikipedia, "FX!32" (secondary)](https://en.wikipedia.org/wiki/FX!32)
- Multiverse: average run-time overhead 60.42% on SPECint 2006, most benchmarks under 100%, the two C++
  benchmarks worst; rewritten code segments about 4-5 times the original size, not counting the roughly
  4 MB mapping table. **[Read]** [NDSS 2018 paper](https://www.ndss-symposium.org/wp-content/uploads/2018/02/ndss2018_05A-4_Bauman_paper.pdf), section VI: "The average runtime overhead when
  rewriting the main binary and libraries was 60.42%"; all but omnetpp and xalancbmk "have less than 100%
  overhead, and most are below 50%". With added assumptions the cost falls: main binary only (callbacks
  listed by hand) 34.17%; additionally assuming the only self-address idiom is `get_pc_thunk`, so calls and
  returns need not be rewritten, 8.29%. Size: new text "between 4-5 times" the old; local mapping another 4x;
  global mapping "slightly more than 4MB"; text plus local mapping "averages to only around 9 times". —
  [reading summary of the NDSS 2018 paper (secondary)](https://scubsrgroup.github.io/BinaryDatabase/Paper/ReverseEngineering/papers/Superset-Disassembly-Statically-Rewriting-X86-Binaries-Without-Heuristics-Disassembly.html)
- LLBT: on Intel i7 hosts, generated code runs "3 to 64 times faster than emulating with QEMU"; on EEMBC,
  on average more than 6x faster than QEMU and 2.3x faster than HQEMU. —
  [Shen et al., CASES 2012 / TECS 2014](https://dl.acm.org/doi/pdf/10.1145/2629335)
- SecondWrite: average speedup of 27% on unoptimized (gcc -O0) input binaries; near break-even on optimized
  ones. — speedup from [SecondWrite group papers](https://terpconnect.umd.edu/~barua/elwazeer-PLDI-2013.pdf);
  break-even remark from [Alastair Reid's notes (secondary)](https://alastairreid.github.io/RelatedWork/notes/secondwrite-tool/)
- Lasagne: fence-reduction optimizations cut the number of fences "by up to about 65%, with an average
  reduction of 45.5%". — [PLDI 2022 session page](https://pldi22.sigplan.org/details/pldi-2022-pldi/52/Lasagne-A-Static-Binary-Translator-for-Weak-Memory-Model-Architectures)
- Rosetta 2: the reverse-engineering account attributes its speed to one-time translation of each
  instruction (instruction-cache benefit), call/return pairing that preserves return prediction, cheap flag
  handling, and fast hardware; it says Rosetta does little inter-instruction optimization, and that in some
  cases there is not much speedup going from Rosetta 2 to native ARM. **[Read]** whole post. The post gives
  no benchmark ratios. One size figure: "the instruction size expansion factor for an sqlite3 binary is
  ~1.64x (1.05MB of x86 instructions vs 1.72MB of ARM instructions)". On code locality: "Generally
  translating each instruction only once has significant instruction-cache benefits – other emulators
  typically cannot reuse code when branching to a new target." —
  [Johnson 2022 (secondary)](https://dougallj.wordpress.com/2022/11/09/why-is-rosetta-2-fast/)
- A 2025 paper (Biotite) reports rev.ng as significantly slower than itself in both translation time and
  translated-code speed, and itself as 2.346x as fast as QEMU on SPEC integer. —
  [Biotite, CC 2025](https://dl.acm.org/doi/pdf/10.1145/3708493.3712693)
- Ddisasm reports being faster and more accurate than Ramblr, which "has a significantly higher number of
  both false positives and false negatives"; an independent 2023 study found Ramblr, RetroWrite and Ddisasm
  all sometimes emit invalid assembly (duplicate or undefined labels) and found Ddisasm symbolization
  errors. — [Flores-Montoya & Schulte, USENIX Security 2020](https://arxiv.org/pdf/1906.03969v4);
  [Kim et al., USENIX Security 2023](https://www.usenix.org/system/files/usenixsecurity23-kim-hyungseok.pdf)

### Inferences
- On the two rev.ng figures: the search summary labelled 2.25x as plain rev.ng and 3.20x as isolated, but
  the quoted fragment reads "rev.ng, which now presents an average slowdown of 2.25x", and 3.20 / 2.25 =
  1.42, which matches the 42% gain. I read it as 3.20x before isolation and 2.25x after. **[Read;
  confirmed]** the paper says exactly this (section IV); the search summary's labels were the wrong way
  round. BinRec's Table 1 also cites 2.25x as rev.ng's published result.
- BinRec's 0.98x against unoptimized inputs means recompiling through LLVM recovers the lifting overhead and
  a little more when the input was naive; against optimized inputs a 29% cost remains. Hand-written 65816
  assembly is closer to the "optimized input" case, so the lesson is that lifting overhead (state in memory,
  dispatch) has to be removed by design; the back-end compiler will not do it alone. (Inference.)
- No system in this list reports results for a target as small as the N64 (8 MB RAM, 16 KB instruction
  cache). Multiverse's 4-5x code growth and LLBT's address table show what "translate everything" costs in
  size; coverage-limited translation avoids that cost.

### Gaps
- BinRec vs. McSema and rev.ng: **[Read; resolved]** numbers now in section 2 Cited Findings (Table 1).
- FX!32 primary numbers: **[Read; partly resolved]** speed against Pentium Pro now cited from the USENIX
  1997 paper above. Code expansion and the 40-50% / 70% figures remain secondary or unverified.
- Lasagne run-time overhead against native Arm (Phoenix benchmarks) was not retrieved; only fence counts.
- Rosetta 2: no primary (Apple) performance or code-size figures found. **[Read; resolved]** Johnson gives
  ~1.64x instruction-size expansion for one sqlite3 binary and states the goal as getting "as close to
  one-ARM-instruction-per-x86-instruction as possible".
- Code size expansion figures for rev.ng, BinRec, McSema: **[Read; still open]** neither the BAR 2019 paper
  nor the BinRec paper reports output code size for SPEC (BinRec's Table 4 counts LLVM instructions for two
  toy deobfuscation programs only).
- mctoll and RetDec publish no performance figures that I found (mctoll's paper is a work-in-progress paper;
  RetDec targets readable C, not re-execution).

## 6. Theoretical limits, code/data ambiguity and self-modifying code

### Takeaway
Separating code from data statically is undecidable in general (a reduction from the halting problem), so
every complete system either over-approximates (superset disassembly), observes (profiles, traces) or keeps
a run-time engine. Self-modifying and run-time-generated code is handled only by the systems that keep an
emulator or JIT.

### Cited Findings
- Horspool and Marovac, "An approach to the problem of detranslation of computer programs", The Computer
  Journal 23(3), pp. 223-229, August 1980 (DOI 10.1093/comjnl/23.3.223); keywords decompilation,
  detranslation, disassembly, executable code. —
  [bibliographic record](https://ftp.math.utah.edu/pub/tex/bib/idx/compj1980/23/3/223-229.html)
- "Static disassembly for Intel architectures is provably Turing-undecidable in general" (reduction from
  the halting problem). —
  [Wartell et al., "Shingled Graph Disassembly: Finding the Undecideable Path", PAKDD 2014 (ResearchGate record)](https://www.researchgate.net/publication/300708709_Shingled_Graph_Disassembly_Finding_the_Undecideable_Path)
- A correct classification of bytes as code or data would require solving the halting problem, so static
  disassembly is undecidable. —
  [Wartell et al., "Differentiating Code from Data in x86 Binaries", ECML PKDD 2011](https://link.springer.com/content/pdf/10.1007/978-3-642-23808-6_34.pdf)
- Static binary translation: "indirect jump targets are sometimes hard to analyse statically", given as the
  reason static translators need run-time support. —
  [Ung & Cifuentes 2000](https://courses.cs.vt.edu/~cs5204/fall07-kafura/Papers/Virtualization/Binary-Translation.pdf)
- FX!32 keeps the emulator for "code generated at runtime". —
  [Hookway & Herdeg, DTJ 1997](https://vmssoftware.com/docs/dtj-v09-01-1997.pdf)
- Reassembly tools' failure mode is the same ambiguity at the data level: a constant whose value happens to
  fall in the address range is wrongly made a symbol (false positive), or a real address is missed (false
  negative). Uroboros reported few false positives on its own benchmarks; independent reports found its
  output needed manual repair. — [Ramblr, NDSS 2017](https://sefcom.asu.edu/publications/ramblr-making-reassembly-great-again-ndss2017.pdf);
  [Uroboros, USENIX Security 2015](https://www.cse.ust.hk/~shuaiw/papers/uroboros.pdf)
- General remark on decompilers: indirect control flow "can hardly be recovered statically", and a
  decompiler may miss part of a CFG or a whole function. — [arXiv 2501.04183 (secondary)](https://arxiv.org/pdf/2501.04183)

### Inferences
- I could not read Horspool and Marovac's text, so I cannot state what it proves. The undecidability claim
  is well supported by the later sources above; attributing the proof to the 1980 paper specifically remains
  unverified here. Recalled, not verified: the paper states the code/data separation problem is equivalent
  to the halting problem and proposes a branch-and-bound search over candidate instruction starts for a
  practical approximation.
- For the reader: a cartridge that copies code to RAM and runs it (common on the SNES for timing loops,
  decompressors and DMA-safe routines) is the FX!32 "generated at runtime" case. Recorded RAM-resident code
  could be translated if keyed by its content (hash) and guarded, since the bytes at an address are not
  fixed; otherwise it stays with the JIT. No surveyed general-purpose system translates such code ahead of
  time. (Inference.)
- Code that modifies its operands in place (self-modifying immediates) defeats every static system listed;
  none claims to handle it without the run-time engine.

### Gaps
- Horspool and Marovac's actual statements and method (academic.oup.com unreachable).
- Sites et al., "Binary Translation", CACM 36(2), 1993 (DEC VEST/mx): a relevant predecessor of FX!32 with a
  static translator plus fallback interpreter; not retrieved. Recalled, not verified: VEST translated VAX
  images statically and fell back to an interpreter for code not found.
- How rev.ng, BinRec and Rosetta 2 detect writes to translated code: **[Read]** BinRec does not handle
  self-modifying code at all (section 7; would need "version labels" per code address). MirrorBall excludes
  it permanently (section 9). The rev.ng BAR paper says only that static translators give this up
  (section I). Johnson's post does not describe Rosetta 2's mechanism. So none of the read sources
  describes a detection mechanism; FX!32 (USENIX 1997 section 5) just leaves "on the fly" code to the
  emulator.

## 7. What transfers to a 65816-to-N64 static recompiler with coverage-recorded regions and a JIT fallback

### Takeaway
The reader's architecture has two direct precedents (FX!32 for record-then-translate-offline with a
permanent slower engine; BinRec for trace-limited lifting with guarded edges and a miss handler), and the
optimization lessons from rev.ng and Rosetta 2 apply at the C level. All points in this section are my
inferences from the findings above.

### Cited Findings
- The supporting facts are those cited in sections 1 to 6: FX!32's profile contents and emulator re-entry
  ([DTJ 1997](https://vmssoftware.com/docs/dtj-v09-01-1997.pdf)); BinRec's observed-edge rule and miss
  handler ([EuroSys 2020](https://people.cs.kuleuven.be/~stijn.volckaert/papers/2020_EuroSys_BinRec.pdf));
  rev.ng's isolation gain and unwind counts
  ([BAR 2019](https://www.ndss-symposium.org/wp-content/uploads/bar2019_93_Gussoni_paper.pdf)); Rosetta 2's
  call/return pairing and unused-flag elimination
  ([Johnson 2022, secondary](https://dougallj.wordpress.com/2022/11/09/why-is-rosetta-2-fast/)); Multiverse's
  size cost ([summary, secondary](https://scubsrgroup.github.io/BinaryDatabase/Paper/ReverseEngineering/papers/Superset-Disassembly-Statically-Rewriting-X86-Binaries-Without-Heuristics-Disassembly.html)).

### Inferences
- Record the same three things FX!32 did, adapted: region entry addresses, source/target pairs for every
  indirect transfer (including RTS/RTL/RTI with a pushed address, and JMP (abs,X) tables), and, in place of
  unaligned-access addresses, the facts the 65816 needs to decode at all: M/X flag width, emulation mode,
  and bank/direct-page values at each entry. A region is valid only for the state it was recorded in, so
  those become entry guards.
- Treat every unobserved edge as a guarded exit to the JIT (BinRec's rule). Count the exits taken at run
  time: the rev.ng numbers show one benchmark can take hundreds of thousands, so the exit path should hand
  over state cheaply (state already in the shared struct at exits, no unwinding).
- Keep guest registers and flags in C locals within a region and write them back at exits only; drop flag
  computations with no observed reader before an overwrite. [Revised in the verification pass:] rev.ng's
  42% came from simpler control flow with state *still* in globals, and its authors name promotion to
  locals as the next step; BinRec did that promotion (with a no-alias rule for distinct registers) and
  reached 0.98x-1.29x; MirrorBall did not and measured state-in-memory as its largest cost (1.9x-5.1x even
  with no indirect branches). The three papers together are direct evidence for state in locals. Rosetta 2's
  unused-flag rule is "not used before being overwritten on every path", which a coverage-limited lifter can
  only apply if every side exit to the fallback counts as a use of all flags (or materialises them there).
- Prefer direct chaining between recorded regions over a central dispatcher for observed edges; reserve the
  dispatcher for misses. Rosetta 2's call/return pairing (side stack of expected guest return address plus
  translated target, validated on return) and rev.ng's post-call check (guest return target equals the
  fall-through address, else leave the fast path) both suggest mapping JSR/RTS to MIPS jal/jr ra where the
  return address is checked, since the VR4300 has no return predictor to protect but still benefits from
  avoiding a table lookup.
- Do not adopt whole-ROM superset translation or a full address-mapping table: the code growth (4-5x text
  plus a 4x mapping in Multiverse; about 50x blocks and 74x file size in MirrorBall, both read first-hand)
  and table size do not fit 8 MB, and 65816 decoding is state-dependent. MirrorBall's authors themselves
  call the fully static, no-fallback design impractical today, which supports keeping the JIT fallback.
- From FX!32 (read first-hand): the emulator-to-translated switch happens only at CALL via a hash lookup of
  the call target, and translations are stored keyed by a hash of the image. The analogue here is entering
  compiled regions only at recorded entry addresses and keying RAM-resident code by content.
- Symbolization (the reassembly literature's problem) does not arise if the recompiled program keeps the
  original ROM image as data and translated code reads it at guest addresses; the cost is carrying the ROM.

### Gaps
- No surveyed source addresses 8/16-bit console targets, banked memory, or cycle-exact timing; prior work on
  console static recompilers (for example N64Recomp, or SNES-specific projects) is outside this note's scope
  and was not searched.
- None of the surveyed papers measures on a host as constrained as the VR4300; the published numbers cannot
  be used to predict the reader's speedups.
