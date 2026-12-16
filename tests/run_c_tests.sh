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
"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -D_POSIX_C_SOURCE=200809L -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/interp816/tier2_capture_test.c" \
    "$ROOT/runner/src/sha256.c" "$ROOT/runner/src/snes/tier2_capture.c" \
    -o "$OUT/tier2_capture_test"
(cd "$OUT" && ./tier2_capture_test disabled)
(cd "$OUT" && ./tier2_capture_test lifecycle)
(cd "$OUT" && ./tier2_capture_test)

"$CC" -std=c11 -Wall -Wextra -Wno-unused-parameter -O1 \
    -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/interp816/interp816_test.c" \
    "$ROOT/runner/src/snes/interp816.c" \
    -o "$OUT/interp816_test"
"$OUT/interp816_test"

"$CC" -std=c11 -Wall -Wextra -Wno-unused-parameter -O1 \
    -D_POSIX_C_SOURCE=200809L -DSNESRECOMP_TIER2_TEST=1 \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/interp816/bridge_test.c" \
    "$ROOT/runner/src/snes/interp816.c" \
    "$ROOT/runner/src/sha256.c" "$ROOT/runner/src/snes/tier2_capture.c" \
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
    "$ROOT/runner/src/sha256.c" "$ROOT/runner/src/snes/tier2_capture.c" \
    "$ROOT/runner/src/snes/interp816.c" \
    -o "$OUT/sa1_test"
"$OUT/sa1_test"

"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -DSNESRECOMP_SA1_TIMER_NATIVE=1 \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/sa1/sa1_test.c" \
    "$ROOT/runner/src/snes/sa1.c" \
    "$ROOT/runner/src/sha256.c" "$ROOT/runner/src/snes/tier2_capture.c" \
    "$ROOT/runner/src/snes/interp816.c" \
    -o "$OUT/sa1_test_native"
"$OUT/sa1_test_native"

"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/sa1/timer_span_test.c" \
    "$ROOT/runner/src/sha256.c" "$ROOT/runner/src/snes/tier2_capture.c" \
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

echo "=== runtime dispatch ==="
"$CC" -std=c11 -Wall -Wextra -ffunction-sections -fdata-sections \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/runtime_dispatch/known_lle_entry_test.c" \
    "$ROOT/runner/src/cpu_state.c" \
    "$ROOT/runner/src/snes/cart.c" \
    "$ROOT/runner/src/snes/sdd1.c" \
    "$ROOT/runner/src/snes/cx4.c" \
    "$ROOT/runner/src/snes/dsp1.c" \
    "$ROOT/runner/src/snes/dsp1_hle.c" \
    "$ROOT/runner/src/snes/sa1.c" \
    "$ROOT/runner/src/sha256.c" "$ROOT/runner/src/snes/tier2_capture.c" \
    "$ROOT/runner/src/snes/interp816.c" \
    $GC_SECTIONS_LINKER -lm -o "$OUT/known_lle_entry_test"
"$OUT/known_lle_entry_test"

echo "=== production diagnostic gates ==="
"$CC" -std=c11 -Wall -Wextra -Werror \
    -ffunction-sections -fdata-sections \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/runtime_dispatch/diagnostic_gates_test.c" \
    "$ROOT/runner/src/common_cpu_infra.c" \
    $GC_SECTIONS_LINKER -o "$OUT/diagnostic_gates_test"
"$OUT/diagnostic_gates_test"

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
for cfg in "" "-DSNESRECOMP_APU_DEFER_DSP=1"; do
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
"$CC" -std=gnu11 -O2 -w \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/audio/dsp_fe_park_test.c" \
    "$ROOT/runner/src/snes/dsp_frontend.c" "$ROOT/runner/src/snes/dsp.c" \
    "$ROOT/runner/src/snes/dsp_shadow.c" "$ROOT/runner/src/snes/audio_shadow.c" \
    "$ROOT/runner/src/audio_trace.c" -o "$OUT/dsp_fe_park_test"
"$OUT/dsp_fe_park_test"

echo "=== The S-DSP as a mixer (dsp_mix.c): equal to the S-DSP when nothing changes inside a round ==="
"$CC" -std=gnu11 -O2 -w -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tools/n64/mix/mix_check.c" "$ROOT/runner/src/snes/spc.c" "$ROOT/runner/src/snes/dsp.c" \
    "$ROOT/runner/src/snes/dsp_mix.c" "$ROOT/runner/src/snes/dsp_frontend.c" "$ROOT/runner/src/snes/dsp_voices.c" "$ROOT/runner/src/snes/dsp_shadow.c" "$ROOT/runner/src/snes/audio_shadow.c" \
    "$ROOT/runner/src/audio_trace.c" -lm -o "$OUT/mix_check"
"$OUT/mix_check" --self 32
"$OUT/mix_check" --self 16
echo "    (the voices model a frame behind, reading through the selective undo ledger, with stores into the"
echo "     sample data the voices play; and the same with no page watched, which must fail)"
DV_POKE=1 "$OUT/mix_check" --self 32
if DV_POKE=1 DV_PLANT=2 "$OUT/mix_check" --self 32 > "$OUT/dv_plant.txt"; then
  echo "the voices model: the planted error (no page watched) was NOT caught"; exit 1
fi
echo "the voices model: the planted error (no page watched) is caught"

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
echo "    (parked voices, the default: the sound is not lockstep's sample for sample, by design; the"
echo "     front end and the S-DSP model must stay in step, so no record may be missing)"
"$CC" -std=gnu11 -O2 -w -DSNESRECOMP_APU_NATIVE=1 -DSNESRECOMP_APU_DEFER_DSP=1 -DSNESRECOMP_DSP_FRONTEND=1 \
    -DSNESRECOMP_ECHO_IN_PLACE=1 -DSNESRECOMP_DSP_RECORDS=1 -DSNESRECOMP_DSP_STREAM=1 -DSNESRECOMP_FE_PARK=1 \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" "$ROOT/tests/audio/echo_in_place_test.c" "${EIP_SRCS[@]}" \
    "$ROOT/runner/src/snes/dsp_yellow_c.c" -o "$OUT/audio_split_park_test"
for every in 500 7; do
  "$OUT/audio_split_park_test" 20000 $every > "$OUT/audio_split_park_test.txt" 2> "$OUT/audio_split_park_test.err"
  cat "$OUT/audio_split_park_test.err"
  grep -q " 0 unsupported, 0 missing records" "$OUT/audio_split_park_test.err"
done
echo "audio split with parked voices: every record in step"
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

echo "=== The S-DSP as a mixer behind the audio split (dsp_yellow_mix.c): the late program against lockstep ==="
echo "    (what the SPC can see and the state handed back must be lockstep's at every checkpoint; the sound"
echo "     must be lockstep's exactly with rounds of 1 sample, and is measured with rounds of 32)"
"$CC" -std=gnu11 -O2 -w -DSNESRECOMP_APU_NATIVE=1 -DEIP_LATE=1 -DEIP_MIX=1 -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/audio/echo_in_place_test.c" "${EIP_SRCS[@]}" -o "$OUT/mix_split_ref"
EIP_OUT="$OUT/mix_split_ref.raw" "$OUT/mix_split_ref" 40000 500 > "$OUT/mix_split_ref.txt"
for round in 1 32; do
  "$CC" -std=gnu11 -O2 -w -DSNESRECOMP_APU_NATIVE=1 -DSNESRECOMP_APU_DEFER_DSP=1 -DSNESRECOMP_DSP_FRONTEND=1 \
      -DSNESRECOMP_ECHO_IN_PLACE=1 -DSNESRECOMP_DSP_RECORDS=1 -DSNESRECOMP_DSP_STREAM=1 -DSNESRECOMP_FE_PARK=0 \
      -DSNESRECOMP_FE_DEFER=1 -DSNESRECOMP_YELLOW_MIX=1 -DSNESRECOMP_YMIX_ROUND=$round -DEIP_LATE=1 -DEIP_MIX=1 \
      -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" "$ROOT/tests/audio/echo_in_place_test.c" "${EIP_SRCS[@]}" \
      "$ROOT/runner/src/snes/dsp_mix.c" "$ROOT/runner/src/snes/dsp_yellow_mix.c" -o "$OUT/mix_split_test"
  EIP_OUT="$OUT/mix_split_test.raw" "$OUT/mix_split_test" 40000 500 > "$OUT/mix_split_test.txt"
  cmp "$OUT/mix_split_ref.txt" "$OUT/mix_split_test.txt"
  if [ $round = 1 ]; then python3 "$ROOT/tests/audio/closeness.py" "$OUT/mix_split_ref.raw" "$OUT/mix_split_test.raw" 999
  else python3 "$ROOT/tests/audio/closeness.py" "$OUT/mix_split_ref.raw" "$OUT/mix_split_test.raw" 12; fi
done
echo "the mixer behind the audio split: the control side is lockstep's"

echo "=== The same with the rounds from the voices model on the posted log (SNESRECOMP_YELLOW_VOX, the earless DSP asleep) ==="
for round in 1 32; do
  "$CC" -std=gnu11 -O2 -w -DSNESRECOMP_APU_NATIVE=1 -DSNESRECOMP_APU_DEFER_DSP=1 -DSNESRECOMP_DSP_FRONTEND=1 \
      -DSNESRECOMP_ECHO_IN_PLACE=1 -DSNESRECOMP_DSP_RECORDS=1 -DSNESRECOMP_DSP_STREAM=1 -DSNESRECOMP_FE_PARK=0 \
      -DSNESRECOMP_FE_DEFER=1 -DSNESRECOMP_YELLOW_MIX=1 -DSNESRECOMP_YELLOW_VOX=1 -DSNESRECOMP_YMIX_ROUND=$round \
      -DEIP_LATE=1 -DEIP_MIX=1 -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" "$ROOT/tests/audio/echo_in_place_test.c" \
      "${EIP_SRCS[@]}" "$ROOT/runner/src/snes/dsp_mix.c" "$ROOT/runner/src/snes/dsp_voices.c" \
      "$ROOT/runner/src/snes/dsp_yellow_mix.c" -o "$OUT/vox_split_test"
  EIP_OUT="$OUT/vox_split_test.raw" "$OUT/vox_split_test" 40000 500 > "$OUT/vox_split_test.txt"
  cmp "$OUT/mix_split_ref.txt" "$OUT/vox_split_test.txt"
  if [ $round = 1 ]; then python3 "$ROOT/tests/audio/closeness.py" "$OUT/mix_split_ref.raw" "$OUT/vox_split_test.raw" 999
  else python3 "$ROOT/tests/audio/closeness.py" "$OUT/mix_split_ref.raw" "$OUT/vox_split_test.raw" 12; fi
done
echo "the voices behind the audio split: the control side is lockstep's"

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

echo "=== program module registry ==="
"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" \
    "$ROOT/tests/program_module/program_module_test.c" \
    "$ROOT/runner/src/program_module.c" \
    "$ROOT/runner/src/sha256.c" \
    -o "$OUT/program_module_test"
"$OUT/program_module_test"

echo "=== ROM patch (IPS/BPS) ==="
"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -I "$ROOT/runner/src" \
    "$ROOT/tests/rom_patch/rom_patch_test.c" \
    "$ROOT/runner/src/rom_patch.c" \
    "$ROOT/runner/src/crc32.c" \
    -o "$OUT/rom_patch_test"
"$OUT/rom_patch_test"

echo "=== content variants + selector ==="
"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -I "$ROOT/runner/src" -I "$ROOT/runner/src/snes" -I "$ROOT/third_party" \
    "$ROOT/tests/content_variant/content_variant_test.c" \
    "$ROOT/runner/src/content_variant.c" \
    "$ROOT/runner/src/variant_selector.c" \
    "$ROOT/runner/src/program_module.c" \
    "$ROOT/runner/src/rom_patch.c" \
    "$ROOT/runner/src/crc32.c" \
    "$ROOT/runner/src/sha256.c" \
    "$ROOT/runner/src/snes_overlay_draw.c" \
    -o "$OUT/content_variant_test"
(cd "$OUT" && "$OUT/content_variant_test")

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
