#include "dp_ao.h"
#include <stdlib.h>

typedef struct {
    QActive super;
    QTimeEvt tick;
    dp_quality quality;
    dp_motion motion;
    uint32_t imu_due, mass_due, recheck, hx_time, missed, mass_missed;
    uint32_t imu_start_us, imu_duration_us, imu_late_ms;
    dp_result imu_result, hx_result;
    int32_t hx_raw;
    uint16_t adc, filtered_adc;
    bool buffered, adc_ok, adc_pending, initialized;
} Weigh;
static Weigh weigh;
QActive *const weigh_ao=&weigh.super;
static StackType_t stack[224];
static QEvtPtr queue[8];

static bool release(uint32_t now, uint32_t *next, uint32_t period, uint32_t *missed) {
    if ((int32_t)(now-*next)<0) return false;
    uint32_t late=(now-*next)/period;
    *missed+=late;
    *next+=(late+1)*period;
    return true;
}
static void sample(Weigh *me, uint32_t now) {
    bool stable=dp_quality_stable(&me->quality,now);
    ScaleSample *msg=Q_NEW(ScaleSample,SAMPLE_READY);
    msg->observation=(dp_observation){.now_ms=now,.target_g=dp_target_g(me->filtered_adc),
        .stable_ms=stable ? now-me->quality.since : 0,.mass_mg=me->quality.filtered_mg,
        .mass_valid=me->quality.mass_valid && me->quality.motion_valid && !me->quality.moving,
        .stable=stable,.target_valid=me->adc_ok};
    msg->last_mass=me->quality.last_mass;
    msg->last_motion=me->quality.last_motion;
    msg->since=me->quality.since;
    msg->count=(uint16_t)me->quality.count;
    msg->hx=me->hx_raw;
    msg->adc=me->adc;
    msg->valid=me->quality.mass_valid | (me->quality.motion_valid<<1) | (me->adc_ok<<2);
    msg->moving=me->quality.moving;
    msg->imu=me->imu_result;
    msg->scale=me->hx_result;
    msg->missed=me->missed;
    msg->imu_start_us=me->imu_start_us;
    msg->imu_duration_us=me->imu_duration_us;
    msg->imu_late_ms=me->imu_late_ms;
    QACTIVE_POST(portion_ao,&msg->super,me);
}
static void weigh_step(Weigh *me,uint32_t now) {
    dp_bus *bus=dp_sensor_bus();
    if (!bus->data(bus->ctx)) {
        int32_t value;
        me->hx_result=dp_hx_read(bus,&value);
        if (me->hx_result==DP_OK) {
            me->hx_result=(value < -2100 || value>2100) ? DP_RANGE : DP_OK;
            me->hx_raw=value;
        }
        me->buffered=true;
        me->hx_time=now;
    }
    if (me->adc_pending && dp_adc_take(&me->adc)) {
        me->adc_ok=true;
        me->filtered_adc=dp_quality_target(&me->quality,me->adc);
        me->adc_pending=false;
    }
    if (release(now,&me->mass_due,100,&me->mass_missed)) {
        dp_marker(1,true);
        dp_quality_stable(&me->quality,now);
        if (me->buffered) {
            bool good=me->hx_result==DP_OK && now-me->hx_time<=350;
            dp_quality_mass(&me->quality,dp_hx_mg(me->hx_raw,0),good,now);
            me->quality.last_mass=me->hx_time;
            me->buffered=false;
        }
        if (me->adc_pending) me->adc_ok=false;
        dp_adc_arm();
        me->adc_pending=true;
        dp_marker(1,false);
    }
    uint32_t due=me->imu_due;
    if (!release(now,&me->imu_due,20,&me->missed)) return;
    me->imu_late_ms=now-due;
    me->imu_start_us=dp_clock_us();
    dp_marker(0,true);
    if (!me->initialized && (int32_t)(now-me->recheck)>=0) {
        me->imu_result=dp_mpu_start(bus,0x68);
        me->initialized=me->imu_result==DP_OK;
        me->recheck=now+250;
    }
    if (me->initialized) {
        me->imu_result=dp_mpu_read(bus,0x68,&me->motion);
        me->initialized=me->imu_result==DP_OK;
    }
    now=dp_now();
    dp_quality_stable(&me->quality,now);
    dp_quality_motion(&me->quality,&me->motion,me->initialized,now);
    dp_marker(2,me->quality.moving);
    dp_marker(0,false);
    me->imu_duration_us=dp_clock_us()-me->imu_start_us;
    sample(me,now);
}
static QState offline(Weigh * const me,QEvt const * const e);
static QState tracking(Weigh * const me,QEvt const * const e) {
    if (e->sig==SENSOR_TICK) {
        weigh_step(me,dp_now());
        QTimeEvt_armX(&me->tick,1,0);
        if (!me->initialized) return Q_TRAN(&offline);
        return Q_HANDLED();
    }
    return Q_SUPER(&QHsm_top);
}
static QState offline(Weigh * const me,QEvt const * const e) {
    if (e->sig==SENSOR_TICK) {
        weigh_step(me,dp_now());
        QTimeEvt_armX(&me->tick,1,0);
        if (me->initialized) return Q_TRAN(&tracking);
        return Q_HANDLED();
    }
    return Q_SUPER(&QHsm_top);
}
static QState initial(Weigh * const me,QEvt const * const e) {
    (void)e;
    me->hx_result=me->imu_result=DP_NOT_READY;
    me->imu_due=me->mass_due=dp_now();
    /* A delayed bus transaction must not accumulate stale service events. */
    QTimeEvt_armX(&me->tick,1,0);
    return Q_TRAN(&offline);
}
void dp_weigh_start(void) {
    QActive_ctor(weigh_ao,Q_STATE_CAST(&initial));
    QTimeEvt_ctorX(&weigh.tick,weigh_ao,SENSOR_TICK,0);
    QActive_setAttr(weigh_ao,TASK_NAME_ATTR,"Weigh");
    QActive_start(weigh_ao,3,queue,Q_DIM(queue),stack,sizeof(stack),0);
}
