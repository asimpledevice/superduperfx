/* Scene builder on the RSP: the libdragon half (rsp_scene.S). */
#include "scene_rsp.h"

#include <libdragon.h>
#include <malloc.h>
#include <stdlib.h>
#include <string.h>

#include "scene_layout.h"

DEFINE_RSP_UCODE(rsp_scene);

typedef struct __attribute__((packed, aligned(16))) {
  uint32_t vram, cache;
  uint16_t hs, vs;
  uint8_t xsc, wsh;
  uint16_t tileadr;
  uint8_t r0, r1, prio, big;
  uint16_t sx0, sx1, ox, oy;
  uint32_t result;
  uint32_t empty, pad2[3];
} SceneJob;
_Static_assert(sizeof(SceneJob) == SCJ_SIZE, "scene job layout");
/* A command covers at most 32 rows (n64_ppu_draw.c): five tile rows of 33
 * tiles, 56 bytes of RDP commands each, plus its own syncs, must fit in the
 * room Red requires before starting it. */
_Static_assert(5 * 33 * 56 + 64 < SCENE_RDP_ROOM, "a scene command must fit SCENE_RDP_ROOM");
_Static_assert(SCENE_TILES_MAX * 56 + 64 < SCENE_RDP_ROOM, "a tile list command must fit SCENE_RDP_ROOM");
_Static_assert(STJ_RESULT == SCJ_RESULT, "both commands report through the same field");

enum { kJobs = 1024 };   /* ring: far more than a frame's passes */

static uint32_t s_ovl;
static SceneJob *s_jobs;
static unsigned s_next;

uint32_t n64_scene_rsp_room_waits(void) {
  /* The overlay's saved state, as of its last switch out (statistics). */
  const uint32_t *st = UncachedAddr(rspq_overlay_get_state(&rsp_scene));
  return st[0];
}

void n64_scene_rsp_init(void) {
  s_ovl = rspq_overlay_register(&rsp_scene);
  s_jobs = memalign(16, sizeof(SceneJob) * kJobs);
  if (!s_jobs) abort();
  memset(s_jobs, 0, sizeof(SceneJob) * kJobs);
  data_cache_hit_writeback_invalidate(s_jobs, sizeof(SceneJob) * kJobs);
}

void n64_scene_rsp_bg(const uint16_t *vram, const uint8_t *cache, const uint8_t *empty,
                      uint16_t hs, uint16_t vs,
                      uint8_t xsc, int bpp, int big, uint16_t tileadr, int r0, int r1, int prio,
                      int sx0, int sx1, int ox, int oy) {
  SceneJob *j = UncachedAddr(&s_jobs[s_next++ % kJobs]);
  j->vram = PhysicalAddr(vram);
  j->cache = PhysicalAddr(cache);
  j->hs = hs;
  j->vs = vs;
  j->xsc = xsc;
  j->wsh = bpp == 4 ? 4 : 3;
  j->tileadr = tileadr;
  j->r0 = (uint8_t)r0;
  j->r1 = (uint8_t)r1;
  j->prio = (uint8_t)prio;
  j->big = big ? 1 : 0;
  j->sx0 = (uint16_t)sx0;
  j->sx1 = (uint16_t)sx1;
  j->ox = (uint16_t)ox;
  j->oy = (uint16_t)oy;
  j->result = 0;
  j->empty = empty ? PhysicalAddr(empty) : 0;
  rspq_write(s_ovl, 0, PhysicalAddr(j));
}

void n64_scene_rsp_tiles(const void *records, int n, const uint8_t *cache, const uint8_t *empty,
                         int ox, int oy) {
  SceneJob *j = UncachedAddr(&s_jobs[s_next++ % kJobs]);
  uint8_t *b = (uint8_t *)j;
  memset(b, 0, sizeof *j);
  *(uint32_t *)(b + STJ_LIST) = PhysicalAddr(records);
  *(uint32_t *)(b + STJ_CACHE) = PhysicalAddr(cache);
  *(uint16_t *)(b + STJ_N) = (uint16_t)n;
  *(uint16_t *)(b + STJ_OX) = (uint16_t)ox;
  *(uint16_t *)(b + STJ_OY) = (uint16_t)oy;
  *(uint32_t *)(b + STJ_EMPTY) = empty ? PhysicalAddr(empty) : 0;
  rspq_write(s_ovl, 1, PhysicalAddr(j));
}

void n64_scene_rsp_obj(const void *oam, const uint8_t *cache, const uint8_t *empty,
                       unsigned adr1, unsigned adr2, int small, int large, int prio, unsigned first,
                       int r0, int r1, int sx0, int sx1, int ox, int oy) {
  SceneJob *j = UncachedAddr(&s_jobs[s_next++ % kJobs]);
  uint8_t *b = (uint8_t *)j;
  memset(b, 0, sizeof *j);
  *(uint32_t *)(b + SOJ_OAM) = PhysicalAddr(oam);
  *(uint32_t *)(b + STJ_CACHE) = PhysicalAddr(cache);
  *(uint16_t *)(b + STJ_OX) = (uint16_t)ox;
  *(uint16_t *)(b + STJ_OY) = (uint16_t)oy;
  *(uint32_t *)(b + STJ_EMPTY) = empty ? PhysicalAddr(empty) : 0;
  *(uint16_t *)(b + SOJ_ADR1) = (uint16_t)adr1;
  *(uint16_t *)(b + SOJ_ADR2) = (uint16_t)adr2;
  b[SOJ_R0] = (uint8_t)r0;
  b[SOJ_R1] = (uint8_t)r1;
  b[SOJ_PRIO] = (uint8_t)prio;
  b[SOJ_FIRST] = (uint8_t)first;
  *(uint16_t *)(b + SOJ_SX0) = (uint16_t)sx0;
  *(uint16_t *)(b + SOJ_SX1) = (uint16_t)sx1;
  b[SOJ_SIZES] = (uint8_t)small;
  b[SOJ_SIZES + 1] = (uint8_t)large;
  rspq_write(s_ovl, 2, PhysicalAddr(j));
}
