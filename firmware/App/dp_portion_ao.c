#include "dp_ao.h"
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    uint64_t duration_sum, period_sum;
    uint32_t count, min, max, pmin, pmax, previous, late, missed_base;
} ImuWindow;

typedef struct {
    QActive super;
    ImuWindow imu_window;
    QTimeEvt heartbeat;
    dp_portion portion;
    ScaleSample sample;
    uint32_t latest, tx_lost, replies, reply_max, commit_max, export_max, start_ms, idle_start;
    unsigned first, exported;
    bool ready, exporting, armed;
} Portion;
static Portion control;
QActive *const portion_ao=&control.super;
static StackType_t stack[352];
static QEvtPtr queue[20];
static char line[64];
static uint8_t length, bad;
static bool cr;
static volatile uint32_t dropped, uart_errors;
static uint32_t queue_peak[3];
static QF_MPOOL_EL(InputLine) events[18];
_Static_assert(sizeof(InputLine)>=sizeof(ScaleSample) && sizeof(InputLine)>=sizeof(JournalEvent),"pool block size");
extern uint32_t dp_heap_bytes(void);

void dp_qpeak(void *q,unsigned count) {
    if(q==weigh_ao->eQueue && count>queue_peak[0])queue_peak[0]=count;
    if(q==portion_ao->eQueue && count>queue_peak[1])queue_peak[1]=count;
    if(q==archive_ao->eQueue && count>queue_peak[2])queue_peak[2]=count;
}
void dp_rx_byte_isr(uint8_t byte,bool error,BaseType_t *wake) {
    if(error){++uart_errors;bad=3;return;}
    if(byte=='\r'){if(cr)bad=2;cr=true;return;}
    if(byte!='\n'){
        if(cr || byte<0x20 || byte>0x7e)bad=2;
        if(length<sizeof(line)-1)line[length++]=(char)byte;
        else bad=1;
        return;
    }
    InputLine *cmd;
    Q_NEW_X_FROM_ISR(cmd,InputLine,2U,LINE_READY);
    if(cmd) {
        memcpy(cmd->text,line,length);
        cmd->text[length]='\0';
        cmd->ms=dp_now();cmd->error=bad;
        if(!QACTIVE_POST_X_FROM_ISR(portion_ao,&cmd->super,1,wake,0))++dropped;
    } else ++dropped;
    length=bad=0;cr=false;
}
static void say(Portion *me,char const *format,...) {
    char buf[216];
    va_list args;
    va_start(args,format);
    int n=vsnprintf(buf,sizeof(buf),format,args);
    va_end(args);
    if(n<=0 || (unsigned)n>=sizeof(buf) || !dp_uart_enqueue(buf,(unsigned)n))++me->tx_lost;
}
static void reply(Portion *me,uint32_t received) {
    uint32_t elapsed=(dp_now()-received)*1000u;
    if(elapsed>me->reply_max)me->reply_max=elapsed;
    ++me->replies;
    dp_response_edge();
}
static void record_line(Portion *me,char const *kind,dp_record const *r,uint32_t lag){
    char const *result=r->outcome==DP_ACCEPTED?"ACCEPTED":r->outcome==DP_REJECTED_OPERATOR?"OPERATOR":"TOLERANCE";
    say(me,"%s t=%lu lag=%lu seq=%lu schema=1 ms=%lu tare=%ld target=%lu net=%ld stable_ms=%lu result=%s crc=%08lx\r\n",
        kind,(unsigned long)dp_now(),(unsigned long)lag,(unsigned long)r->seq,(unsigned long)r->ms,
        (long)r->tare_mg,(unsigned long)r->target_g,(long)r->net_mg,(unsigned long)r->stable_ms,
        result,(unsigned long)dp_record_crc(r));
}
static dp_observation current(Portion *me) {
    dp_observation o=me->sample.observation;
    o.now_ms=dp_now();
    if(o.now_ms-me->sample.last_mass>350 || o.now_ms-me->sample.last_motion>100){
        o.stable=false;o.mass_valid=false;o.stable_ms=0;
    }
    return o;
}
static void tasks(Portion *me) {
    TaskHandle_t handles[]={weigh_ao->thread,portion_ao->thread,archive_ao->thread,xTaskGetIdleTaskHandle()};
    say(me,"OS tick=%u switches=%lu tx_error=%lu heap_total=%u free=%u min=%u\r\n",
        (unsigned)configTICK_RATE_HZ,(unsigned long)dp_switch_count(),(unsigned long)me->tx_lost,
        (unsigned)configTOTAL_HEAP_SIZE,(unsigned)xPortGetFreeHeapSize(),(unsigned)xPortGetMinimumEverFreeHeapSize());
    for(unsigned i=0;i<Q_DIM(handles);++i){
        TaskStatus_t info;
        vTaskGetInfo(handles[i],&info,pdTRUE,eInvalid);
        say(me,"TASK name=%s priority=%u free_words=%u runtime_ms=%lu state=%u\r\n",info.pcTaskName,
            (unsigned)info.uxCurrentPriority,(unsigned)info.usStackHighWaterMark,
            (unsigned long)info.ulRunTimeCounter,(unsigned)info.eCurrentState);
    }
    say(me,"OS end\r\n");
}
static uint32_t idle_ms(void) {
    TaskStatus_t info;
    vTaskGetInfo(xTaskGetIdleTaskHandle(),&info,pdFALSE,eInvalid);
    return info.ulRunTimeCounter;
}
static void observe_imu(ImuWindow *w, ScaleSample const *s) {
    uint32_t duration=s->imu_duration_us;
    if(w->count){
        uint32_t period=s->imu_start_us-w->previous;
        w->period_sum+=period;
        if(w->count==1 || period<w->pmin)w->pmin=period;
        if(period>w->pmax)w->pmax=period;
    }
    if(!w->count || duration<w->min)w->min=duration;
    if(duration>w->max)w->max=duration;
    if(s->imu_late_ms>w->late)w->late=s->imu_late_ms;
    w->duration_sum+=duration;
    w->previous=s->imu_start_us;
    ++w->count;
}
static void diagnostics(Portion *me,char const *cmd) {
    if(strcmp(cmd,"metrics")==0) {
        uint32_t elapsed=dp_now()-me->start_ms, idle=idle_ms()-me->idle_start;
        say(me,"MET t=%lu us=%lu busy_us=%lu stack=%u heap=%lu rx_lost=%lu rx_error=%lu\r\n",
            (unsigned long)dp_now(),(unsigned long)(elapsed*1000),(unsigned long)((elapsed>=idle?elapsed-idle:0)*1000u),
            dp_msp_used(),(unsigned long)dp_heap_bytes(),(unsigned long)dropped,(unsigned long)uart_errors);
        ImuWindow const *w=&me->imu_window;
        if(w->count){
            say(me,"MET task=imu n=%lu min=%lu avg=%lu max=%lu period=20000 pmin=%lu pavg=%lu pmax=%lu late=%lu missed=%lu\r\n",
                (unsigned long)w->count,(unsigned long)w->min,(unsigned long)(w->duration_sum/w->count),
                (unsigned long)w->max,(unsigned long)w->pmin,(unsigned long)(w->count>1?w->period_sum/(w->count-1u):0),
                (unsigned long)w->pmax,(unsigned long)(w->late*1000u),(unsigned long)(me->sample.missed-w->missed_base));
        }
        say(me,"MET reply_us n=%lu max=%lu\r\nMET commit_us max=%lu\r\nMET export_us max=%lu\r\nMET end\r\n",
            (unsigned long)me->replies,(unsigned long)me->reply_max,(unsigned long)me->commit_max,(unsigned long)me->export_max);
    } else if(!strcmp(cmd,"QSTAT")){
        say(me,"QUEUE Weigh max_used=%lu/8\r\nQUEUE Portion max_used=%lu/20\r\nQUEUE Archive max_used=%lu/12\r\nPOOL 1 min_free=%u/18\r\nLOST lines=%lu tx=%lu\r\n",
            (unsigned long)queue_peak[0],(unsigned long)queue_peak[1],(unsigned long)queue_peak[2],
            (unsigned)QF_getPoolMin(1),(unsigned long)dropped,(unsigned long)me->tx_lost);
    } else tasks(me);
}
static void refusal(Portion *me,dp_portion_result result) {
    static char const *const names[]={"ok","busy","state","unstable","target","storage"};
    say(me,"ERR %s t=%lu\r\n",names[result],(unsigned long)dp_now());
}
static void command(Portion *me,InputLine const *in) {
    char const *s=in->text;
    dp_observation o=current(me);
    unsigned long now=o.now_ms;
    bool finish=!strcmp(s,"accept")||!strcmp(s,"reject");
    if(!finish || in->error)reply(me,in->ms);
    if(in->error){say(me,"ERR %s t=%lu\r\n",in->error==1?"length":in->error==2?"ascii":"overflow",now);return;}
    if(!strcmp(s,"status")){
        unsigned flags=me->sample.valid|(me->sample.moving<<3)|(o.stable<<4)|(me->ready<<5);
        say(me,"S %lu %u %ld %lu %lu %u %lu\r\n",now,me->portion.phase,(long)dp_portion_net(&me->portion,&o),
            (unsigned long)o.target_g,(unsigned long)me->portion.target_g,flags,(unsigned long)me->latest);
    } else if(!strcmp(s,"detail")){
        say(me,"DATA t=%lu lag=%lu phase=%u hx=%ld net=%ld hx_ok=%u imu=%u move=%u adc=%u target=%lu set=%lu stable=%u seq=%lu sd=%u\r\n",
            now,(now-in->ms)*1000,me->portion.phase,(long)me->sample.hx,(long)dp_portion_net(&me->portion,&o),
            me->sample.valid&1,me->sample.imu,me->sample.moving,me->sample.adc,(unsigned long)o.target_g,
            (unsigned long)me->portion.target_g,o.stable,(unsigned long)me->latest,me->ready);
    } else if(!strcmp(s,"selftest")){
        say(me,"SELF t=%lu hx=%u imu=%u adc=%u sd=%u journal=%u\r\n",now,me->sample.scale,me->sample.imu,
            o.target_valid,me->ready?DP_OK:DP_NOT_READY,me->ready);
    } else if(!strcmp(s,"tare") || !strcmp(s,"portion")){
        dp_portion_result result=!me->ready ? DP_PORTION_STORAGE : s[0]=='t' ?
            dp_portion_tare(&me->portion,&o) : dp_portion_start(&me->portion,&o);
        if(result!=DP_PORTION_OK){refusal(me,result);return;}
        say(me,"ACK %s t=%lu lag=%lu tare=%ld target=%lu\r\n",s,now,(now-in->ms)*1000,
            (long)me->portion.tare_mg,(unsigned long)me->portion.target_g);
    } else if(finish){
        dp_record r;
        dp_portion_result result=me->ready ? dp_portion_finish(&me->portion,&o,s[0]=='r',me->latest+1,&r) : DP_PORTION_STORAGE;
        if(result!=DP_PORTION_OK){reply(me,in->ms);refusal(me,result);return;}
        JournalEvent *msg=Q_NEW(JournalEvent,STORE_REQ);
        msg->record=r;msg->received=in->ms;
        if(me->armed){say(me,"CUT t=%lu seq=%lu sector=%lu exchange=96\r\n",now,(unsigned long)r.seq,(unsigned long)dp_journal_sector(r.seq));me->armed=false;}
        QACTIVE_POST(archive_ao,&msg->super,me);
    } else if(!strcmp(s,"export")){
        if(!me->ready || me->exporting){refusal(me,me->ready?DP_PORTION_BUSY:DP_PORTION_STORAGE);return;}
        JournalEvent *msg=Q_NEW(JournalEvent,EXPORT_REQ);
        msg->received=in->ms;
        me->exported=0;me->exporting=true;
        QACTIVE_POST(archive_ao,&msg->super,me);
    } else if(!strcmp(s,"arm-cut")){
        static QEvt const cut=QEVT_INITIALIZER(ARM_CUT);
        me->armed=true;QACTIVE_POST(archive_ao,&cut,me);say(me,"ACK arm-cut t=%lu\r\n",now);
    } else if(!strcmp(s,"zero-metrics")){
        me->imu_window=(ImuWindow){.missed_base=me->sample.missed};
        me->start_ms=now;me->idle_start=idle_ms();
        me->reply_max=me->replies=me->export_max=me->commit_max=0;
        say(me,"ACK zero-metrics t=%lu\r\n",now);
    } else if(!strcmp(s,"metrics")||!strcmp(s,"tasks")||!strcmp(s,"TASKS")||!strcmp(s,"STACK")||!strcmp(s,"QSTAT")){
        diagnostics(me,s);
    } else if(!strcmp(s,"reset")){
        extern void dp_reset_after_tx(void);
        say(me,"ACK reset t=%lu\r\n",now);dp_reset_after_tx();
    } else say(me,"ERR command t=%lu\r\n",now);
}
static QState recording(Portion * const me,QEvt const * const e);
static QState serving(Portion * const me,QEvt const * const e);
static QState running(Portion * const me,QEvt const * const e) {
    switch(e->sig) {
        case SAMPLE_READY:{
            ScaleSample const *s=(ScaleSample const *)e;
            unsigned valid=(s->valid&2?1:0)|(s->valid&1?2:0)|(s->valid&4);
            unsigned first=valid&~me->first;
            static char const *const names[]={"imu","hx","adc"};
            for(unsigned i=0;i<3;++i)if(first&(1u<<i))say(me,"FIRST device=%s t=%lu\r\n",names[i],(unsigned long)s->observation.now_ms);
            if(s->moving!=me->sample.moving || s->imu!=me->sample.imu)
                say(me,"IMU t=%lu us=%lu r=%u moving=%u\r\n",(unsigned long)s->observation.now_ms,(unsigned long)s->observation.now_ms*1000,s->imu,s->moving);
            observe_imu(&me->imu_window,s);
            me->first|=valid;me->sample=*s;
            dp_portion_update(&me->portion,&s->observation);
            return Q_HANDLED();
        }
        case CONTROL_TICK:
            say(me,"HEART t=%lu us=%lu seq=%lu phase=%u stable=%u valid=%u heap=%lu\r\n",(unsigned long)dp_now(),
                (unsigned long)dp_now()*1000,(unsigned long)me->latest,me->portion.phase,current(me).stable,
                me->first,(unsigned long)dp_heap_bytes());
            return Q_HANDLED();
        case CARD_READY:{
            dp_record const *r=&((JournalEvent const *)e)->record;
            me->ready=true;me->latest=r->seq;
            dp_portion_restore(&me->portion,r->seq?r:0);
            say(me,"JOURNAL t=%lu ready=1 seq=%lu\r\n",(unsigned long)dp_now(),(unsigned long)me->latest);
            return Q_HANDLED();
        }
        case LINE_READY:
            command(me,(InputLine const *)e);
            return Q_HANDLED();
        case EXPORT_BEGIN:
            say(me,"BEGIN export t=%lu n=%lu\r\n",(unsigned long)dp_now(),(unsigned long)((JournalEvent const *)e)->received);
            return Q_HANDLED();
        case EXPORT_BUSY:
            me->exporting=false;
            refusal(me,DP_PORTION_BUSY);
            return Q_HANDLED();
        case EXPORT_REC:
            record_line(me,"REC",&((JournalEvent const *)e)->record,0);
            ++me->exported;return Q_HANDLED();
        case EXPORT_END:{
            uint32_t lag=(dp_now()-((JournalEvent const *)e)->received)*1000;
            say(me,"END export t=%lu n=%u lag=%lu\r\n",(unsigned long)dp_now(),me->exported,(unsigned long)lag);
            if(lag>me->export_max)me->export_max=lag;
            me->exporting=false;return Q_HANDLED();
        }
        default:return Q_SUPER(&QHsm_top);
    }
}
static QState serving(Portion * const me,QEvt const * const e) {
    if(e->sig==LINE_READY){
        command(me,(InputLine const *)e);
        if(me->portion.phase==DP_COMMITTING)return Q_TRAN(&recording);
        return Q_HANDLED();
    }
    return Q_SUPER(&running);
}
static QState recording(Portion * const me,QEvt const * const e) {
    if(e->sig==STORE_DONE || e->sig==STORE_FAULT){
        JournalEvent const *msg=(JournalEvent const *)e;
        if(msg->record.seq!=me->latest+1)return Q_HANDLED();
        if(e->sig==STORE_FAULT){say(me,"ERR storage t=%lu seq=%lu\r\n",(unsigned long)dp_now(),(unsigned long)msg->record.seq);return Q_HANDLED();}
        me->latest=msg->record.seq;
        dp_portion_committed(&me->portion);
        uint32_t lag=(dp_now()-msg->received)*1000;
        if(lag>me->commit_max)me->commit_max=lag;
        dp_response_edge();record_line(me,"ACK",&msg->record,lag);
        return Q_TRAN(&serving);
    }
    return Q_SUPER(&running);
}
static QState initial(Portion * const me,QEvt const * const e) {
    (void)e;
    QTimeEvt_armX(&me->heartbeat,configTICK_RATE_HZ,configTICK_RATE_HZ);
    return Q_TRAN(&serving);
}
void dp_portion_start_ao(void) {
    QActive_ctor(portion_ao,Q_STATE_CAST(&initial));
    QTimeEvt_ctorX(&control.heartbeat,portion_ao,CONTROL_TICK,0);
    QActive_setAttr(portion_ao,TASK_NAME_ATTR,"Portion");
    QActive_start(portion_ao,2,queue,Q_DIM(queue),stack,sizeof(stack),0);
}
void dp_products_init(void) {
    QF_poolInit(events,sizeof(events),sizeof(events[0]));
    dp_archive_start();
    dp_portion_start_ao();
    dp_weigh_start();
}
