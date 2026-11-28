#include "qpc.h"

/* Port bring-up: one cycle traverses all three application task priorities.
 * GPIO pulses identify each receipt independently of the scheduler hook. */
extern void dp_probe_mark(unsigned index);
enum { WEIGH = Q_USER_SIG, EVALUATE, STORE };
typedef struct {
    QActive super;
    QTimeEvt sample;
    unsigned index;
} Probe;

static Probe nodes[3];
static StackType_t stacks[3][160];
static QEvtPtr queues[3][4];
static QEvt const evaluate = QEVT_INITIALIZER(EVALUATE);
static QEvt const store = QEVT_INITIALIZER(STORE);

static QState active(Probe * const me, QEvt const * const e) {
    switch (e->sig) {
        case WEIGH:
            dp_probe_mark(me->index);
            QACTIVE_POST(&nodes[1].super, &evaluate, me);
            return Q_HANDLED();
        case EVALUATE:
            dp_probe_mark(me->index);
            QACTIVE_POST(&nodes[2].super, &store, me);
            return Q_HANDLED();
        case STORE:
            dp_probe_mark(me->index);
            return Q_HANDLED();
        default:
            return Q_SUPER(&QHsm_top);
    }
}
static QState initial(Probe * const me, QEvt const * const e) {
    (void)e;
    return Q_TRAN(&active);
}
void dp_qp_launch(void) {
    static char const * const names[] = {"Weigh", "Portion", "Archive"};
    for (unsigned i = 0; i < 3; ++i) {
        Probe *n = &nodes[i];
        n->index = i;
        QActive_ctor(&n->super, Q_STATE_CAST(&initial));
        QActive_setAttr(&n->super, TASK_NAME_ATTR, names[i]);
        QActive_start(&n->super, 3U-i, queues[i], 4U, stacks[i], sizeof(stacks[i]), 0);
    }
    QTimeEvt_ctorX(&nodes[0].sample, &nodes[0].super, WEIGH, 0);
    QTimeEvt_armX(&nodes[0].sample, configTICK_RATE_HZ/50U, configTICK_RATE_HZ/50U);
}
