# Frame-Model Hosts

This note is for hosts that drive game time with their own frame or scanline
loop and call `interp_bridge_run_loop()` or related bridge entry points
directly. Hosts that use `RtlRunFrame()` normally inherit the framework's timing
contracts and do not need this integration layer.

## Beam Ownership

Use one beam owner. The framework updates `snes->hPos` and `snes->vPos` from
`snes_sync_master_clock()` while interpreted code runs, so a host that also
advances an independent beam can split a frame between two clocks. Device work
derived from only the host-side clock can then miss edges that the bridge-side
clock crossed.

`interp_bridge_run_loop()` and related LLE bridge entry points are therefore not
"CPU only" helpers. While they execute guest instructions, they also advance the
shared `Snes` beam to the interpreted CPU master clock. Prefer scheduling host
device work from that shared `Snes` beam state, or keep a single explicit
host-owned beam and audit every framework edge that must be called manually.

Frame-model hosts that own HBlank/VBlank edges are responsible for hardware
work normally driven by the framework timeline, including:

- `ppu_checkOverscan()` and `ppu_handleVblank()` at VBlank entry.
- NMI and automatic joypad-poll handling at the documented hardware edge.
- `dma_initHdma(snes->dma)` on frame wrap and `dma_doHdma(snes->dma)` once per
  visible HBlank when using LLE HDMA.
- APU catch-up at a cadence that does not depend on one frame-sized catch-up
  call.

Choose one owner for the read-clear `$4210.7` (RDNMI) edge as well. Beam-owned
hosts keep the default `snes_set_rdnmi_beam_enabled(true)`. A custom frame host
that supplies its own `snes->inNmi` pulse selects
`snes_set_rdnmi_beam_enabled(false)` during setup. Otherwise a guest can consume
the manual pulse, then observe a second beam-latched edge before the next
host frame refreshes input. Manual hosts must supply their edge independently
of NMITIMEN; that register controls interrupt delivery, not RDNMI visibility.

This selects ownership rather than disabling beam progression. IRQ/HDMA,
joypad timing and raster field observers retain their existing behavior.
Reading RDNMI still clears both pending fields; a stale serialized beam latch
is ignored under manual ownership. The choice is host configuration outside
guest save states: select it when setting up a host and restore the proper
policy when switching host models in the same process.

## HDMA on the beam

Interpreted and translated code advances the SNES beam from guest master cycles in
`snes_sync_master_clock()` / `snes_advance_beam()`. HDMA is part of that hardware
timeline, not a PPU draw-only effect:

- `$420C` updates the persistent HDMA enable mask (`DmaChannel::hdmaActive`).
- At the start of a new frame (`v=0, h=0` after the `261 -> 0` wrap), the DMA
  core initializes each enabled channel from its current A address and clears
  per-frame completion state.
- On visible scanlines only, the beam step splits at `h=1024` and runs one HDMA
  line transfer for every enabled, non-terminated channel.
- Synthetic `$4212` polling advances only the reported beam position; it must
  not run HDMA tables.

Hosts that use `RtlRunFrame()` or otherwise let `snes_sync_master_clock()` own
the beam get this automatically. A frame-model host that owns `hPos`/`vPos` and
drives guest code through `interp_bridge_run_loop()` directly must call the same
DMA entry points at the same hardware edges: `dma_initHdma(snes->dma)` at frame
start, after the `261 -> 0` wrap has observed the current `$420C` enable mask,
and `dma_doHdma(snes->dma)` once per visible scanline at HBlank (`h == 1024`).
Do not call `dma_startDma(dma, 0, true)` for frame init; that writes `$420C=0`
semantics and clears the persistent HDMA enable mask the frame init needs to
latch.

Presentation-time game code can still replay HDMA with `SimpleHdma` immediately
around `ppu_runLine()` so scanline rendering sees the correct per-line PPU
registers. That path is separate from the bus-time walker; do not move HDMA
execution unconditionally into `ppu_runLine()` or existing game draw functions
will double-apply their `SimpleHdma_DoLine()` calls.

## Beam-Aligned Driver and the Raster Journal

`runner/src/beam_frame_driver.h` is the framework's driver for whole-program
LLE ports. The N64 host runs every frame through it (`n64/src/n64_host.c`);
the desktop `tools/new_project` scaffolds that also called it were removed on
2026-11-12. One host frame is one
PPU field, ending where the beam reaches V=225; interrupts (raster H/V matches
and a coprocessor's IRQ line) are taken in the CPU half at the beam position
they latch at; parked time runs the beam, APU and coprocessors; and the field
is rasterized from the raster journal with the real HDMA unit. Two rules it
encodes, both learned from Doom's raster chain:

- Measure the boundary from the beam, not from a CPU-time grid, and never walk
  the beam past it: CPU clocks spent beyond V=225 belong to the next field.
- Do not deliver an interrupt once the CPU clock is past the boundary. With the
  deadline spent, the handler yields at its first instruction and the next
  delivery stacks a second interrupt frame on top of it.

The raster journal (`ppu_raster*`, ppu.c) records every display-register write
-- `$2100-$2133` except the VRAM/CGRAM/OAM data ports, plus HDMAEN -- with its
beam line, from `ppu_write` itself, so CPU stores, DMA and beam HDMA are all
seen. The beam cuts it into fields at V=225 (`ppu_rasterFieldBoundary`), not
the host: a CPU half may legitimately run past V=225 (Doom DMAs its frame from
line 199 into the next field's top border), and those writes belong to the
next field. A host arms it with `ppu_rasterBegin`, and brackets its render loop
with `ppu_rasterRenderBegin`, `ppu_rasterApplyLine` per line and
`ppu_rasterRenderEnd`, which reapplies the writes made since the field ended.

## APU Pacing

Whole-program hosts using the beam driver must wire its `state_save`,
`state_load`, `state_loaded`, `state_identity` and `state_preflight` callbacks
into `RtlGameInfo`, as the scaffold did (removed 2026-11-12), and use its reset hook for
both session and hardware reset. The device-only RTLS stream does not contain
the CPU registers or execution cursor. The guarded beam-driver
extension preserves those, the bridge's scheduling context and beam debt.
Device-only or malformed states are rejected before restoration. The chunk
is build-specific; old-state conversion is not part of this contract.

`snes_catchupApu()` has a per-call runaway clamp. That guard assumes callers
catch up regularly; a host that batches an entire frame into one call can discard
part of the requested SPC time. Frame-model hosts should catch up the APU at
smaller timing slices or use the framework frame runner that owns the audio
timeline.

Ordinary SNES interpreter fallback still applies relative bridge catch-up for
interpreted CPU time. Only the active SA-1 absolute frame timeline suppresses
that relative catch-up, because its port accesses and frame boundary sync to the
same guest timestamp. Hosts outside that model should not assume bridge exits
alone have advanced all deferred SPC time; flush or catch up at explicit
integration points.

## Bridge Hooks

`interp_bridge_set_pre_opcode_hook()` is the supported pre-opcode extension
point. The older `interp816_opcode_hook` symbol is a legacy no-op and is not
called by the bridge.

`interp_bridge_run_interrupt()` expects the caller to have already pushed the
hardware interrupt frame, for example with `cpu_push_interrupt_frame_at()`. If
the host has not materialized that frame, use the normal resume path after
pushing it rather than entering the interrupt body directly.
