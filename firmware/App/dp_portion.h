#ifndef DP_PORTION_H
#define DP_PORTION_H
#include "dp_journal.h"

typedef enum {
    DP_NEED_TARE, DP_READY, DP_FILLING, DP_SETTLING, DP_COMMITTING, DP_WAIT_UNLOAD
} dp_phase;

typedef enum {
    DP_PORTION_OK, DP_PORTION_BUSY, DP_PORTION_STATE, DP_PORTION_UNSTABLE,
    DP_PORTION_TARGET, DP_PORTION_STORAGE
} dp_portion_result;

typedef struct {
    dp_phase phase;
    int32_t tare_mg;
    uint32_t target_g, unload_since;
    bool unload_running;
} dp_portion;

typedef struct {
    uint32_t now_ms, target_g, stable_ms;
    int32_t mass_mg;
    bool mass_valid, stable, target_valid;
} dp_observation;

void dp_portion_restore(dp_portion *p, const dp_record *last);
int32_t dp_portion_net(const dp_portion *p, const dp_observation *o);
void dp_portion_update(dp_portion *p, const dp_observation *o);
dp_portion_result dp_portion_tare(dp_portion *p, const dp_observation *o);
dp_portion_result dp_portion_start(dp_portion *p, const dp_observation *o);
dp_portion_result dp_portion_finish(dp_portion *p, const dp_observation *o,
                                   bool manual, uint32_t next_seq, dp_record *out);
void dp_portion_committed(dp_portion *p);
#endif
