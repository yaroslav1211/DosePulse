#include "dp_portion.h"

void dp_portion_restore(dp_portion *p, const dp_record *last) {
    *p = (dp_portion){0};
    if (last) {
        p->tare_mg = last->tare_mg;
        p->target_g = last->target_g;
        p->phase = DP_WAIT_UNLOAD;
    }
}

int32_t dp_portion_net(const dp_portion *p, const dp_observation *o) {
    return o->mass_mg - p->tare_mg;
}

static bool active(dp_phase phase) {
    return phase == DP_FILLING || phase == DP_SETTLING;
}

void dp_portion_update(dp_portion *p, const dp_observation *o) {
    if (active(p->phase)) {
        p->phase = o->stable ? DP_SETTLING : DP_FILLING;
    } else if (p->phase == DP_WAIT_UNLOAD) {
        int32_t net = dp_portion_net(p, o);
        if (!o->mass_valid || net < -10000 || net > 10000) {
            p->unload_running = false;
        } else if (!p->unload_running) {
            p->unload_since = o->now_ms;
            p->unload_running = true;
        } else if (o->now_ms - p->unload_since >= 1000) {
            p->phase = DP_READY;
            p->unload_running = false;
        }
    }
}

dp_portion_result dp_portion_tare(dp_portion *p, const dp_observation *o) {
    if (p->phase == DP_COMMITTING) return DP_PORTION_BUSY;
    if (p->phase != DP_NEED_TARE && p->phase != DP_READY) return DP_PORTION_STATE;
    if (!o->mass_valid || !o->stable) return DP_PORTION_UNSTABLE;
    p->tare_mg = o->mass_mg;
    p->phase = DP_READY;
    return DP_PORTION_OK;
}

dp_portion_result dp_portion_start(dp_portion *p, const dp_observation *o) {
    if (p->phase == DP_COMMITTING) return DP_PORTION_BUSY;
    if (p->phase != DP_READY) return DP_PORTION_STATE;
    if (!o->target_valid || o->target_g < 100 || o->target_g > 1000)
        return DP_PORTION_TARGET;
    p->target_g = o->target_g;
    p->phase = DP_FILLING;
    return DP_PORTION_OK;
}

dp_portion_result dp_portion_finish(dp_portion *p, const dp_observation *o,
                                   bool manual, uint32_t next_seq, dp_record *out) {
    if (p->phase == DP_COMMITTING) return DP_PORTION_BUSY;
    if (!active(p->phase)) return DP_PORTION_STATE;
    if (!manual && (!o->stable || !o->mass_valid)) return DP_PORTION_UNSTABLE;
    if (!next_seq) return DP_PORTION_STORAGE;

    int32_t net = dp_portion_net(p, o);
    int32_t target = (int32_t)p->target_g * 1000;
    int32_t tol = target / 50;
    if (tol < 10000) tol = 10000;
    bool inside = net >= target - tol && net <= target + tol;
    *out = (dp_record){
        .seq = next_seq, .ms = o->now_ms, .stable_ms = o->stable_ms,
        .tare_mg = p->tare_mg, .net_mg = net, .target_g = p->target_g,
        .outcome = manual ? DP_REJECTED_OPERATOR : inside ? DP_ACCEPTED : DP_REJECTED_TOLERANCE,
    };
    p->phase = DP_COMMITTING;
    return DP_PORTION_OK;
}

void dp_portion_committed(dp_portion *p) {
    p->phase = DP_WAIT_UNLOAD;
    p->unload_running = false;
}
