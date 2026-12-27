# interp816 validation

Directed-opcode harness that proves the vendored LakeSnes-derived 65816 core
(`runner/src/snes/interp816.{c,h}`) is semantically intact after the rename +
de-cruft vendoring.

Built with gcc over a flat-RAM bus: no game, no ROM, no full runner.
`tests/run_c_tests.sh` also builds and runs these harnesses, with the other C
tests.

## Run

```sh
tests/interp816/run.sh        # builds + runs both harnesses
```

## Coverage

**`interp816_test.c` (the core, 17 checks):** 8-bit `LDA` + Z/N flags; the
emulation→native `CLC;XCE` + `REP #$30` width switch to 16-bit; 16-bit
`LDA`/`STA` absolute store+reload via the bus; 8-bit `INX` wrap; binary and
**decimal** `ADC`; `PHA`/`PLA`; `TAX`; `XBA`; a taken `BNE`.

**`bridge_test.c` (the bridge):** runs `interp_bridge.c` over the flat bus and
fakes for the rest of the runtime: calls and returns, wait loops that yield,
opcode hooks and redirection, step budgets, the edge and resume rings,
declared idle polls (`docs/IDLE_POLL.md`), the quiescent detector and the
DRAM refresh tax. The scenarios are numbered in the file; the missing
numbers tested calls into the removed recompiler's code.
