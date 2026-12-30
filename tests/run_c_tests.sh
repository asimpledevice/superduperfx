#!/usr/bin/env bash
# Build and run the ROM-free C regression harnesses on a POSIX host (Linux or
# macOS): the emulation core the N64 build compiles, checked on the PC in
# seconds. A tool, not a target (AGENTS.md).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${OUT:-$ROOT/build/c-tests}"
CC="${CC:-gcc}"
mkdir -p "$OUT"

GC_SECTIONS_LINKER="-Wl,--gc-sections"
case "$(uname -s)" in
    Darwin) GC_SECTIONS_LINKER="-Wl,-dead_strip" ;;
esac

echo "=== ROM identity (wrong revision / unknown dump / archive messages) ==="
"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -I "$ROOT/runner/src" \
    "$ROOT/tests/rom_identity/rom_identity_test.c" \
    "$ROOT/runner/src/rom_identity.c" \
    "$ROOT/runner/src/crc32.c" \
    "$ROOT/runner/src/sha1.c" \
    "$ROOT/runner/src/sha256.c" \
    -o "$OUT/rom_identity_test"
(cd "$OUT" && ./rom_identity_test)

echo "=== DSP capture cursor ==="
"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -I "$ROOT/runner/src" "$ROOT/tests/audio_capture_cursor_test.c" \
    -o "$OUT/audio_capture_cursor_test"
"$OUT/audio_capture_cursor_test"

echo "=== PPU sprite limits ==="
"$CC" -std=c11 -Wall -Wextra -O1 \
    -DSNESRECOMP_REVERSE_DEBUG=0 \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/ppu/ppu_sprite_limit_test.c" \
    "$ROOT/runner/src/snes/hd_jobs.c" "$ROOT/runner/src/snes/ppu.c" \
    "$ROOT/runner/src/snes/ppu_legacy.c" \
    -lm -o "$OUT/ppu_sprite_limit_test"
"$OUT/ppu_sprite_limit_test"

echo "=== PPU per-line sprite table matches full evaluation ==="
"$CC" -std=c11 -Wall -Wextra -O1 \
    -DSNESRECOMP_REVERSE_DEBUG=0 -DSNESRECOMP_SPR_LINES_CHECK \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/ppu/ppu_sprite_lines_test.c" \
    "$ROOT/runner/src/snes/hd_jobs.c" "$ROOT/runner/src/snes/ppu.c" \
    "$ROOT/runner/src/snes/ppu_legacy.c" \
    -lm -o "$OUT/ppu_sprite_lines_test"
"$OUT/ppu_sprite_lines_test"

echo "=== PPU modes 4-6 fall back to the compatibility renderer ==="
"$CC" -std=c11 -Wall -Wextra -O1     -DSNESRECOMP_REVERSE_DEBUG=0     -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes"     "$ROOT/tests/ppu/ppu_hires_mode_test.c"     "$ROOT/runner/src/snes/hd_jobs.c" "$ROOT/runner/src/snes/ppu.c"     "$ROOT/runner/src/snes/ppu_legacy.c"     -lm -o "$OUT/ppu_hires_mode_test"
"$OUT/ppu_hires_mode_test"

echo "=== PPU sprite priority against BG1/BG2 in modes 1-3 ==="
"$CC" -std=c11 -Wall -Wextra -O1     -DSNESRECOMP_REVERSE_DEBUG=0     -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes"     "$ROOT/tests/ppu/ppu_obj_priority_test.c"     "$ROOT/runner/src/snes/hd_jobs.c" "$ROOT/runner/src/snes/ppu.c"     "$ROOT/runner/src/snes/ppu_legacy.c"     -lm -o "$OUT/ppu_obj_priority_test"
"$OUT/ppu_obj_priority_test"

echo "=== PPU brightness rounds in the 5-bit domain ==="
"$CC" -std=c11 -Wall -Wextra -O1     -DSNESRECOMP_REVERSE_DEBUG=0     -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes"     "$ROOT/tests/ppu/ppu_brightness_test.c"     "$ROOT/runner/src/snes/hd_jobs.c" "$ROOT/runner/src/snes/ppu.c"     "$ROOT/runner/src/snes/ppu_legacy.c"     -lm -o "$OUT/ppu_brightness_test"
"$OUT/ppu_brightness_test"

echo "=== PPU widescreen world-mirror band ==="
"$CC" -std=c11 -Wall -Wextra -O1     -DSNESRECOMP_REVERSE_DEBUG=0     -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes"     "$ROOT/tests/ppu/ppu_world_mirror_test.c"     "$ROOT/runner/src/snes/hd_jobs.c" "$ROOT/runner/src/snes/ppu.c"     "$ROOT/runner/src/snes/ppu_legacy.c"     -lm -o "$OUT/ppu_world_mirror_test"
"$OUT/ppu_world_mirror_test"

echo "=== PPU widescreen elastic anchor band ==="
"$CC" -std=c11 -Wall -Wextra -O1     -DSNESRECOMP_REVERSE_DEBUG=0     -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes"     "$ROOT/tests/ppu/ppu_elastic_band_test.c"     "$ROOT/runner/src/snes/hd_jobs.c" "$ROOT/runner/src/snes/ppu.c"     "$ROOT/runner/src/snes/ppu_legacy.c"     -lm -o "$OUT/ppu_elastic_band_test"
"$OUT/ppu_elastic_band_test"

echo "=== HD Mode 7 sampling and composition ==="
"$CC" -std=c11 -Wall -Wextra -O1 \
    -DSNESRECOMP_REVERSE_DEBUG=0 \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/ppu/ppu_mode7_hd_test.c" \
    "$ROOT/runner/src/snes/hd_jobs.c" "$ROOT/runner/src/snes/ppu.c" \
    "$ROOT/runner/src/snes/ppu_legacy.c" \
    -lm -o "$OUT/ppu_mode7_hd_test"
"$OUT/ppu_mode7_hd_test"

echo "=== PPU raster journal ==="
"$CC" -std=c11 -Wall -Wextra -O1     -DSNESRECOMP_REVERSE_DEBUG=0     -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes"     "$ROOT/tests/ppu/ppu_raster_journal_test.c"     "$ROOT/runner/src/snes/hd_jobs.c" "$ROOT/runner/src/snes/ppu.c"     "$ROOT/runner/src/snes/ppu_legacy.c"     -lm -o "$OUT/ppu_raster_journal_test"
"$OUT/ppu_raster_journal_test"

echo "=== DMA / HDMA ==="
# sdd1.c is upstream's vendored S-DD1 decoder and is not -Werror clean here:
# sdd1.c:773 reads `(a16 >= 0x00 && 0)`, an always-true comparison on a
# uint16_t ANDed with 0, so the clause is dead. The product build does not
# use -Werror, so this only bites the harness. Exempted rather than edited:
# the file belongs to work still moving upstream, and quietly rewriting
# somebody else's condition is how a real intent ("disabled for now") gets
# lost. Worth reporting there.
"$CC" -std=c11 -Wall -Wextra -Werror -Wno-error=type-limits -O1 \
    -DSNESRECOMP_REVERSE_DEBUG=0 \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/dma/hdma_test.c" \
    "$ROOT/runner/src/snes/dma.c" \
    "$ROOT/runner/src/snes/sdd1.c" \
    -o "$OUT/hdma_test"
"$OUT/hdma_test"

"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -Wno-error=parentheses -Wno-error=unused-variable \
    -Wno-error=unused-const-variable -Wno-error=type-limits \
    -DSNESRECOMP_REVERSE_DEBUG=0 \
    -ffunction-sections -fdata-sections \
    -I "$ROOT/tests/dma" -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/dma/hdma_timing_test.c" \
    "$ROOT/runner/src/snes/dma.c" \
    "$ROOT/runner/src/snes/snes.c" \
    "$ROOT/runner/src/snes/sdd1.c" \
    $GC_SECTIONS_LINKER -o "$OUT/hdma_timing_test"
"$OUT/hdma_timing_test"

echo "=== interpreter and bridge ==="
"$CC" -std=c11 -Wall -Wextra -Wno-unused-parameter -O1 \
    -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/interp816/interp816_test.c" \
    "$ROOT/runner/src/snes/interp816.c" \
    -o "$OUT/interp816_test"
"$OUT/interp816_test"

"$CC" -std=c11 -Wall -Wextra -Wno-unused-parameter -O1 \
    -D_POSIX_C_SOURCE=200809L \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/interp816/bridge_test.c" \
    "$ROOT/runner/src/snes/interp816.c" \
    "$ROOT/runner/src/snes/interp_bridge.c" \
    "$ROOT/runner/src/snes/cx4.c" \
    -lm -o "$OUT/bridge_test"
"$OUT/bridge_test"

echo "=== DSP-1 bus/core shell ==="
"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/runtime_dispatch/rom_image_identity_test.c" \
    "$ROOT/runner/src/snes/snes_other.c" "$ROOT/runner/src/sha256.c" \
    -o "$OUT/rom_image_identity_test"
"$OUT/rom_image_identity_test"

"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/dsp1/dsp1_header_test.c" \
    "$ROOT/runner/src/snes/snes_other.c" \
    -o "$OUT/dsp1_header_test"
"$OUT/dsp1_header_test"

"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/dsp1/dsp1_test.c" \
    "$ROOT/runner/src/snes/dsp1.c" \
    "$ROOT/runner/src/snes/dsp1_hle.c" \
    -lm -o "$OUT/dsp1_test"
"$OUT/dsp1_test"

"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/dsp1/dsp1_hle_test.c" \
    "$ROOT/runner/src/snes/dsp1_hle.c" \
    -lm \
    -o "$OUT/dsp1_hle_test"
"$OUT/dsp1_hle_test"

"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    -DSNESRECOMP_DSP1_HLE=1 \
    "$ROOT/tests/dsp1/dsp1_hle_host_test.c" \
    "$ROOT/runner/src/snes/dsp1.c" \
    "$ROOT/runner/src/snes/dsp1_hle.c" \
    -lm \
    -o "$OUT/dsp1_hle_host_test"
(cd "$OUT" && env -u SNESRECOMP_DSP1_ROM ./dsp1_hle_host_test)

# Firmware selection with a synthetic dsp1b.rom present and absent (run by
# the CMake suite until 2026-11-12).
"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/dsp1/dsp1_selection_test.c" \
    "$ROOT/runner/src/snes/dsp1.c" \
    "$ROOT/runner/src/snes/dsp1_hle.c" \
    -lm -o "$OUT/dsp1_selection_test"
for fixture in present missing; do
    rm -rf "$OUT/dsp1_sel_$fixture"; mkdir -p "$OUT/dsp1_sel_$fixture"
    if [ "$fixture" = present ]; then
        (cd "$OUT/dsp1_sel_$fixture" && SNESRECOMP_DSP1_ROM="$OUT/dsp1_sel_$fixture/dsp1b.rom" "$OUT/dsp1_selection_test" "$fixture")
    else
        (cd "$OUT/dsp1_sel_$fixture" && env -u SNESRECOMP_DSP1_ROM "$OUT/dsp1_selection_test" "$fixture")
    fi
done

"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/dsp1/snapshot_identity_test.c" \
    -lm -o "$OUT/snapshot_identity_test"
"$OUT/snapshot_identity_test"

"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/dsp1/dsp1_firmware_test.c" \
    "$ROOT/runner/src/snes/dsp1.c" \
    "$ROOT/runner/src/snes/dsp1_hle.c" \
    -lm \
    -o "$OUT/dsp1_firmware_test"
"$OUT/dsp1_firmware_test"

echo "=== SA-1 CPU, mapping and peripherals ==="
"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/sa1/sa1_header_test.c" \
    "$ROOT/runner/src/snes/snes_other.c" \
    -o "$OUT/sa1_header_test"
"$OUT/sa1_header_test"

"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/sa1/sa1_test.c" \
    "$ROOT/runner/src/snes/sa1.c" \
    "$ROOT/runner/src/snes/interp816.c" \
    -o "$OUT/sa1_test"
"$OUT/sa1_test"

"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -DSNESRECOMP_SA1_TIMER_NATIVE=1 \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/sa1/sa1_test.c" \
    "$ROOT/runner/src/snes/sa1.c" \
    "$ROOT/runner/src/snes/interp816.c" \
    -o "$OUT/sa1_test_native"
"$OUT/sa1_test_native"

"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/sa1/timer_span_test.c" \
    "$ROOT/runner/src/snes/interp816.c" \
    -o "$OUT/sa1_timer_span_test"
"$OUT/sa1_timer_span_test"

echo "=== manual joypad serial protocol ==="
"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/joypad/manual_joypad_test.c" \
    "$ROOT/runner/src/snes/joypad.c" \
    -o "$OUT/manual_joypad_test"
"$OUT/manual_joypad_test"

echo "=== automatic joypad register byte order ==="
"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/joypad/auto_joypad_test.c" \
    "$ROOT/runner/src/snes/joypad.c" \
    -o "$OUT/auto_joypad_test"
"$OUT/auto_joypad_test"

echo "=== Super Multitap protocol ==="
"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/joypad/multitap_test.c" \
    "$ROOT/runner/src/snes/joypad.c" \
    -o "$OUT/multitap_test"
"$OUT/multitap_test"

echo "=== CPU bus and open bus ==="
"$CC" -std=c11 -Wall -Wextra -ffunction-sections -fdata-sections \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/runtime_dispatch/cpu_bus_test.c" \
    "$ROOT/runner/src/cpu_state.c" \
    "$ROOT/runner/src/snes/cart.c" \
    "$ROOT/runner/src/snes/sdd1.c" \
    "$ROOT/runner/src/snes/cx4.c" \
    "$ROOT/runner/src/snes/dsp1.c" \
    "$ROOT/runner/src/snes/dsp1_hle.c" \
    "$ROOT/runner/src/snes/sa1.c" \
    "$ROOT/runner/src/snes/interp816.c" \
    $GC_SECTIONS_LINKER -lm -o "$OUT/cpu_bus_test"
"$OUT/cpu_bus_test"

echo "=== APU guest-time pacing ==="
"$CC" -std=c11 -Wall -Wextra -Werror \
    -Wno-error=unknown-pragmas -Wno-error=comment \
    -ffunction-sections -fdata-sections \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/runtime_dispatch/apu_port_guest_time_test.c" \
    "$ROOT/runner/src/snes/apu.c" \
    "$ROOT/runner/src/snes/spc.c" \
    "$ROOT/runner/src/snes/dsp.c" \
    $GC_SECTIONS_LINKER -o "$OUT/apu_port_guest_time_test"
"$OUT/apu_port_guest_time_test"

echo "=== APU native core vs the clock-by-clock reference (random run splits) ==="
for cfg in "" "-DSNESRECOMP_APU_DEFER_DSP=1" "-DSNESRECOMP_PORT_POLL_AHEAD=1" \
           "-DSNESRECOMP_APU_DEFER_DSP=1 -DSNESRECOMP_PORT_POLL_AHEAD=1"; do
  "$CC" -std=gnu11 -O2 -w -DSNESRECOMP_APU_NATIVE=1 $cfg \
      -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
      "$ROOT/tests/audio/apu_native_test.c" \
      "$ROOT/runner/src/snes/spc.c" "$ROOT/runner/src/snes/dsp.c" \
      "$ROOT/runner/src/snes/dsp_shadow.c" "$ROOT/runner/src/snes/audio_shadow.c" \
      "$ROOT/runner/src/audio_trace.c" -o "$OUT/apu_native_test"
  "$OUT/apu_native_test"
done

echo "=== S-DSP front end vs the C S-DSP (random states and logs) ==="
"$CC" -std=gnu11 -O2 -w \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/audio/dsp_frontend_test.c" \
    "$ROOT/runner/src/snes/dsp_frontend.c" "$ROOT/runner/src/snes/dsp.c" \
    "$ROOT/runner/src/snes/dsp_shadow.c" "$ROOT/runner/src/snes/audio_shadow.c" \
    "$ROOT/runner/src/audio_trace.c" -o "$OUT/dsp_frontend_test"
"$OUT/dsp_frontend_test"

echo "=== S-DSP front end: parked voices vs the C S-DSP ==="
echo "    (and with planted errors, which it must see: 31 the decoder's last samples not handed back,"
echo "     32 stores into a walk not seen, 33 a walk without filter 0 used,"
echo "     36 a walk kept though the loop is another)"
for plant in 0 31 32 33 36; do
  "$CC" -std=gnu11 -O2 -w -DSNESRECOMP_PLANT=$plant \
      -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
      "$ROOT/tests/audio/dsp_fe_park_test.c" \
      "$ROOT/runner/src/snes/dsp_frontend.c" "$ROOT/runner/src/snes/dsp.c" \
      "$ROOT/runner/src/snes/dsp_shadow.c" "$ROOT/runner/src/snes/audio_shadow.c" \
      "$ROOT/runner/src/audio_trace.c" -o "$OUT/dsp_fe_park_test$plant" &
done
wait
"$OUT/dsp_fe_park_test0"
for plant in 31 32 33 36; do
  if "$OUT/dsp_fe_park_test$plant" > /dev/null; then echo "planted error $plant was NOT caught"; exit 1; fi
done
echo "parked voices: the planted errors are caught"
# (Skipped voices, FESKIP=1: heard the same, only voices whose sample ends by
# a variable, only their ENDX bits another. Planted errors: 38 by its page,
# 39 by its loop alone.)
for plant in 0 38 39; do
  "$CC" -std=gnu11 -O2 -w -DSNESRECOMP_PLANT=$plant -DSNESRECOMP_FE_VAR_PAGES=1 -DSNESRECOMP_FE_SKIP=1 \
      -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
      "$ROOT/tests/audio/dsp_fe_park_test.c" \
      "$ROOT/runner/src/snes/dsp_frontend.c" "$ROOT/runner/src/snes/dsp.c" \
      "$ROOT/runner/src/snes/dsp_shadow.c" "$ROOT/runner/src/snes/audio_shadow.c" \
      "$ROOT/runner/src/audio_trace.c" -o "$OUT/dsp_fe_skip_test$plant" &
done
wait
"$OUT/dsp_fe_skip_test0"
for plant in 38 39; do
  if "$OUT/dsp_fe_skip_test$plant" > /dev/null; then echo "planted error $plant was NOT caught"; exit 1; fi
done
echo "skipped voices: the planted errors are caught"

echo "=== The sound driver as C: handed to the SPC700 and taken back ==="
echo "    (a made-up driver; planted error 18, taken back with other code in its place, must be seen)"
bash "$ROOT/tools/n64/spc_hle/test/run_test.sh" "$OUT/spc_hle_test" | tail -1
if PLANT=18 bash "$ROOT/tools/n64/spc_hle/test/run_test.sh" "$OUT/spc_hle_test18" > /dev/null; then echo "planted error 18 was NOT caught"; exit 1; fi

echo "=== The sound driver as C beside a late S-DSP, the echo near its variables ==="
echo "    (a made-up driver; planted errors 44 taken over while a byte is owed, 45 a store left to the S-DSP,"
echo "    46 the echo's writes over the variables not noticed, 47 a byte stored and read back in one sample)"
bash "$ROOT/tools/n64/spc_hle/test/run_echo_test.sh" "$OUT/spc_echo_test" | tail -1
for plant in 44 45 46 47; do
  ( if PLANT=$plant bash "$ROOT/tools/n64/spc_hle/test/run_echo_test.sh" "$OUT/spc_echo_test$plant" > /dev/null 2>&1; then echo caught-not > "$OUT/spc_echo_missed$plant"; else rm -f "$OUT/spc_echo_missed$plant"; fi ) &
done
wait
for plant in 44 45 46 47; do
  if [ -e "$OUT/spc_echo_missed$plant" ]; then echo "planted error $plant was NOT caught"; exit 1; fi
done

echo "=== The sound driver as C, a pass not stopped at the sample edges (SPCRUN=1) ==="
echo "    (a made-up driver whose stores race its voices; planted errors 52 a pass runs on over a batch's end,"
echo "    53 a store a voice may see does not wait for the edges before it, 54 the byte under \$F2 not looked at)"
RUN=1 bash "$ROOT/tools/n64/spc_hle/test/run_edge_test.sh" "$OUT/spc_edge_test" | tail -1
( if RUN=0 bash "$ROOT/tools/n64/spc_hle/test/run_edge_test.sh" "$OUT/spc_edge_test0" > /dev/null 2>&1; then rm -f "$OUT/spc_edge_bad0"; else echo differs > "$OUT/spc_edge_bad0"; fi ) &
for plant in 52 53 54; do
  ( if PLANT=$plant bash "$ROOT/tools/n64/spc_hle/test/run_edge_test.sh" "$OUT/spc_edge_test$plant" > "$OUT/spc_edge_out$plant" 2>&1 || ! grep -q "starts differ" "$OUT/spc_edge_out$plant"; then echo caught-not > "$OUT/spc_edge_missed$plant"; else rm -f "$OUT/spc_edge_missed$plant"; fi ) &
done
wait
if [ -e "$OUT/spc_edge_bad0" ]; then echo "SPCRUN=0 differs from the reference"; exit 1; fi
echo "    (and the driver interpreted, SPCINT=1: its C half; the assembly's test is run_int_test.sh)"
INT=1 bash "$ROOT/tools/n64/spc_hle/test/run_edge_test.sh" "$OUT/spc_edge_testi" | tail -1
echo "    and its variables learned as it runs (SPCLEARN=1; planted: 58 a new one taken as plain without asking)"
INT=1 LEARN=1 bash "$ROOT/tools/n64/spc_hle/test/run_edge_test.sh" "$OUT/spc_edge_testl" | tail -1
INT=1 LEARN=1 GEN=make_learn_test.py bash "$ROOT/tools/n64/spc_hle/test/run_edge_test.sh" "$OUT/spc_edge_testn" | tail -1
if INT=1 LEARN=1 GEN=make_learn_test.py PLANT=58 bash "$ROOT/tools/n64/spc_hle/test/run_edge_test.sh" "$OUT/spc_edge_test58" > "$OUT/spc_edge_out58" 2>&1 || ! grep -q "starts differ" "$OUT/spc_edge_out58"; then echo "planted error 58 was NOT caught"; exit 1; fi
echo "=== The interpreter with drivers loaded one over the other (planted: 55 the wait not looked at again,"
echo "    56 a wrong loop kept, 57 a loop with no end not left) ==="
bash "$ROOT/tools/n64/spc_hle/test/run_swap_test.sh" "$OUT/spc_swap_test" | tail -1
for plant in 55 56 57; do
  ( if PLANT=$plant SWAP_LIMIT=10 bash "$ROOT/tools/n64/spc_hle/test/run_swap_test.sh" "$OUT/spc_swap_test$plant" > "$OUT/spc_swap_out$plant" 2>&1 || ! grep -q "differ$\|its end$" "$OUT/spc_swap_out$plant"; then echo caught-not > "$OUT/spc_swap_missed$plant"; else rm -f "$OUT/spc_swap_missed$plant"; fi ) &
done
wait
for plant in 55 56 57; do
  if [ -e "$OUT/spc_swap_missed$plant" ]; then echo "planted error $plant was NOT caught"; exit 1; fi
done
for plant in 52 53 54; do
  if [ -e "$OUT/spc_edge_missed$plant" ]; then echo "planted error $plant was NOT caught"; exit 1; fi
done

echo "=== The sound driver's variables, from its code (spcir's pages) ==="
T="$ROOT/tools/n64/spc_hle"; mkdir -p "$OUT/vars"
"$CC" -O2 -w -I "$ROOT/runner/src/snes" -I "$ROOT/tools/n64/t1" "$T/spcir.c" "$T/liftspc.c" "$ROOT/tools/n64/t1/t1opt.c" -o "$OUT/vars/spcir"
python3 "$T/test/make_test.py" "$OUT/vars" > /dev/null
SPCIR_TOOL="$OUT/vars/spcir" python3 "$T/spc2c.py" --ir=pages "$OUT/vars/test.sfc" "$OUT/vars/test.json" "$OUT/vars/pages.c"
grep -q '= { 0x01, \(0x00, \)\{31\}}' "$OUT/vars/pages.c" || { echo "the made-up driver's variables are in page 0"; exit 1; }

echo "=== Echo in place: deferred S-DSP owning its echo ring vs lockstep ==="
EIP_SRCS=("$ROOT/runner/src/snes/spc.c" "$ROOT/runner/src/snes/dsp.c" "$ROOT/runner/src/snes/dsp_frontend.c"
          "$ROOT/runner/src/snes/dsp_shadow.c" "$ROOT/runner/src/snes/audio_shadow.c" "$ROOT/runner/src/audio_trace.c")
"$CC" -std=gnu11 -O2 -w -DSNESRECOMP_APU_NATIVE=1 -DEIP_BASIC=1 -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/audio/echo_in_place_test.c" "${EIP_SRCS[@]}" -o "$OUT/echo_in_place_ref"
"$CC" -std=gnu11 -O2 -w -DSNESRECOMP_APU_NATIVE=1 -DSNESRECOMP_APU_DEFER_DSP=1 -DSNESRECOMP_DSP_FRONTEND=1 \
    -DSNESRECOMP_ECHO_IN_PLACE=1 -DEIP_BASIC=1 -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/audio/echo_in_place_test.c" "${EIP_SRCS[@]}" -o "$OUT/echo_in_place_test"
for every in 500 7; do
  "$OUT/echo_in_place_ref" 12000 $every > "$OUT/echo_in_place_ref.txt"
  "$OUT/echo_in_place_test" 12000 $every > "$OUT/echo_in_place_test.txt"
  cmp "$OUT/echo_in_place_ref.txt" "$OUT/echo_in_place_test.txt"
done
echo "echo in place matches lockstep"

echo "=== Audio split: Blue posts to a C model of the S-DSP, never joins, vs lockstep ==="
echo "    (also pitch modulation and samples inside the echo ring: untracked voices and the ledger)"
"$CC" -std=gnu11 -O2 -w -DSNESRECOMP_APU_NATIVE=1 -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/audio/echo_in_place_test.c" "${EIP_SRCS[@]}" -o "$OUT/echo_in_place_ref"
"$CC" -std=gnu11 -O2 -w -DSNESRECOMP_APU_NATIVE=1 -DSNESRECOMP_APU_DEFER_DSP=1 -DSNESRECOMP_DSP_FRONTEND=1 \
    -DSNESRECOMP_ECHO_IN_PLACE=1 -DSNESRECOMP_DSP_RECORDS=1 -DSNESRECOMP_DSP_STREAM=1 -DSNESRECOMP_FE_PARK=0 \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" "$ROOT/tests/audio/echo_in_place_test.c" "${EIP_SRCS[@]}" \
    "$ROOT/runner/src/snes/dsp_yellow_c.c" -o "$OUT/audio_split_test"
for every in 500 7; do
  "$OUT/echo_in_place_ref" 20000 $every > "$OUT/echo_in_place_ref.txt"
  "$OUT/audio_split_test" 20000 $every > "$OUT/audio_split_test.txt"
  cmp "$OUT/echo_in_place_ref.txt" "$OUT/audio_split_test.txt"
done
echo "audio split matches lockstep"
echo "    (the stopgap model, SNESRECOMP_DSP_STREAM_STOPGAP: only voices untracked by an echo"
echo "     conflict are silenced, so without samples in the echo ring it is exact)"
"$CC" -std=gnu11 -O2 -w -DSNESRECOMP_APU_NATIVE=1 -DEIP_NORING=1 -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/audio/echo_in_place_test.c" "${EIP_SRCS[@]}" -o "$OUT/echo_in_place_ref_nr"
"$CC" -std=gnu11 -O2 -w -DSNESRECOMP_APU_NATIVE=1 -DSNESRECOMP_APU_DEFER_DSP=1 -DSNESRECOMP_DSP_FRONTEND=1 \
    -DSNESRECOMP_ECHO_IN_PLACE=1 -DSNESRECOMP_DSP_RECORDS=1 -DSNESRECOMP_DSP_STREAM=1 -DSNESRECOMP_FE_PARK=0 \
    -DSNESRECOMP_DSP_STREAM_STOPGAP=1 -DEIP_NORING=1 \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" "$ROOT/tests/audio/echo_in_place_test.c" "${EIP_SRCS[@]}" \
    "$ROOT/runner/src/snes/dsp_yellow_c.c" -o "$OUT/audio_split_stopgap_test"
"$OUT/echo_in_place_ref_nr" 20000 7 > "$OUT/echo_in_place_ref_nr.txt"
"$OUT/audio_split_stopgap_test" 20000 7 > "$OUT/audio_split_stopgap_test.txt"
cmp "$OUT/echo_in_place_ref_nr.txt" "$OUT/audio_split_stopgap_test.txt"
echo "stopgap model without echo-ring samples matches lockstep"
echo "    (pitch modulation as HLE, SNESRECOMP_DSP_PMOD_HLE: the C model against lockstep built the same way)"
"$CC" -std=gnu11 -O2 -w -DSNESRECOMP_APU_NATIVE=1 -DEIP_NORING=1 -DSNESRECOMP_DSP_PMOD_HLE=1 \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/audio/echo_in_place_test.c" "${EIP_SRCS[@]}" -o "$OUT/echo_in_place_ref_hle"
"$CC" -std=gnu11 -O2 -w -DSNESRECOMP_APU_NATIVE=1 -DSNESRECOMP_APU_DEFER_DSP=1 -DSNESRECOMP_DSP_FRONTEND=1 \
    -DSNESRECOMP_ECHO_IN_PLACE=1 -DSNESRECOMP_DSP_RECORDS=1 -DSNESRECOMP_DSP_STREAM=1 -DSNESRECOMP_FE_PARK=0 \
    -DSNESRECOMP_DSP_PMOD_HLE=1 -DEIP_NORING=1 \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" "$ROOT/tests/audio/echo_in_place_test.c" "${EIP_SRCS[@]}" \
    "$ROOT/runner/src/snes/dsp_yellow_c.c" -o "$OUT/audio_split_hle_test"
"$OUT/echo_in_place_ref_hle" 20000 7 > "$OUT/echo_in_place_ref_hle.txt"
"$OUT/audio_split_hle_test" 20000 7 > "$OUT/audio_split_hle_test.txt"
cmp "$OUT/echo_in_place_ref_hle.txt" "$OUT/audio_split_hle_test.txt"
echo "HLE pitch modulation: audio split matches lockstep"
echo "    (the front end run late, SNESRECOMP_FE_DEFER: a program without echo writes or pitch modulation,"
echo "     with stores into the playing sample data and the directory, against lockstep; and against the"
echo "     same build never late)"
"$CC" -std=gnu11 -O2 -w -DSNESRECOMP_APU_NATIVE=1 -DEIP_LATE=1 -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/audio/echo_in_place_test.c" "${EIP_SRCS[@]}" -o "$OUT/echo_in_place_ref_late"
for defer in 1 0; do
  "$CC" -std=gnu11 -O2 -w -DSNESRECOMP_APU_NATIVE=1 -DSNESRECOMP_APU_DEFER_DSP=1 -DSNESRECOMP_DSP_FRONTEND=1 \
      -DSNESRECOMP_ECHO_IN_PLACE=1 -DSNESRECOMP_DSP_RECORDS=1 -DSNESRECOMP_DSP_STREAM=1 -DSNESRECOMP_FE_PARK=0 \
      -DSNESRECOMP_FE_DEFER=$defer -DEIP_LATE=1 \
      -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" "$ROOT/tests/audio/echo_in_place_test.c" "${EIP_SRCS[@]}" \
      "$ROOT/runner/src/snes/dsp_yellow_c.c" -o "$OUT/audio_split_late_test"
  for every in 500 7; do
    "$OUT/echo_in_place_ref_late" 40000 $every > "$OUT/echo_in_place_ref_late.txt"
    "$OUT/audio_split_late_test" 40000 $every > "$OUT/audio_split_late_test.txt"
    cmp "$OUT/echo_in_place_ref_late.txt" "$OUT/audio_split_late_test.txt"
  done
done
echo "front end run late: audio split matches lockstep"
# (a deliberate error: no store brings the front end up to date; the test must see it)
"$CC" -std=gnu11 -O2 -w -DSNESRECOMP_APU_NATIVE=1 -DSNESRECOMP_APU_DEFER_DSP=1 -DSNESRECOMP_DSP_FRONTEND=1 \
    -DSNESRECOMP_ECHO_IN_PLACE=1 -DSNESRECOMP_DSP_RECORDS=1 -DSNESRECOMP_DSP_STREAM=1 -DSNESRECOMP_FE_PARK=0 \
    -DEIP_LATE=1 '-DAPU_FE_WATCHED(apu,adr)=0' \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" "$ROOT/tests/audio/echo_in_place_test.c" "${EIP_SRCS[@]}" \
    "$ROOT/runner/src/snes/dsp_yellow_c.c" -o "$OUT/audio_split_late_plant"
"$OUT/audio_split_late_plant" 40000 7 > "$OUT/audio_split_late_plant.txt" 2>/dev/null
if cmp -s "$OUT/echo_in_place_ref_late.txt" "$OUT/audio_split_late_plant.txt"; then
  echo "front end run late: the planted error (no watched lines) was NOT caught"; exit 1
fi
echo "front end run late: the planted error (no watched lines) is caught"
echo "    (parked voices on top, SNESRECOMP_FE_PARK: reads, sound RAM, output and, once the voices are"
echo "     out of their parks, the S-DSP's whole state are lockstep's; planted errors: 34 the log not in"
echo "     the order of its samples, 35 a store into a walk with the front end behind it)"
SPLIT_DEFS=(-DSNESRECOMP_APU_NATIVE=1 -DSNESRECOMP_APU_DEFER_DSP=1 -DSNESRECOMP_DSP_FRONTEND=1
            -DSNESRECOMP_ECHO_IN_PLACE=1 -DSNESRECOMP_DSP_RECORDS=1 -DSNESRECOMP_DSP_STREAM=1
            -DSNESRECOMP_FE_PARK=1 -DSNESRECOMP_FE_DEFER=1 -DEIP_SETTLE=1)
for late in 0 1; do
  "$CC" -std=gnu11 -O2 -w -DSNESRECOMP_APU_NATIVE=1 -DEIP_SETTLE=1 -DEIP_LATE=$late \
      -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" "$ROOT/tests/audio/echo_in_place_test.c" "${EIP_SRCS[@]}" \
      -o "$OUT/park_ref$late" &
  "$CC" -std=gnu11 -O2 -w "${SPLIT_DEFS[@]}" -DEIP_LATE=$late \
      -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" "$ROOT/tests/audio/echo_in_place_test.c" "${EIP_SRCS[@]}" \
      "$ROOT/runner/src/snes/dsp_yellow_c.c" -o "$OUT/park_split$late" &
done
for plant in 34 35; do
  after=(); [ $plant = 35 ] && after=(-DSNESRECOMP_FE_WATCH_AFTER=0)   # (it is in the path that uses the watch)
  "$CC" -std=gnu11 -O2 -w "${SPLIT_DEFS[@]}" "${after[@]}" -DSNESRECOMP_FE_WALK_DROPS=0 -DEIP_LATE=1 -DSNESRECOMP_PLANT=$plant \
      -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" "$ROOT/tests/audio/echo_in_place_test.c" "${EIP_SRCS[@]}" \
      "$ROOT/runner/src/snes/dsp_yellow_c.c" -o "$OUT/park_plant$plant" &
done
{ echo '#include <stdint.h>'; echo 'const uint8_t g_spc_var_pages[32] = {'; for i in $(seq 32); do echo 0x55,; done; echo '};'; } > "$OUT/var_pages.c"
# (the same with every store made as the SPC translator's code makes it, SNESRECOMP_TEST_DBT_STORES;
# planted error 37: the pages of the voices' walks are not marked for it)
for late in 0 1; do
  "$CC" -std=gnu11 -O2 -w "${SPLIT_DEFS[@]}" -DEIP_LATE=$late -DSNESRECOMP_TEST_DBT_STORES=1 \
      -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" "$ROOT/tests/audio/echo_in_place_test.c" "${EIP_SRCS[@]}" \
      "$ROOT/runner/src/snes/dsp_yellow_c.c" -o "$OUT/park_dbt$late" &
  # (and with a table of the driver's variables, here every other page: no voice is parked there)
  "$CC" -std=gnu11 -O2 -w "${SPLIT_DEFS[@]}" -DSNESRECOMP_FE_VAR_PAGES=1 -DEIP_LATE=$late \
      -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" "$ROOT/tests/audio/echo_in_place_test.c" "${EIP_SRCS[@]}" \
      "$OUT/var_pages.c" "$ROOT/runner/src/snes/dsp_yellow_c.c" -o "$OUT/park_vars$late" &
  # (and where the watch is made at once, not after some stores: the path that uses it, all the time)
  "$CC" -std=gnu11 -O2 -w "${SPLIT_DEFS[@]}" -DSNESRECOMP_FE_WATCH_AFTER=0 -DSNESRECOMP_FE_WALK_DROPS=0 -DEIP_LATE=$late \
      -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" "$ROOT/tests/audio/echo_in_place_test.c" "${EIP_SRCS[@]}" \
      "$ROOT/runner/src/snes/dsp_yellow_c.c" -o "$OUT/park_watch$late" &
  for t in "" -DSNESRECOMP_TEST_DBT_STORES=1; do   # (and where stores drop walks all the time)
    "$CC" -std=gnu11 -O2 -w "${SPLIT_DEFS[@]}" -DSNESRECOMP_FE_WALK_DROPS=0 -DEIP_LATE=$late $t \
        -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" "$ROOT/tests/audio/echo_in_place_test.c" "${EIP_SRCS[@]}" \
        "$ROOT/runner/src/snes/dsp_yellow_c.c" -o "$OUT/park_all${t:+d}$late" &
  done
done
"$CC" -std=gnu11 -O2 -w "${SPLIT_DEFS[@]}" -DSNESRECOMP_FE_WALK_DROPS=0 -DEIP_LATE=1 -DSNESRECOMP_TEST_DBT_STORES=1 -DSNESRECOMP_PLANT=37 \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" "$ROOT/tests/audio/echo_in_place_test.c" "${EIP_SRCS[@]}" \
    "$ROOT/runner/src/snes/dsp_yellow_c.c" -o "$OUT/park_plant37" &
wait
park_check() {   # which program, steps, a checkpoint every
  "$OUT/park_ref$1" "$2" "$3" > "$OUT/park_ref.txt"
  local k
  for k in split dbt all alld watch vars; do "$OUT/park_$k$1" "$2" "$3" > "$OUT/park_$k.txt" & done
  wait
  for k in split dbt all alld watch vars; do cmp "$OUT/park_ref.txt" "$OUT/park_$k.txt"; done
}
park_check 0 20000 7
park_check 1 40000 7
park_check 1 600000 500
"$OUT/park_plant34" 600000 500 > "$OUT/park_split.txt" 2>/dev/null
if cmp -s "$OUT/park_ref.txt" "$OUT/park_split.txt"; then echo "planted error 34 was NOT caught"; exit 1; fi
"$OUT/park_plant35" 600000 500 > "$OUT/park_split.txt" 2>/dev/null
if cmp -s "$OUT/park_ref.txt" "$OUT/park_split.txt"; then echo "planted error 35 was NOT caught"; exit 1; fi
"$OUT/park_plant37" 600000 500 > "$OUT/park_split.txt" 2>/dev/null
if cmp -s "$OUT/park_ref.txt" "$OUT/park_split.txt"; then echo "planted error 37 was NOT caught"; exit 1; fi
echo "parked voices: audio split matches lockstep, planted errors caught"

echo "    (the lifted driver's stores to its variables made plain, SNESRECOMP_SPC_PLAIN: with four tables of"
echo "     variables, in the sample data, in the directory, in the echo's reach, past the samples' ends; also voices of pitch 0 and"
echo "     echo writes on and off. Every plain store asks all the same, and none may be wrong. Planted"
echo "     errors: 40 the voices not looked at, 41 the echo's pages not looked at, 42 a store into the directory"
echo "     in use, 43 a still voice's pitch written, 48 a voice that leaves its room, 49 its loop not looked at,"
echo "     50 the echo come to a page of variables, 51 a key on latched but not taken)"
python3 - "$OUT" <<'PY'
import sys
# (whole 16-byte lines; in the program, sources are at $1000, samples at $2000-$208f and $2c00-$2c8f, the ring at $6000 or $7000, in the other program anywhere from $3000)
low = list(range(0x0200, 0x0210))
tables = {1: low + list(range(0x2c00, 0x2c90)) + [a for a in range(0xe000, 0xf000) if a >> 4 & 1],
          2: low + list(range(0x1000, 0x1010)) + list(range(0x2000, 0x2090)),
          3: low + [a for a in range(0x3000, 0xf000) if a >> 11 & 3 == 0],
          4: low + list(range(0x2300, 0x2340))}   # (a store may take a sample's end away: its voice runs on, to here)
for k, t in tables.items():
    t.sort()
    pages = [0] * 32
    for a in t: pages[a >> 11] |= 1 << (a >> 8 & 7)
    open("%s/plain_vars%d.c" % (sys.argv[1], k), "w").write("#include <stdint.h>\nconst uint8_t g_spc_var_pages[32] = {%s};\nconst uint16_t g_spc_vars[] = {%s};\nconst uint32_t g_spc_vars_n = %d;\n"
        % (",".join(map(str, pages)), ",".join(map(str, t)), len(t)))
PY
PLAIN_PROG0="-DEIP_LATE=0"; PLAIN_PROG1="-DEIP_LATE=1 -DEIP_MORE=1"
plain_build() {   # output, program, table, more flags
  local o=$1 p=PLAIN_PROG$2 t=$3; shift 3
  "$CC" -std=gnu11 -O2 -w "${SPLIT_DEFS[@]}" ${!p} -DSNESRECOMP_SPC_PLAIN=2 -DSNESRECOMP_FE_VAR_PAGES=1 "$@" \
      -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" "$ROOT/tests/audio/echo_in_place_test.c" "${EIP_SRCS[@]}" \
      "$OUT/plain_vars$t.c" "$ROOT/runner/src/snes/dsp_yellow_c.c" -o "$OUT/$o"
}
for prog in 0 1; do
  p=PLAIN_PROG$prog
  "$CC" -std=gnu11 -O2 -w -DSNESRECOMP_APU_NATIVE=1 -DEIP_SETTLE=1 ${!p} -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
      "$ROOT/tests/audio/echo_in_place_test.c" "${EIP_SRCS[@]}" -o "$OUT/plain_ref$prog" &
  for t in 1 2 3 4; do plain_build plain_$prog$t $prog $t & done
done
wait
for x in "40 1" "41 3" "42 1" "43 1" "48 4" "49 1" "50 3" "51 1"; do set -- $x; plain_build plain_plant$1 1 $2 -DSNESRECOMP_PLANT=$1 & done
wait
for prog in 0 1; do
  "$OUT/plain_ref$prog" 200000 50 > "$OUT/plain_ref$prog.txt" &
  for t in 1 2 3 4; do "$OUT/plain_$prog$t" 200000 50 > "$OUT/plain_$prog$t.txt" 2> "$OUT/plain_$prog$t.err" & done
  wait
  for t in 1 2 3 4; do
    cmp "$OUT/plain_ref$prog.txt" "$OUT/plain_$prog$t.txt"
    grep "plain stores" "$OUT/plain_$prog$t.err"
    grep -q "plain stores: [0-9]*, 0 of them wrong" "$OUT/plain_$prog$t.err"
  done
done
for t in 1 2 3 4; do grep -q "plain stores: [1-9][0-9][0-9][0-9]" "$OUT/plain_1$t.err"; done   # (the second program makes many; the first next to none)
for plant in 40 41 42 43 48 49 50 51; do
  "$OUT/plain_plant$plant" 200000 50 > "$OUT/plain_plant$plant.txt" 2> "$OUT/plain_plant$plant.err" &
done
wait
for plant in 40 41 42 43 48 49 50 51; do
  # (seen in the output, or by the check at each plain store)
  if cmp -s "$OUT/plain_ref1.txt" "$OUT/plain_plant$plant.txt" && grep -q "stores: [0-9]*, 0 of them wrong" "$OUT/plain_plant$plant.err"; then echo "planted error $plant was NOT caught"; exit 1; fi
done
echo "plain stores: audio split matches lockstep, planted errors caught"

echo "=== audio trace history modes ==="
for mode in 0 1 2 3; do
    "$CC" -std=c11 -Wall -Wextra -Werror -O1 \
        -D_POSIX_C_SOURCE=200809L \
        -DSNESRECOMP_AUDIO_TRACE_HISTORY="$mode" \
        -I "$ROOT/runner/src" \
        "$ROOT/tests/audio/audio_trace_history_test.c" \
        "$ROOT/runner/src/audio_trace.c" \
        -o "$OUT/audio_trace_history_test_$mode"
    (cd "$OUT" && "./audio_trace_history_test_$mode")
done

echo "=== audio trace stats clock gate ==="
for mode in 0 1 2 3; do
    "$CC" -std=c11 -Wall -Wextra -Werror -O1 \
        -D_POSIX_C_SOURCE=200809L \
        -DSNESRECOMP_AUDIO_TRACE_HISTORY="$mode" \
        -DSNESRECOMP_AUDIO_TRACE_TEST_WALL_MS=1 \
        -DSNESRECOMP_AUDIO_TRACE_TEST_FOPEN=1 \
        -DSNESRECOMP_AUDIO_TRACE_TEST_GETENV=1 \
        -I "$ROOT/runner/src" \
        "$ROOT/tests/audio/audio_trace_clock_gate_test.c" \
        "$ROOT/runner/src/audio_trace.c" \
        -o "$OUT/audio_trace_clock_gate_test_$mode"
    (cd "$OUT" && env -u SNESRECOMP_AUDIO_STATS \
        "./audio_trace_clock_gate_test_$mode" off)
    (cd "$OUT" && env -u SNESRECOMP_AUDIO_STATS \
        "./audio_trace_clock_gate_test_$mode" snap)
    (cd "$OUT" && env -u SNESRECOMP_AUDIO_STATS \
        "./audio_trace_clock_gate_test_$mode" off-empty)
    (cd "$OUT" && env -u SNESRECOMP_AUDIO_STATS \
        "./audio_trace_clock_gate_test_$mode" snap-empty)
    (cd "$OUT" && env -u SNESRECOMP_AUDIO_STATS \
        "./audio_trace_clock_gate_test_$mode" off-zero)
    (cd "$OUT" && env -u SNESRECOMP_AUDIO_STATS \
        "./audio_trace_clock_gate_test_$mode" snap-zero)
    (cd "$OUT" && env SNESRECOMP_AUDIO_STATS=1 \
        "./audio_trace_clock_gate_test_$mode" stderr)
    (cd "$OUT" && env SNESRECOMP_AUDIO_STATS="audio_trace_clock_gate_stats_$mode.log" \
        "./audio_trace_clock_gate_test_$mode" path)
    (cd "$OUT" && env SNESRECOMP_AUDIO_STATS="audio_trace_clock_gate_fail_$mode.log" \
        SNESRECOMP_AUDIO_TRACE_TEST_FOPEN_FAIL=1 \
        "./audio_trace_clock_gate_test_$mode" open-fail)
done

echo "=== rewind ring (ordering, clamping, what commit discards) ==="
# The snapshot API is stubbed, so this tests the ring rather than re-testing
# the save format the save-state menu already exercises.
"$CC" -std=gnu11 -Wall -Wextra -O1 -D_GNU_SOURCE \
    -I "$ROOT/runner/src" \
    "$ROOT/tests/rewind/rewind_test.c" \
    "$ROOT/runner/src/snes_rewind.c" \
    "$ROOT/runner/src/snes_overlay_draw.c" \
    -o "$OUT/rewind_test"
"$OUT/rewind_test"

echo "=== Super FX state and presentation isolation ==="
"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -I "$ROOT/runner/src" \
    "$ROOT/tests/superfx/enhancement_opt_in_test.c" \
    "$ROOT/runner/src/snes/superfx.c" \
    -o "$OUT/superfx_state_test"
"$OUT/superfx_state_test"

echo "=== ROM patch (IPS/BPS) ==="
"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -I "$ROOT/runner/src" \
    "$ROOT/tests/rom_patch/rom_patch_test.c" \
    "$ROOT/runner/src/rom_patch.c" \
    "$ROOT/runner/src/crc32.c" \
    -o "$OUT/rom_patch_test"
"$OUT/rom_patch_test"

echo "=== Super FX PC hooks ==="
"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -I "$ROOT/runner/src" \
    "$ROOT/tests/superfx/pc_hook_test.c" \
    "$ROOT/runner/src/snes/superfx.c" \
    -o "$OUT/superfx_pc_hook_test"
"$OUT/superfx_pc_hook_test"

# Both include common_rtl.c whole; -fwhole-program drops the host entry
# points they do not exercise instead of linking the full runtime.
RTL_UNIT_FLAGS="-std=c11 -O2 -flto -fwhole-program -ffunction-sections -fdata-sections -DSNESRECOMP_TRACE=0 -D_POSIX_C_SOURCE=200809L -I $ROOT/runner/src"

echo "=== audio delivery + console reset ==="
"$CC" $RTL_UNIT_FLAGS "$ROOT/tests/audio_delivery_test.c" \
    "$ROOT/runner/src/snes/dsp.c" "$ROOT/runner/src/audio_trace.c" \
    "$ROOT/runner/src/snes/apu.c" "$ROOT/runner/src/snes/spc.c" \
    "$ROOT/runner/src/snes/dsp_shadow.c" "$ROOT/runner/src/snes/audio_shadow.c" \
    -Wl,--gc-sections -lm -o "$OUT/audio_delivery_test"
"$OUT/audio_delivery_test"

echo "=== DMA snapshot layouts ==="
"$CC" $RTL_UNIT_FLAGS "$ROOT/tests/dma_snapshot_test.c" \
    "$ROOT/runner/src/snes/dma.c" \
    -Wl,--gc-sections -lm -o "$OUT/dma_snapshot_test"
"$OUT/dma_snapshot_test"

# The lifter (runner/src/snes/lift816.c) and Tier 1's optimizer and C back
# end (tools/n64/t1), each against interp816. Short counts here; the tools
# take larger ones (see docs/n64/LIFTING_TRANSLATOR.md, TIER1_C.md). Each
# also runs once with a planted error, which must be caught. p_test needs a
# ROM and its coverage file, so it is not run here.
must_fail() {
    if "$@" >/dev/null 2>&1; then
        echo "FAIL: planted error not caught: $*" >&2
        exit 1
    fi
}
echo "=== lifter against interp816 ==="
bash "$ROOT/tools/n64/lift/build.sh" "$OUT"
"$OUT/lift_test" 20000 | tail -1
must_fail "$OUT/lift_test" 500 1 1

echo "=== Tier 1 optimizer and C back end against interp816 ==="
bash "$ROOT/tools/n64/t1/build.sh" "$OUT"
"$OUT/o_test" 20000 | tail -1
must_fail "$OUT/o_test" 2000 1 0x43 21
mkdir -p "$OUT/t1c"
export T1_INC="$ROOT/tools/n64/t1" T1_TMP="$OUT/t1c"
"$OUT/c_test" 60 | tail -1
# (c_test exits 1 on a wrong result, 2 when it cannot compile or load: only
# 1 counts as caught.)
set +e; "$OUT/c_test" 10 1 1 >/dev/null 2>&1; rc=$?; set -e
if [ "$rc" -ne 1 ]; then echo "FAIL: c_test planted error: exit $rc, want 1" >&2; exit 1; fi

# Formerly run only by Windows PowerShell scripts (removed with the desktop
# targets).
echo "=== guarded patches ==="
"$CC" -std=c11 -Wall -Wextra -Werror -I "$ROOT/runner/src" \
    "$ROOT/tests/guarded_patch/guarded_patch_test.c" \
    "$ROOT/runner/src/guarded_patch.c" -o "$OUT/guarded_patch_test"
"$OUT/guarded_patch_test"

echo "=== host mesh ==="
"$CC" -std=c11 -Wall -Wextra -Werror -O2 -I "$ROOT/runner/src" \
    "$ROOT/tests/host_mesh/host_mesh_test.c" \
    "$ROOT/runner/src/host_mesh.c" "$ROOT/runner/src/host_mesh_builder.c" \
    -lm -o "$OUT/host_mesh_test"
"$OUT/host_mesh_test"

echo "=== mod audio mixer ==="
"$CC" -std=c11 -Wall -Wextra -Werror -I "$ROOT/runner/src" \
    "$ROOT/tests/mod_audio/mod_audio_test.c" \
    "$ROOT/runner/src/mod_audio.c" -o "$OUT/mod_audio_test"
"$OUT/mod_audio_test"

echo "=== DSP trace gate (trace undefined, 0, 1, cosim) ==="
for variant in "" "-DSNESRECOMP_TRACE=0" "-DSNESRECOMP_TRACE=1" "-DSNES_COSIM=1 -DSNESRECOMP_TRACE=0"; do
    # shellcheck disable=SC2086
    "$CC" $variant -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Werror \
        -Wno-unused-function -ffunction-sections -fdata-sections \
        -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
        "$ROOT/tests/audio/dsp_trace_gate_test.c" \
        "$ROOT/runner/src/snes/dsp.c" "$ROOT/runner/src/snes/dsp_shadow.c" \
        "$ROOT/runner/src/snes/audio_shadow.c" "$ROOT/runner/src/audio_trace.c" \
        $GC_SECTIONS_LINKER -lm -o "$OUT/dsp_trace_gate_test"
    (cd "$OUT" && ./dsp_trace_gate_test 2>/dev/null)
done

echo "=== write-log address spec is read lazily ==="
if [ "$(uname -s)" != Darwin ]; then   # (--wrap is a GNU ld option)
    "$CC" -std=c11 -Wall -Wextra -Wno-unused-parameter \
        -ffunction-sections -fdata-sections \
        -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
        "$ROOT/tests/runtime_dispatch/wlog_addr_lazy_test.c" \
        "$ROOT/runner/src/cpu_state.c" -Wl,--wrap=getenv \
        $GC_SECTIONS_LINKER -lm -o "$OUT/wlog_addr_lazy_test"
    for mode in unset empty invalid; do "$OUT/wlog_addr_lazy_test" "$mode"; done
fi
