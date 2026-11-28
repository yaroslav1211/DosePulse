#include "dp_ao.h"
#include "dp_card_step.h"
#include <string.h>

typedef struct {
    QActive super;
    QTimeEvt tick;
    dp_card_io io;
    dp_journal journal;
    dp_record pending;
    dp_record export_rows[DP_JOURNAL_CAP];
    uint8_t sector[DP_SECTOR_SIZE];
    uint32_t request_ms, next_scan, export_due, export_started;
    unsigned scan, export_next, export_count;
    bool exporting, armed, cutting, scan_active;
} Archive;
static Archive archive;
QActive *const archive_ao=&archive.super;
static StackType_t stack[200];
static QEvtPtr queue[12];
static QState online(Archive * const me,QEvt const * const e);
static QState writing(Archive * const me,QEvt const * const e);
static QState verifying(Archive * const me,QEvt const * const e);
static QState scanning(Archive * const me,QEvt const * const e);

/* Queue at most one service request while a higher-priority AO owns the CPU. */
static bool service_tick(Archive *me, QEvt const *e) {
    if (e->sig != CARD_TICK) return false;
    QTimeEvt_armX(&me->tick,1,0);
    return true;
}

static void notify(Archive *me,enum_t sig,dp_record const *r,uint32_t request) {
    (void)me;
    JournalEvent *msg=Q_NEW(JournalEvent,sig);
    msg->record=r ? *r : (dp_record){0};
    msg->received=request;
    QACTIVE_POST(portion_ao,&msg->super,me);
}
static void start_scan(Archive *me,uint32_t now) {
    me->scan=0;
    me->next_scan=now;
    me->scan_active=false;
    memset(&me->journal,0,sizeof(me->journal));
}
static QState mounting(Archive * const me,QEvt const * const e) {
    if(e->sig==Q_ENTRY_SIG){
        dp_card_init(&me->io,dp_now());
        return Q_HANDLED();
    }
    if(service_tick(me,e)){
        uint32_t now=dp_now();
        dp_result result=dp_card_step(&me->io,dp_card_bus(),me->sector,now);
        if(result==DP_OK){
            start_scan(me,now);
            return Q_TRAN(&scanning);
        }
        if(result!=DP_NOT_READY) dp_card_init(&me->io,now+250);
        return Q_HANDLED();
    }
    return Q_SUPER(&QHsm_top);
}
static QState scanning(Archive * const me,QEvt const * const e) {
    if(!service_tick(me,e)) return Q_SUPER(&QHsm_top);
    uint32_t now=dp_now(),lba=DP_JOURNAL_FIRST+me->scan;
    if(!me->scan_active) {
        if((int32_t)(now-me->next_scan)<0)return Q_HANDLED();
        dp_card_transfer(&me->io,false,lba,now);
        me->next_scan=now+80;
        me->scan_active=true;
    }
    dp_result result=dp_card_step(&me->io,dp_card_bus(),me->sector,now);
    if(result==DP_NOT_READY)return Q_HANDLED();
    if(result!=DP_OK)return Q_TRAN(&mounting);
    dp_record recovered;
    if(dp_record_decode(&recovered,me->sector))dp_journal_add(&me->journal,&recovered,lba);
    me->scan_active=false;
    if(++me->scan<DP_JOURNAL_SECTORS)return Q_HANDLED();
    notify(me,CARD_READY,dp_journal_get(&me->journal,me->journal.latest),now);
    return Q_TRAN(&online);
}
static void export_step(Archive *me) {
    uint32_t now=dp_now();
    if(!me->exporting || (int32_t)(now-me->export_due)<0)return;
    if(me->export_next<me->export_count) {
        notify(me,EXPORT_REC,&me->export_rows[me->export_next++],me->export_started);
        me->export_due=now+20; /* One record consumes up to 16 ms at 115200 baud. */
    } else {
        me->exporting=false;
        notify(me,EXPORT_END,0,me->export_started);
    }
}
static QState operational(Archive * const me,QEvt const * const e) {
    switch(e->sig){
        case ARM_CUT: me->armed=true;return Q_HANDLED();
        case EXPORT_REQ:{
            uint32_t request=((JournalEvent const *)e)->received;
            if(me->exporting){notify(me,EXPORT_BUSY,0,request);return Q_HANDLED();}
            uint32_t last=me->journal.latest;
            unsigned window=last<DP_JOURNAL_CAP ? (unsigned)last : DP_JOURNAL_CAP;
            me->export_count=me->export_next=0;
            for(unsigned i=0;i<window;++i){
                dp_record const *r=dp_journal_get(&me->journal,last-window+1+i);
                if(r)me->export_rows[me->export_count++]=*r;
            }
            me->export_started=request;
            me->export_due=dp_now();
            me->exporting=true;
            notify(me,EXPORT_BEGIN,0,me->export_count);
            return Q_HANDLED();
        }
        default:return Q_SUPER(&QHsm_top);
    }
}
static QState online(Archive * const me,QEvt const * const e) {
    if(service_tick(me,e)){export_step(me);return Q_HANDLED();}
    if(e->sig==STORE_REQ){
        JournalEvent const *msg=(JournalEvent const *)e;
        me->pending=msg->record;
        me->request_ms=msg->received;
        dp_record_encode(&me->pending,me->sector);
        dp_card_transfer(&me->io,true,dp_journal_sector(me->pending.seq),dp_now());
        if(me->armed){dp_arm_powercut(96);me->armed=false;me->cutting=true;}
        return Q_TRAN(&writing);
    }
    return Q_SUPER(&operational);
}
static QState writing(Archive * const me,QEvt const * const e) {
    if(!service_tick(me,e))return Q_SUPER(&operational);
    export_step(me);
    dp_result result=dp_card_step(&me->io,dp_card_bus(),me->sector,dp_now());
    if(result==DP_NOT_READY)return Q_HANDLED();
    if(me->cutting){dp_arm_powercut(0);me->cutting=false;}
    /* A card may have accepted the block even when its busy response timed out. */
    dp_card_transfer(&me->io,false,dp_journal_sector(me->pending.seq),dp_now());
    return Q_TRAN(&verifying);
}
static QState verifying(Archive * const me,QEvt const * const e) {
    if(!service_tick(me,e))return Q_SUPER(&operational);
    export_step(me);
    dp_result result=dp_card_step(&me->io,dp_card_bus(),me->sector,dp_now());
    if(result==DP_NOT_READY)return Q_HANDLED();
    dp_record actual;
    if(result==DP_OK && dp_record_decode(&actual,me->sector) && dp_record_equal(&actual,&me->pending)){
        dp_journal_add(&me->journal,&actual,dp_journal_sector(actual.seq));
        notify(me,STORE_DONE,&actual,me->request_ms);
        return Q_TRAN(&online);
    }
    notify(me,STORE_FAULT,&me->pending,me->request_ms);
    dp_record_encode(&me->pending,me->sector);
    dp_card_transfer(&me->io,true,dp_journal_sector(me->pending.seq),dp_now()+500);
    return Q_TRAN(&writing);
}
static QState initial(Archive * const me,QEvt const * const e) {
    (void)e;
    QTimeEvt_armX(&me->tick,1,0);
    return Q_TRAN(&mounting);
}
void dp_archive_start(void) {
    QActive_ctor(archive_ao,Q_STATE_CAST(&initial));
    QTimeEvt_ctorX(&archive.tick,archive_ao,CARD_TICK,0);
    QActive_setAttr(archive_ao,TASK_NAME_ATTR,"Archive");
    QActive_start(archive_ao,1,queue,Q_DIM(queue),stack,sizeof(stack),0);
}
