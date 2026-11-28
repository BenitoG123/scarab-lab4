/***************************************************************************************
 * File         : pref_delta.c
 * Description  : Per-PC repeating-delta prefetcher (see pref_delta.h)
 ***************************************************************************************/

#include "prefetcher//pref_delta.h"

#include <string.h>

#include "globals/assert.h"
#include "globals/global_defs.h"
#include "globals/global_types.h"
#include "globals/global_vars.h"
#include "globals/utils.h"

#include "debug/debug.param.h"
#include "debug/debug_macros.h"
#include "debug/debug_print.h"

#include "core.param.h"
#include "general.param.h"
#include "memory/memory.param.h"
#include "prefetcher//pref_delta.param.h"
#include "prefetcher/pref.param.h"

#include "libs/hash_lib.h"
#include "libs/list_lib.h"
#include "prefetcher/pref_common.h"

#include "op.h"
#include "statistics.h"

/*
   Delta prefetcher: for each load PC keep the last DELTA_HIST_N line deltas. If the history is
   a repeating pattern of period 1..3 (e.g. +2,+2,+1,+2,+2,+1), predict the following deltas by
   continuing the pattern and prefetch along it. Training uses both hits and misses; entries are
   only allocated on a miss.
*/

delta_prefetchers delta_prefetche_array;

void pref_delta_init(HWP* hwp) {
  if (!pref_hwp_enabled(hwp))
    return;
  hwp->hwp_info->enabled = TRUE;

  if (pref_hwp_instance_enabled(hwp, PREF_TRAIN_LEVEL_DCACHE)) {
    HWP_Type dcache_dest = pref_hwp_instance_dest(hwp, PREF_TRAIN_LEVEL_DCACHE);
    delta_prefetche_array.delta_hwp_core_dcache = (Pref_Delta*)calloc(NUM_CORES, sizeof(Pref_Delta));
    for (uns i = 0; i < NUM_CORES; i++)
      delta_prefetche_array.delta_hwp_core_dcache[i].type = dcache_dest;
    init_delta(hwp, delta_prefetche_array.delta_hwp_core_dcache);
  }
  if (pref_hwp_instance_enabled(hwp, PREF_TRAIN_LEVEL_UMLC)) {
    HWP_Type umlc_dest = pref_hwp_instance_dest(hwp, PREF_TRAIN_LEVEL_UMLC);
    delta_prefetche_array.delta_hwp_core_umlc = (Pref_Delta*)calloc(NUM_CORES, sizeof(Pref_Delta));
    for (uns i = 0; i < NUM_CORES; i++)
      delta_prefetche_array.delta_hwp_core_umlc[i].type = umlc_dest;
    init_delta(hwp, delta_prefetche_array.delta_hwp_core_umlc);
  }
  if (pref_hwp_instance_enabled(hwp, PREF_TRAIN_LEVEL_UL1)) {
    HWP_Type ul1_dest = pref_hwp_instance_dest(hwp, PREF_TRAIN_LEVEL_UL1);
    delta_prefetche_array.delta_hwp_core_ul1 = (Pref_Delta*)calloc(NUM_CORES, sizeof(Pref_Delta));
    for (uns i = 0; i < NUM_CORES; i++)
      delta_prefetche_array.delta_hwp_core_ul1[i].type = ul1_dest;
    init_delta(hwp, delta_prefetche_array.delta_hwp_core_ul1);
  }
}

void init_delta(HWP* hwp, Pref_Delta* delta_hwp_core) {
  uns8 proc_id;

  ASSERT(0, (PREF_DELTA_TABLE_N & (PREF_DELTA_TABLE_N - 1)) == 0);  // must be a power of two
  for (proc_id = 0; proc_id < NUM_CORES; proc_id++) {
    delta_hwp_core[proc_id].hwp_info = hwp->hwp_info;
    delta_hwp_core[proc_id].table = (Delta_Table_Entry*)calloc(PREF_DELTA_TABLE_N, sizeof(Delta_Table_Entry));
  }
}

void pref_delta_ul1_hit(uns8 proc_id, Addr lineAddr, Addr loadPC, uns32 global_hist) {
  pref_delta_train(&delta_prefetche_array.delta_hwp_core_ul1[proc_id], proc_id, lineAddr, loadPC, TRUE);
}

void pref_delta_ul1_miss(uns8 proc_id, Addr lineAddr, Addr loadPC, uns32 global_hist) {
  pref_delta_train(&delta_prefetche_array.delta_hwp_core_ul1[proc_id], proc_id, lineAddr, loadPC, FALSE);
}

void pref_delta_umlc_hit(uns8 proc_id, Addr lineAddr, Addr loadPC, uns32 global_hist) {
  pref_delta_train(&delta_prefetche_array.delta_hwp_core_umlc[proc_id], proc_id, lineAddr, loadPC, TRUE);
}

void pref_delta_umlc_miss(uns8 proc_id, Addr lineAddr, Addr loadPC, uns32 global_hist) {
  pref_delta_train(&delta_prefetche_array.delta_hwp_core_umlc[proc_id], proc_id, lineAddr, loadPC, FALSE);
}

/* Dcache (L1D) training: the dl0 dispatcher carries no proc_id. */
void pref_delta_dl0_hit(Addr lineAddr, Addr loadPC) {
  pref_delta_train(&delta_prefetche_array.delta_hwp_core_dcache[0], 0, lineAddr, loadPC, TRUE);
}

void pref_delta_dl0_miss(Addr lineAddr, Addr loadPC) {
  pref_delta_train(&delta_prefetche_array.delta_hwp_core_dcache[0], 0, lineAddr, loadPC, FALSE);
}

/* Table index / tag: different bit slices of the PC so aliasing in the index is caught by the tag. */
static uns delta_index(Addr pc) {
  Addr x = pc >> 2;
  return (uns)((x ^ (x >> 10) ^ (x >> 20)) & (PREF_DELTA_TABLE_N - 1));
}

static uns16 delta_tag(Addr pc) {
  Addr x = pc >> 2;
  return (uns16)(((x >> 3) ^ (x >> 13) ^ (x >> 23)) & 0xFFF);
}

/* Returns the smallest period p (1..DELTA_MAX_PERIOD) such that the whole history repeats with
   period p, or 0 if none. Needs max(2p, 3) deltas, i.e. one full verified repeat. */
static uns delta_find_period(const Delta_Table_Entry* e) {
  for (uns p = 1; p <= DELTA_MAX_PERIOD; p++) {
    uns need = (2 * p > 3) ? 2 * p : 3;
    if (e->count < need)
      continue;
    Flag ok = TRUE;
    for (uns i = 0; i + p < e->count; i++) {
      if (e->deltas[i] != e->deltas[i + p]) {
        ok = FALSE;
        break;
      }
    }
    if (ok)
      return p;
  }
  return 0;
}

void pref_delta_train(Pref_Delta* delta_hwp, uns8 proc_id, Addr lineAddr, Addr loadPC, Flag is_hit) {
  if (loadPC == 0)
    return;

  Addr line = lineAddr >> LOG2(DCACHE_LINE_SIZE);
  uns32 line32 = (uns32)line;
  Delta_Table_Entry* e = &delta_hwp->table[delta_index(loadPC)];
  uns16 tag = delta_tag(loadPC);

  if (!e->valid || e->tag != tag) {
    if (is_hit)  // only allocate on a miss
      return;
    memset(e, 0, sizeof(*e));
    e->valid = TRUE;
    e->tag = tag;
    e->last_line = line32;
    return;
  }

  int diff = (int)(line32 - e->last_line);
  if (diff == 0)  // same line again
    return;
  e->last_line = line32;

  if (diff > DELTA_MAX_ABS || diff < -DELTA_MAX_ABS) {  // too far to be a pattern: restart
    e->count = 0;
    e->conf = 0;
    e->period = 0;
    e->pf_steps = 0;
    return;
  }

  for (int i = DELTA_HIST_N - 1; i > 0; i--)
    e->deltas[i] = e->deltas[i - 1];
  e->deltas[0] = (signed char)diff;
  if (e->count < DELTA_HIST_N)
    e->count++;

  uns p = delta_find_period(e);
  if (p == 0) {
    if (e->conf > 0)
      e->conf--;
    e->period = 0;
    e->pf_steps = 0;
    return;
  }
  if (p != e->period) {
    e->period = (uns8)p;
    e->pf_steps = 0;
  }
  if (e->conf < 3)
    e->conf++;
  if (e->conf < PREF_DELTA_CONF_MIN)
    return;

  /* This access consumed one predicted step. When nothing is outstanding, restart at the demand line. */
  if (e->pf_steps > 0)
    e->pf_steps--;
  if (e->pf_steps == 0) {
    e->pf_line = line32;
  }

  uns degree = PREF_DELTA_DEGREE;
  if (e->conf < 3 && degree > 1)
    degree = degree / 2;

  for (uns n = 0; n < degree && e->pf_steps < PREF_DELTA_DISTANCE; n++) {
    /* pf_steps predicted steps are already outstanding, so the next one is step number pf_steps of the
       pattern. The newest delta is deltas[0], so step 0 of the pattern is deltas[period - 1]. */
    int step = e->deltas[e->period - 1 - (e->pf_steps % e->period)];
    uns32 next = e->pf_line + (uns32)step;
    Addr target = (Addr)((long long)line + (int)(next - line32));
    if (!pref_addto_dest_req_queue(proc_id, delta_hwp->type, target, delta_hwp->hwp_info->id))
      break;  // queue full
    e->pf_line = next;
    e->pf_steps++;
  }
}
