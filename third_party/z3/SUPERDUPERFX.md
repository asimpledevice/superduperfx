# Z3 in SuperDuperFX

SuperDuperFX's own copy of the Z3 theorem prover (Microsoft Research), for
host-side tools only: the coverage explorer's branch solving
(`tools/n64/coverage`, docs/n64/COVERAGE_RECOVERY.md), when a branch's
condition depends on more input bytes than trying every value can cover.
Nothing of it goes into an N64 build. Z3 is under the MIT licence
(`LICENSE.txt`); keep that file with the copy. This copy is owned and
changed here like any other source; nothing is pulled from upstream.

## Origin

`git archive` of Z3Prover/z3, tag `z3-4.16.0`, commit
`ddb49568d3520e99799e364fb22f35fc67d887b1` (owner direction 2026-12-17).

Kept: `src/` (the solver, the C and C++ APIs, `api/dll`, the `shell` and
`test` directories the CMake build refers to), `cmake/`, `scripts/` (the
build's generators), the top-level `CMakeLists.txt`, `configure`,
`z3.pc.cmake.in`, `LICENSE.txt`, `README.md`, `README-CMake.md` and
`RELEASE_NOTES.md`.

Left out: `examples/`, `doc/`, `contrib/`, `resources/`, `a3/`,
`codeql/`, `docker/`, `noarch/`, `.github/`, the Bazel and Windows build
files, `z3guide.jpeg`, and the language bindings in `src/api` (`dotnet`,
`java`, `js`, `julia`, `ml`, `go`, `mcp`, `python`), which the CMake build
includes only when asked for (all off by default). `examples/` is left out, so
`-DZ3_ENABLE_EXAMPLE_TARGETS=OFF` is needed (below).

## Building

    cmake -S third_party/z3 -B <build> -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DZ3_BUILD_LIBZ3_SHARED=OFF -DZ3_BUILD_EXECUTABLE=OFF -DZ3_BUILD_TEST_EXECUTABLES=OFF \
      -DZ3_ENABLE_EXAMPLE_TARGETS=OFF
    ninja -C <build> libz3

## Changes from the origin

- `src/math/simplex/model_based_opt.cpp` has CRLF line ends upstream; this
  repository's attributes store it with LF.

Record every further change here.
