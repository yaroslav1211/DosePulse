#include "main.h"
#include "dp_run.h"
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"
#include "dp_sensors.h"
#include "dp_quality.h"
#include "dp_sd.h"
#include "dp_i2c_gpio.h"
#include "dp_portion.h"
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#ifndef DP_BUILD_ID
#define DP_BUILD_ID "lab3"
#endif

enum { RX_CAP = 256, RETRY_MS = 250, SCAN_MS = 80 };
enum task_id { T_LOOP, T_IMU, T_HX, T_ADC, T_ACQUIRE, T_COMMAND, T_TX, T_SD_INIT, T_SCAN, T_WRITE, T_VERIFY, T_EXPORT, T_UNLOAD, T_NTASK };
typedef struct { uint64_t sum; uint32_t n, min, max; } stats;
typedef struct {
    const char *name;
    uint32_t period, due, last, missed;
    stats runtime, interval, late;
} task_stats;

static task_stats tasks[T_NTASK] = {
    [T_LOOP] = {.name="loop"}, [T_IMU] = {.name="imu", .period=20000},
    [T_HX] = {.name="hx", .period=100000}, [T_ADC] = {.name="adc", .period=100000},
    [T_ACQUIRE] = {.name="dt"}, [T_COMMAND] = {.name="cmd"}, [T_TX] = {.name="tx"},
    [T_SD_INIT] = {.name="sd_init"}, [T_SCAN] = {.name="scan"}, [T_WRITE] = {.name="write"},
    [T_VERIFY] = {.name="verify"}, [T_EXPORT] = {.name="export"}, [T_UNLOAD] = {.name="unload"},
};
static stats reply_lag, commit_lag, export_lag;
static uint32_t stats_start, last_loop, heartbeat_at;
static uint32_t clock_corrections, clock_back_max;
static uint32_t busy_us, idle_at_zero;

static bool zero_stats;
extern UART_HandleTypeDef huart2;
extern uint8_t _estack, _Min_Stack_Size;
extern uint32_t dp_heap_bytes(void);

static ADC_HandleTypeDef adc;
static dp_quality quality;
static dp_motion motion;
static dp_portion portion;
static dp_journal journal;
static dp_record pending;
static dp_record export_records[DP_JOURNAL_CAP];
static uint32_t export_start, finish_start;
static unsigned export_count, export_index, scan_index, cut_exchanges;
static bool exporting, recovering = true, sd_ready, cut_armed, write_done;
static uint32_t storage_due;
static dp_result imu_result = DP_NOT_READY, hx_result = DP_NOT_READY, sd_result = DP_NOT_READY;
static bool mpu_ready, adc_valid, buffered, motion_pin;
static volatile bool hx_read_active;
static volatile bool dt_fell;
static uint32_t hx_irq_mask;
static int32_t hx_raw, raw_mg, buffered_raw;
static uint32_t buffered_tick, retry_at;
static uint16_t adc_raw, adc_filtered;
static uint8_t first_valid;
static uint32_t bus_errors, imu_changes;
/* LF timestamps are stored by byte slot modulo32. A command is at least one
 * byte; overflow/loss invalidates the whole pending input before use. */
static volatile uint32_t rx_tick[RX_CAP];
static volatile uint8_t rx_ring[RX_CAP];
static volatile unsigned rx_head, rx_tail;
static volatile uint32_t rx_overflow, rx_errors;
static volatile bool rx_lost;
static char command_line[64];
static unsigned command_size;
static bool discard, bad_ascii, have_cr, response_pin;
static char tx_line[248];
static StaticSemaphore_t tx_mutex_buf;
static SemaphoreHandle_t tx_mutex;
static StaticTask_t sensor_tcb, control_tcb, storage_tcb, idle_tcb;
static StackType_t sensor_stack[224], control_stack[352], storage_stack[256], idle_stack[64];
static TaskHandle_t sensor_handle, control_handle, storage_handle;
static volatile uint32_t switches, tx_errors, sensor_loops, sensor_stage;
static volatile bool scheduler_started;
static void os_report(void);
static void state_lock(void) { taskENTER_CRITICAL(); }
static void state_unlock(void) { taskEXIT_CRITICAL(); }
void dp_trace_switch(void *task) {
    (void)task;
    ++switches;
    GPIOB->ODR ^= GPIO_PIN_1;
}
void dp_assert_fail(const char *file, unsigned line) {
    __disable_irq();
    char msg[96];
    int n = snprintf(msg, sizeof(msg), "FATAL assert %s:%u\r\n", file, line);
    if (n > 0) HAL_UART_Transmit(&huart2, (uint8_t *)msg, (uint16_t)n, 100);
    for (;;) { }
}
void vApplicationStackOverflowHook(TaskHandle_t task, char *name) {
    (void)task;
    __disable_irq();
    HAL_UART_Transmit(&huart2, (uint8_t *)"FATAL stack ", 12, 100);
    HAL_UART_Transmit(&huart2, (uint8_t *)name, (uint16_t)strlen(name), 100);
    for (;;) { }
}
void vApplicationMallocFailedHook(void) { dp_assert_fail("heap", 0); }
void vApplicationGetIdleTaskMemory(StaticTask_t **t, StackType_t **s, uint32_t *n) {
    *t=&idle_tcb; *s=idle_stack; *n=64;
}
/* Keep HAL time at1kHz also in the100Hz RTOS experiment. */
void vPortSetupTimerInterrupt(void) { HAL_SYSTICK_Config(SystemCoreClock / 1000u); }


/* Atomic HAL milliseconds preserve monotonic time across task switches.
 * Fine durations and full interrupt/switch costs come from independent VCD. */
static uint32_t clock_us(void) { return HAL_GetTick() * 1000u; }

void EXTI0_1_IRQHandler(void) {
    EXTI->FPR1 = EXTI_FPR1_FPIF1;
    if (!hx_read_active) {
        dt_fell = true;
    }
}

static void observe(stats *s, uint32_t v) {
    if (!s->n || v < s->min) s->min = v;
    if (v > s->max) s->max = v;
    ++s->n;
    s->sum += v;
}

static uint32_t avg(const stats *s) { return s->n ? (uint32_t)(s->sum / s->n) : 0; }
static bool due(uint32_t now, uint32_t at) { return (int32_t)(now - at) >= 0; }

static uint32_t work_start(void) { return clock_us(); }

static void work_end(enum task_id id, uint32_t since) {
    observe(&tasks[id].runtime, clock_us() - since);
}

static bool release(enum task_id id, uint32_t now) {
    task_stats *s = &tasks[id];
    if (!due(now, s->due)) return false;
    uint32_t late = now - s->due;
    uint32_t skipped = late / s->period;
    s->missed += skipped;
    s->due += (skipped + 1) * s->period;
    if (s->runtime.n) observe(&s->interval, now - s->last);
    s->last = now;
    observe(&s->late, late - skipped * s->period);
    return true;
}

static void say(const char *format, ...) {
    uint32_t t = clock_us();
    if (scheduler_started) xSemaphoreTake(tx_mutex,portMAX_DELAY);
    va_list ap;
    va_start(ap, format);
    int n = vsnprintf(tx_line, sizeof(tx_line), format, ap);
    va_end(ap);
    if (n > 0 && n < (int)sizeof(tx_line)) {
        if (HAL_UART_Transmit(&huart2,(uint8_t *)tx_line,(uint16_t)n,100)!=HAL_OK) ++tx_errors;
    } else ++tx_errors;
    if (scheduler_started) xSemaphoreGive(tx_mutex);
    /* Serialized UART accounting, including preemption, is wall duration. */
    if (scheduler_started) state_lock();
    work_end(T_TX,t);
    if (scheduler_started) state_unlock();
}

static void response_edge(void) {
    response_pin = !response_pin;
    HAL_GPIO_WritePin(GPIOA, GPIO_PIN_7, response_pin ? GPIO_PIN_SET : GPIO_PIN_RESET);
}

static void reply_begin(uint32_t received) {
    response_edge();
    observe(&reply_lag, clock_us() - received);
}

static void paint_stack(void) {
    volatile uint32_t *at = (uint32_t *)((uintptr_t)&_estack - (uintptr_t)&_Min_Stack_Size);
    uintptr_t stop = (uintptr_t)__get_MSP() - 64u;
    while ((uintptr_t)at < stop) *at++ = 0xD05ECAFEu;
}

static unsigned stack_bytes(void) {
    volatile const uint32_t *at = (const uint32_t *)((uintptr_t)&_estack - (uintptr_t)&_Min_Stack_Size);
    while ((uintptr_t)at < (uintptr_t)&_estack && *at == 0xD05ECAFEu) ++at;
    return (unsigned)((uintptr_t)&_estack - (uintptr_t)at);
}
static void wait_us(void *ctx,uint32_t us){
 (void)ctx;uint16_t start=(uint16_t)TIM3->CNT;
 while((uint16_t)((uint16_t)TIM3->CNT-start)<us){}
}
static dp_result translate(HAL_StatusTypeDef status){
 if(status==HAL_OK)return DP_OK;
 if(status==HAL_TIMEOUT)return DP_TIMEOUT;
 return DP_NACK;
}
static int hx_data(void *ctx){(void)ctx;return HAL_GPIO_ReadPin(GPIOA,GPIO_PIN_1)==GPIO_PIN_SET;}
static void hx_clock(void *ctx,int high){
 (void)ctx;
 if(hx_read_active&&high){hx_irq_mask=__get_PRIMASK();__disable_irq();}
 HAL_GPIO_WritePin(GPIOA,GPIO_PIN_8,high?GPIO_PIN_SET:GPIO_PIN_RESET);
 if(hx_read_active&&!high)__set_PRIMASK(hx_irq_mask);
}
static dp_bus bus={0,dp_i2c_gpio_read,dp_i2c_gpio_write,hx_data,hx_clock,wait_us};
static uint8_t spi_exchange(void *ctx,uint8_t value){
 (void)ctx;uint8_t result=0;
 if(cut_exchanges && --cut_exchanges == 0) NVIC_SystemReset();
 for(unsigned i=0;i<8;i++){
  HAL_GPIO_WritePin(GPIOB,GPIO_PIN_5,(value&0x80)?GPIO_PIN_SET:GPIO_PIN_RESET);value<<=1;
  wait_us(0,2);HAL_GPIO_WritePin(GPIOB,GPIO_PIN_3,GPIO_PIN_SET);wait_us(0,2);
  result=(uint8_t)((result<<1)|(HAL_GPIO_ReadPin(GPIOB,GPIO_PIN_4)==GPIO_PIN_SET?1:0));
  HAL_GPIO_WritePin(GPIOB,GPIO_PIN_3,GPIO_PIN_RESET);
 }
 return result;
}
static void spi_select(void *ctx,int selected){(void)ctx;HAL_GPIO_WritePin(GPIOA,GPIO_PIN_4,selected?GPIO_PIN_RESET:GPIO_PIN_SET);}
static void delay_ms(void *ctx,unsigned ms){(void)ctx;HAL_Delay(ms);}
static dp_spi sd={0,spi_exchange,spi_select,delay_ms};
static uint8_t sector[512];
static dp_result read_adc(void){
 HAL_GPIO_WritePin(GPIOB,GPIO_PIN_0,GPIO_PIN_SET);
 HAL_StatusTypeDef r=HAL_ADC_Start(&adc);
 if(r==HAL_OK)r=HAL_ADC_PollForConversion(&adc,3);
 if(r==HAL_OK)adc_raw=(uint16_t)HAL_ADC_GetValue(&adc);
 HAL_ADC_Stop(&adc);HAL_GPIO_WritePin(GPIOB,GPIO_PIN_0,GPIO_PIN_RESET);
 return translate(r);
}

static dp_observation view(uint32_t now) {
    state_lock();
    now = HAL_GetTick(); /* coherent with sensor publication, not a preemption-old caller time */
    bool stable = dp_quality_stable(&quality, now);
    dp_observation result = (dp_observation){
        .now_ms = now, .target_g = dp_target_g(adc_filtered),
        .stable_ms = stable ? now - quality.since : 0,
        .mass_mg = quality.filtered_mg,
        .mass_valid = quality.mass_valid && quality.motion_valid && !quality.moving,
        .stable = stable, .target_valid = adc_valid,
    };
    state_unlock();
    return result;
}

static void first(unsigned bit, const char *name, uint32_t now) {
    if (first_valid & bit) return;
    first_valid |= bit;
    say("FIRST device=%s t=%" PRIu32 "\r\n", name, now);
}

static void run_imu(void) {
    uint32_t t = work_start(), now = HAL_GetTick();
    HAL_GPIO_WritePin(GPIOA, GPIO_PIN_6, GPIO_PIN_SET);
    dp_result previous = imu_result;
    if (!mpu_ready && due(now, retry_at)) {
        imu_result = dp_mpu_start(&bus, 0x68);
        mpu_ready = imu_result == DP_OK;
        retry_at = now + RETRY_MS;
    }
    if (mpu_ready) {
        imu_result = dp_mpu_read(&bus, 0x68, &motion);
        if (imu_result != DP_OK) {
            mpu_ready = false;
            ++bus_errors;
        }
    }
    now = HAL_GetTick();
    state_lock();
    (void)dp_quality_stable(&quality, now);
    dp_quality_motion(&quality, &motion, mpu_ready, now);
    bool changed = quality.moving != motion_pin;
    if (changed) {
        motion_pin = quality.moving;
        HAL_GPIO_WritePin(GPIOA, GPIO_PIN_10, motion_pin ? GPIO_PIN_SET : GPIO_PIN_RESET);
        ++imu_changes;
    }
    state_unlock();
    HAL_GPIO_WritePin(GPIOA, GPIO_PIN_6, GPIO_PIN_RESET);
    work_end(T_IMU, t);
    if (mpu_ready) first(1, "imu", now);
    if (previous != imu_result || changed)
        say("IMU t=%" PRIu32 " us=%" PRIu32 " r=%u moving=%u\r\n",
            now, clock_us(), (unsigned)imu_result, motion_pin);
}

static void acquire(void) {
    if (!dt_fell && hx_data(0)) return;
    uint32_t t = work_start();
    dt_fell = false;
    hx_read_active = true;
    EXTI->IMR1 &= ~EXTI_IMR1_IM1;
    dp_result r = dp_hx_read(&bus, &buffered_raw);
    EXTI->FPR1 = EXTI_FPR1_FPIF1;
    EXTI->IMR1 |= EXTI_IMR1_IM1;
    hx_read_active = false;
    if (r == DP_OK && (buffered_raw < -2100 || buffered_raw > 2100)) r = DP_RANGE;
    if (r != DP_NOT_READY) {
        hx_result = r;
        buffered_tick = HAL_GetTick();
        buffered = true;
    }
    work_end(T_ACQUIRE, t);
}

static void run_hx(void) {
    uint32_t t = work_start(), now = HAL_GetTick();
    HAL_GPIO_WritePin(GPIOA, GPIO_PIN_9, GPIO_PIN_SET);
    bool good = false;
    state_lock();
    if (buffered) {
        buffered = false;
        good = hx_result == DP_OK && now - buffered_tick <= 350;
        if (good) {
            hx_raw = buffered_raw;
            raw_mg = dp_hx_mg(hx_raw, 0);
        }
        (void)dp_quality_stable(&quality, now);
        dp_quality_mass(&quality, raw_mg, good, now);
        quality.last_mass = buffered_tick;
    } else if (now - quality.last_mass > 350 && hx_result == DP_OK) {
        hx_result = DP_NOT_READY;
    }
    state_unlock();
    HAL_GPIO_WritePin(GPIOA, GPIO_PIN_9, GPIO_PIN_RESET);
    work_end(T_HX, t);
    if (good) first(2, "hx", now);
}

static void run_adc(void) {
    uint32_t t = work_start();
    adc_valid = read_adc() == DP_OK;
    state_lock();
    if (adc_valid) adc_filtered = dp_quality_target(&quality, adc_raw);
    state_unlock();
    work_end(T_ADC, t);
    if (adc_valid) first(4, "adc", HAL_GetTick());
}

static void detail(uint32_t lag) {
    uint32_t now = HAL_GetTick();
    dp_observation o = view(now);
    say("DATA t=%" PRIu32 " lag=%" PRIu32 " phase=%u hx=%" PRId32 " net=%" PRId32
        " hx_ok=%u imu=%u move=%u adc=%u target=%" PRIu32 " set=%" PRIu32
        " stable=%u seq=%" PRIu32 " sd=%u\r\n",
        now, lag, (unsigned)portion.phase, hx_raw, dp_portion_net(&portion, &o),
        quality.mass_valid, (unsigned)imu_result, motion_pin, adc_raw, o.target_g,
        portion.target_g, o.stable, journal.latest, sd_ready && !recovering);
}

/* Compact reply keeps a burst of 30 within the UART wire budget.
 * S <t_ms> <phase> <net_mg> <next_target_g> <frozen_target_g> <flags> <seq> */
static void status(void) {
    dp_observation o = view(HAL_GetTick());
    unsigned flags = quality.mass_valid | (quality.motion_valid << 1) | (adc_valid << 2) |
                     (motion_pin << 3) | (o.stable << 4) | ((sd_ready && !recovering) << 5);
    say("S %" PRIu32 " %u %" PRId32 " %" PRIu32 " %" PRIu32 " %u %" PRIu32 "\r\n",
        o.now_ms, (unsigned)portion.phase, dp_portion_net(&portion, &o),
        o.target_g, portion.target_g, flags, journal.latest);
}

static const char *outcome(dp_outcome x) {
    return x == DP_ACCEPTED ? "ACCEPTED" : x == DP_REJECTED_OPERATOR ? "OPERATOR" : "TOLERANCE";
}

static void record_line(const char *kind, const dp_record *r, uint32_t lag) {
    say("%s t=%" PRIu32 " lag=%" PRIu32 " seq=%" PRIu32 " schema=1 ms=%" PRIu32
        " tare=%" PRId32 " target=%" PRIu32 " net=%" PRId32 " stable_ms=%" PRIu32
        " result=%s crc=%08" PRIx32 "\r\n",
        kind, HAL_GetTick(), lag, r->seq, r->ms, r->tare_mg, r->target_g,
        r->net_mg, r->stable_ms, outcome(r->outcome), dp_record_crc(r));
}

static void storage(void) {
    uint32_t ms = HAL_GetTick();
    if (recovering) {
        if (!due(ms, storage_due)) return;
        if (!sd_ready) {
            uint32_t t = work_start();
            sd_result = dp_sd_start(&sd);
            work_end(T_SD_INIT, t);
            sd_ready = sd_result == DP_OK;
            storage_due = HAL_GetTick() + (sd_ready ? 0 : 500);
            say("SD t=%" PRIu32 " init=%u\r\n", HAL_GetTick(), (unsigned)sd_result);
            return;
        }
        uint32_t t = work_start();
        uint32_t lba = DP_JOURNAL_FIRST + scan_index;
        sd_result = dp_sd_read(&sd, lba, sector);
        dp_record r;
        state_lock();
        if (sd_result == DP_OK && dp_record_decode(&r, sector))
            (void)dp_journal_add(&journal, &r, lba);
        state_unlock();
        work_end(T_SCAN, t);
        if (sd_result != DP_OK) {
            storage_due = HAL_GetTick() + 500;
            sd_ready = false;
            say("SD t=%" PRIu32 " scan_error=%u sector=%" PRIu32 "\r\n",
                HAL_GetTick(), (unsigned)sd_result, lba);
            return;
        }
        if (++scan_index == DP_JOURNAL_SECTORS) {
            state_lock();
            dp_portion_restore(&portion, dp_journal_get(&journal, journal.latest));
            recovering = false;
            state_unlock();
            say("JOURNAL t=%" PRIu32 " ready=1 seq=%" PRIu32 "\r\n", HAL_GetTick(), journal.latest);
        } else {
            storage_due = ms + SCAN_MS;
        }
        return;
    }

    if (portion.phase != DP_COMMITTING || !due(ms, storage_due)) return;
    uint32_t lba = dp_journal_sector(pending.seq);
    if (!write_done) {
        uint32_t t = work_start();
        dp_record_encode(&pending, sector);
        if (cut_armed) {
            cut_armed = false;
            say("CUT t=%" PRIu32 " seq=%" PRIu32 " sector=%" PRIu32 " exchange=96\r\n",
                ms, pending.seq, lba);
            cut_exchanges = 96;
        }
        sd_result = dp_sd_write(&sd, lba, sector);
        cut_exchanges = 0;
        work_end(T_WRITE, t);
        write_done = true;  /* A timed out card might still have committed; read before retrying. */
        if (sd_result != DP_OK)
            say("SD t=%" PRIu32 " write_error=%u seq=%" PRIu32 "\r\n",
                HAL_GetTick(), (unsigned)sd_result, pending.seq);
        return;
    }

    uint32_t t = work_start();
    dp_record verify;
    sd_result = dp_sd_read(&sd, lba, sector);
    bool matches = sd_result == DP_OK && dp_record_decode(&verify, sector) &&
                   dp_record_equal(&pending, &verify);
    work_end(T_VERIFY, t);
    if (matches) {
        state_lock();
        (void)dp_journal_add(&journal, &pending, lba);
        dp_portion_committed(&portion);
        state_unlock();
        response_edge();
        record_line("ACK", &pending, clock_us() - finish_start);
        observe(&commit_lag, clock_us() - finish_start);
    } else {
        say("ERR storage t=%" PRIu32 " seq=%" PRIu32 " read=%u\r\n",
            HAL_GetTick(), pending.seq, (unsigned)sd_result);
        storage_due = HAL_GetTick() + 500;
        write_done = false;
    }
}

static void export_step(void) {
    if (!exporting) return;
    uint32_t t = work_start();
    if (export_index < export_count) {
        record_line("REC", &export_records[export_index++], 0);
    } else {
        say("END export t=%" PRIu32 " n=%u lag=%" PRIu32 "\r\n",
            HAL_GetTick(), export_count, clock_us() - export_start);
        observe(&export_lag, clock_us() - export_start);
        exporting = false;
    }
    work_end(T_EXPORT, t);
}

static void show_stats(const char *kind, const stats *s) {
    say("MET %s n=%" PRIu32 " min=%" PRIu32 " avg=%" PRIu32 " max=%" PRIu32 "\r\n",
        kind, s->n, s->min, avg(s), s->max);
}

static void metrics(void) {
    uint32_t elapsed = clock_us() - stats_start;
    TaskStatus_t idle_state;
    vTaskGetInfo(xTaskGetIdleTaskHandle(),&idle_state,pdFALSE,eInvalid);
    uint32_t idle_us=(idle_state.ulRunTimeCounter-idle_at_zero)*1000u;
    busy_us=idle_us<=elapsed ? elapsed-idle_us : 0;
    say("MET t=%" PRIu32 " us=%" PRIu32 " busy_us=%" PRIu32 " stack=%u heap=%" PRIu32
        " rx_lost=%" PRIu32 " rx_error=%" PRIu32 " bus_error=%" PRIu32 " imu_edges=%" PRIu32
        " clock_fix=%" PRIu32 " clock_back_us=%" PRIu32 "\r\n",
        HAL_GetTick(), elapsed, busy_us, stack_bytes(), dp_heap_bytes(),
        rx_overflow, rx_errors, bus_errors, imu_changes, clock_corrections, clock_back_max);
    for (unsigned i = 0; i < T_NTASK; ++i) {
        task_stats *s = &tasks[i];
        say("MET task=%s n=%" PRIu32 " min=%" PRIu32 " avg=%" PRIu32 " max=%" PRIu32
            " period=%" PRIu32 " pmin=%" PRIu32 " pavg=%" PRIu32 " pmax=%" PRIu32
            " late=%" PRIu32 " missed=%" PRIu32 "\r\n",
            s->name, s->runtime.n, s->runtime.min, avg(&s->runtime), s->runtime.max,
            s->period, s->interval.min, avg(&s->interval), s->interval.max, s->late.max, s->missed);
    }
    show_stats("reply_us", &reply_lag);
    show_stats("commit_us", &commit_lag);
    show_stats("export_us", &export_lag);
    say("MET end\r\n");
}

static void refusal(dp_portion_result code) {
    static const char *const names[] = {"ok", "busy", "state", "unstable", "target", "storage"};
    say("ERR %s t=%" PRIu32 "\r\n", names[code], HAL_GetTick());
}

static void command(const char *s, uint32_t received) {
    uint32_t now = HAL_GetTick();
    dp_observation o = view(now);
    bool finishing = !strcmp(s, "accept") || !strcmp(s, "reject");
    if (!finishing) reply_begin(received);
    if (!strcmp(s, "status")) {
        status();
    } else if (!strcmp(s, "detail")) {
        detail(clock_us() - received);
    } else if (!strcmp(s, "zero-metrics")) {
        say("ACK zero-metrics t=%" PRIu32 "\r\n", now);
        zero_stats = true;
    } else if (!strcmp(s, "selftest")) {
        say("SELF t=%" PRIu32 " hx=%u imu=%u adc=%u sd=%u journal=%u\r\n", now,
            (unsigned)hx_result, (unsigned)imu_result, adc_valid, (unsigned)sd_result, !recovering);
    } else if (!strcmp(s, "tasks") || !strcmp(s, "TASKS")) {
        os_report();
    } else if (!strcmp(s, "metrics")) {
        metrics();
    } else if (!strcmp(s, "reset")) {
        say("ACK reset t=%" PRIu32 "\r\n", now);
        NVIC_SystemReset();
    } else if (!strcmp(s, "arm-cut")) {
        cut_armed = true;
        say("ACK arm-cut t=%" PRIu32 "\r\n", now);
    } else if (!strcmp(s, "tare") || !strcmp(s, "portion")) {
        if (recovering) { refusal(DP_PORTION_STORAGE); return; }
        bool tare = *s == 't';
        dp_portion_result r = tare ? dp_portion_tare(&portion, &o) : dp_portion_start(&portion, &o);
        if (r != DP_PORTION_OK) refusal(r);
        else say("ACK %s t=%" PRIu32 " lag=%" PRIu32 " tare=%" PRId32 " target=%" PRIu32 "\r\n",
                 s, now, clock_us() - received, portion.tare_mg, portion.target_g);
    } else if (finishing) {
        if (recovering) { reply_begin(received); refusal(DP_PORTION_STORAGE); return; }
        dp_portion_result r = dp_portion_finish(&portion, &o, *s == 'r', journal.latest + 1, &pending);
        if (r != DP_PORTION_OK) { reply_begin(received); refusal(r); }
        else {
            finish_start = received;
            write_done = false;
            storage_due = now;
        }
    } else if (!strcmp(s, "export")) {
        if (recovering) { refusal(DP_PORTION_STORAGE); return; }
        if (exporting) { refusal(DP_PORTION_BUSY); return; }
        uint32_t first_seq = journal.latest >= DP_JOURNAL_CAP ? journal.latest - DP_JOURNAL_CAP + 1 : 1;
        export_count = export_index = 0;
        state_lock();
        for (uint32_t k = first_seq; k && k <= journal.latest; ++k) {
            const dp_record *r = dp_journal_get(&journal, k);
            if (r) export_records[export_count++] = *r;
        }
        state_unlock();
        exporting = true;
        export_start = received;
        say("BEGIN export t=%" PRIu32 " n=%u\r\n", now, export_count);
    } else {
        say("ERR command t=%" PRIu32 "\r\n", now);
    }
}

/* Keep RXNE enabled between bytes; HAL owns UART initialization and TX.
 * Discard damaged bytes, then let the parser resynchronize at a newline. */
void USART2_IRQHandler(void) {
    uint32_t flags = USART2->ISR;
    uint32_t errors = flags & (USART_ISR_ORE | USART_ISR_FE | USART_ISR_NE | USART_ISR_PE);
    if (errors) {
        USART2->ICR = USART_ICR_ORECF | USART_ICR_FECF | USART_ICR_NECF | USART_ICR_PECF;
        ++rx_errors;
        rx_lost = true;
    }
    if (!(flags & USART_ISR_RXNE_RXFNE)) return;
    uint8_t byte = (uint8_t)USART2->RDR;
    if (errors) return;
    unsigned next = (rx_head + 1) & (RX_CAP - 1);
    if (next == rx_tail) {
        ++rx_overflow;
        rx_lost = true;
    } else {
        rx_ring[rx_head] = byte;
        if (byte == '\n') rx_tick[rx_head] = clock_us();
        rx_head = next;
    }
}

static void receive(void) {
    if (rx_lost) {
        uint32_t mask = __get_PRIMASK();
        __disable_irq();
        rx_tail = rx_head;
        rx_lost = false;
        __set_PRIMASK(mask);
        discard = true;
        command_size = 0;
        bad_ascii = have_cr = false;
        say("ERR overflow t=%" PRIu32 "\r\n", HAL_GetTick());
    }
    if (rx_tail == rx_head) return;
    uint32_t t = work_start();
    for (unsigned budget = 0; budget < 64 && rx_tail != rx_head && !rx_lost; ++budget) {
        unsigned idx = rx_tail;
        uint8_t c = rx_ring[idx];
        uint32_t received = c == '\n' ? rx_tick[idx] : 0;
        rx_tail = (idx + 1) & (RX_CAP - 1);
        if (c == '\r') {
            if (have_cr) bad_ascii = true;
            have_cr = true;
            continue;
        }
        if (c == '\n') {
            if (discard || bad_ascii) {
                reply_begin(received);
                say("ERR %s t=%" PRIu32 "\r\n", discard ? "length" : "ascii", HAL_GetTick());
            } else {
                command_line[command_size] = '\0';
                command(command_line, received);
            }
            command_size = 0;
            bad_ascii = discard = have_cr = false;
            break;
        }
        if (have_cr || c < 0x20 || c > 0x7e) bad_ascii = true;
        if (command_size < sizeof(command_line) - 1 && !discard)
            command_line[command_size++] = (char)c;
        else
            discard = true;
    }
    work_end(T_COMMAND, t);
}

void dp_run_start(void) {
    paint_stack();
    __HAL_RCC_TIM3_CLK_ENABLE();
    TIM3->PSC = 47; TIM3->ARR = 65535; TIM3->EGR = TIM_EGR_UG;
    TIM3->SR = 0;
    TIM3->CR1 = TIM_CR1_CEN;
    HAL_NVIC_SetPriority(SysTick_IRQn, 3, 0);
    stats_start = clock_us();
 GPIO_InitTypeDef g={0};g.Mode=GPIO_MODE_OUTPUT_PP;g.Speed=GPIO_SPEED_FREQ_HIGH;
 g.Pin=GPIO_PIN_8|GPIO_PIN_4|GPIO_PIN_6|GPIO_PIN_7|GPIO_PIN_9|GPIO_PIN_10;HAL_GPIO_Init(GPIOA,&g);HAL_GPIO_WritePin(GPIOA,GPIO_PIN_4,GPIO_PIN_SET);hx_clock(0,0);
 g.Pin=GPIO_PIN_0|GPIO_PIN_1|GPIO_PIN_2|GPIO_PIN_3|GPIO_PIN_5;HAL_GPIO_Init(GPIOB,&g);
 g.Mode=GPIO_MODE_INPUT;g.Pull=GPIO_PULLUP;g.Pin=GPIO_PIN_4;HAL_GPIO_Init(GPIOB,&g);
 g.Mode=GPIO_MODE_INPUT;g.Pin=GPIO_PIN_1;HAL_GPIO_Init(GPIOA,&g);
 HAL_NVIC_DisableIRQ(EXTI0_1_IRQn);
 g.Mode=GPIO_MODE_ANALOG;g.Pull=GPIO_NOPULL;g.Pin=GPIO_PIN_0;HAL_GPIO_Init(GPIOA,&g);__HAL_RCC_ADC_CLK_ENABLE();
 adc.Instance=ADC1;adc.Init.ClockPrescaler=ADC_CLOCK_SYNC_PCLK_DIV4;adc.Init.Resolution=ADC_RESOLUTION_12B;
 adc.Init.DataAlign=ADC_DATAALIGN_RIGHT;adc.Init.ScanConvMode=ADC_SCAN_DISABLE;adc.Init.EOCSelection=ADC_EOC_SINGLE_CONV;
 adc.Init.NbrOfConversion=1;adc.Init.ExternalTrigConv=ADC_SOFTWARE_START;adc.Init.ExternalTrigConvEdge=ADC_EXTERNALTRIGCONVEDGE_NONE;
 adc.Init.Overrun=ADC_OVR_DATA_PRESERVED;adc.Init.SamplingTimeCommon1=ADC_SAMPLETIME_79CYCLES_5;
 if(HAL_ADC_Init(&adc)!=HAL_OK)Error_Handler();
 if(HAL_ADCEx_Calibration_Start(&adc)!=HAL_OK)Error_Handler();
 ADC_ChannelConfTypeDef ch={0};ch.Channel=ADC_CHANNEL_0;ch.Rank=ADC_REGULAR_RANK_1;ch.SamplingTime=ADC_SAMPLINGTIME_COMMON_1;
 if(HAL_ADC_ConfigChannel(&adc,&ch)!=HAL_OK)Error_Handler();
 HAL_NVIC_SetPriority(USART2_IRQn,1,0);
 USART2->CR3 |= USART_CR3_EIE;
 USART2->CR1 |= USART_CR1_RXNEIE_RXFNEIE;
 HAL_NVIC_EnableIRQ(USART2_IRQn);
 dp_i2c_gpio_start();
    say("BOOT DosePulse build=%s schema=1 board=C031C6 clock=SysTick48MHz\r\n", DP_BUILD_ID);
    uint32_t now = clock_us();
    for (unsigned i = T_IMU; i <= T_ADC; ++i) tasks[i].due = now;
    last_loop = now;

}

static void sensor_task(void *arg) {
    (void)arg;
    for (;;) {
        ++sensor_loops;sensor_stage=1;acquire();
        sensor_stage=2;if (release(T_IMU,clock_us())) run_imu();
        sensor_stage=3;if (release(T_HX,clock_us())) run_hx();
        sensor_stage=4;if (release(T_ADC,clock_us())) run_adc();
        sensor_stage=5;
        /* Bounded sleep prevents catch-up polling from starving control/SD.
         * The per-device absolute release counters retain20/100ms deadlines. */
        vTaskDelay(1);
    }
}
static void storage_task(void *arg) {
    (void)arg;
    for (;;) { storage(); vTaskDelay(1); }
}
static void control_task(void *arg) {
    (void)arg;
    for (;;) {
        uint32_t now=clock_us();
        if (tasks[T_LOOP].runtime.n) observe(&tasks[T_LOOP].interval,now-last_loop);
        last_loop=now;
        dp_observation o=view(HAL_GetTick());
        state_lock(); dp_portion_update(&portion,&o); state_unlock();
        receive();
        export_step();
        uint32_t ms=HAL_GetTick();
        if (due(ms,heartbeat_at)) {
            heartbeat_at=ms+1000;
            say("HEART t=%" PRIu32 " us=%" PRIu32 " seq=%" PRIu32 " phase=%u stable=%u valid=%u heap=%" PRIu32 "\r\n",
                ms,clock_us(),journal.latest,(unsigned)portion.phase,view(ms).stable,first_valid,dp_heap_bytes());
        }
        observe(&tasks[T_LOOP].runtime,clock_us()-now);
        if (zero_stats) {
            state_lock();
            zero_stats=false;
            for(unsigned i=0;i<T_NTASK;i++) {
                tasks[i].runtime=tasks[i].interval=tasks[i].late=(stats){0};tasks[i].missed=0;
            }
            reply_lag=commit_lag=export_lag=(stats){0};
            busy_us=clock_corrections=clock_back_max=0;stats_start=clock_us();
            TaskStatus_t idle_state;
            vTaskGetInfo(xTaskGetIdleTaskHandle(),&idle_state,pdFALSE,eInvalid);
            idle_at_zero=idle_state.ulRunTimeCounter;
            state_unlock();
        }
        vTaskDelay(1);
    }
}
static void os_report(void) {
    /* Do not suspend scheduling across UART. Snapshot each task separately. */
    TaskHandle_t handles[]={sensor_handle,control_handle,storage_handle,xTaskGetIdleTaskHandle()};
    static const char *const names[]={"sensor","control","storage","IDLE"};
    say("OS tick=%u switches=%" PRIu32 " tx_error=%" PRIu32 " heap_total=%u free=%u min=%u\r\n",
        (unsigned)configTICK_RATE_HZ,switches,tx_errors,(unsigned)configTOTAL_HEAP_SIZE,
        (unsigned)xPortGetFreeHeapSize(),(unsigned)xPortGetMinimumEverFreeHeapSize());
    say("OS sensor_stage=%" PRIu32 " loops=%" PRIu32 " due=%" PRIu32 " period=%" PRIu32 "\r\n",sensor_stage,sensor_loops,tasks[T_IMU].due,tasks[T_IMU].period);
    state_lock();dp_quality q=quality;state_unlock();
    say("Q mass=%" PRIu32 " motion=%" PRIu32 " since=%" PRIu32 " n=%u raw=%" PRId32 " valid=%u/%u\r\n",q.last_mass,q.last_motion,q.since,q.count,raw_mg,q.mass_valid,q.motion_valid);
    for(unsigned i=0;i<4;i++) {
        TaskStatus_t st;
        vTaskGetInfo(handles[i],&st,pdTRUE,eInvalid);
        say("TASK name=%s priority=%u free_words=%u runtime_ms=%" PRIu32 " state=%u\r\n",names[i],
            (unsigned)st.uxCurrentPriority,(unsigned)st.usStackHighWaterMark,(uint32_t)st.ulRunTimeCounter,(unsigned)st.eCurrentState);
    }
    say("OS end\r\n");
}
void dp_run_poll(void) {
    /* Initialise heap_4 metadata once so free/min reporting is meaningful. */
    void *heap_probe=pvPortMalloc(1);
    configASSERT(heap_probe);vPortFree(heap_probe);
    tx_mutex=xSemaphoreCreateMutexStatic(&tx_mutex_buf);
    configASSERT(tx_mutex);
    sensor_handle=xTaskCreateStatic(sensor_task,"sensor",224,0,3,sensor_stack,&sensor_tcb);
    control_handle=xTaskCreateStatic(control_task,"control",352,0,2,control_stack,&control_tcb);
    storage_handle=xTaskCreateStatic(storage_task,"storage",256,0,1,storage_stack,&storage_tcb);
    configASSERT(sensor_handle && control_handle && storage_handle);
    scheduler_started=true;
    vTaskStartScheduler();
    dp_assert_fail("scheduler",0);
}
