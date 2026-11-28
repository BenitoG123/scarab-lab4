/***************************************************************************************
 * File         : pref_delta.h
 * Description  : Per-PC repeating-delta prefetcher. Learns a short repeating pattern of
 *                line deltas (period 1..3, e.g. +2,+2,+1) for each load PC and prefetches
 *                along the pattern. Confidence-gated.
 *
 * Hardware cost per table entry (bits):
 *   tag 12 + valid 1 + conf 2 + count 3 + period 2 + pf_steps 5
 *   + last_line 32 + pf_line 32 + 6 deltas x 8 = 137 bits
 *   1024 entries = 140,288 bits = 17.1 KB (limit is 256 KB)
 ***************************************************************************************/
#ifndef __PREF_DELTA_H__
#define __PREF_DELTA_H__

#include "pref_common.h"

#define DELTA_HIST_N 6
#define DELTA_MAX_PERIOD 3
#define DELTA_MAX_ABS 127

typedef struct Delta_Table_Entry_Struct {
  Flag valid;
  uns16 tag;
  uns8 conf;      // 0..3
  uns8 count;     // number of valid deltas in history (0..DELTA_HIST_N)
  uns8 period;    // detected period (0 = none)
  uns8 pf_steps;  // predicted steps already prefetched beyond the demand stream
  uns32 last_line;
  uns32 pf_line;  // furthest line prefetched so far
  signed char deltas[DELTA_HIST_N];  // deltas[0] is the newest
} Delta_Table_Entry;

typedef struct Pref_Delta_Struct {
  HWP_Info* hwp_info;
  Delta_Table_Entry* table;
  HWP_Type type;
} Pref_Delta;

typedef struct {
  Pref_Delta* delta_hwp_core_dcache;  // one instance per configured training level
  Pref_Delta* delta_hwp_core_umlc;
  Pref_Delta* delta_hwp_core_ul1;
} delta_prefetchers;

/*************************************************************/
/* HWP Interface */
void pref_delta_init(HWP* hwp);

void pref_delta_ul1_miss(uns8 proc_id, Addr lineAddr, Addr loadPC, uns32 global_hist);
void pref_delta_dl0_miss(Addr lineAddr, Addr loadPC);
void pref_delta_dl0_hit(Addr lineAddr, Addr loadPC);
void pref_delta_ul1_hit(uns8 proc_id, Addr lineAddr, Addr loadPC, uns32 global_hist);
void pref_delta_umlc_miss(uns8 proc_id, Addr lineAddr, Addr loadPC, uns32 global_hist);
void pref_delta_umlc_hit(uns8 proc_id, Addr lineAddr, Addr loadPC, uns32 global_hist);

/*************************************************************/
/* Internal Function */
void init_delta(HWP* hwp, Pref_Delta* delta_hwp_core);
void pref_delta_train(Pref_Delta* delta_hwp, uns8 proc_id, Addr lineAddr, Addr loadPC, Flag is_hit);

#endif /*  __PREF_DELTA_H__*/
