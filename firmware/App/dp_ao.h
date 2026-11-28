#ifndef DP_AO_H
#define DP_AO_H
#include "qpc.h"
#include "dp_portion.h"
#include "dp_quality.h"
#include "dp_sd.h"

enum {
    SENSOR_TICK=Q_USER_SIG, CARD_TICK, CONTROL_TICK, SAMPLE_READY, LINE_READY,
    CARD_READY, STORE_REQ, STORE_DONE, STORE_FAULT, EXPORT_REQ, EXPORT_REC,
    EXPORT_BEGIN, EXPORT_END, EXPORT_BUSY, ARM_CUT
};
typedef struct {
    QEvt super;
    dp_observation observation;
    uint32_t last_mass, last_motion, since, missed;
    uint32_t imu_start_us, imu_duration_us, imu_late_ms;
    int32_t hx;
    uint16_t adc, count;
    uint8_t valid, moving, imu, scale;
} ScaleSample;
typedef struct { QEvt super; uint32_t ms; char text[64]; uint8_t error; } InputLine;
typedef struct { QEvt super; dp_record record; uint32_t received; } JournalEvent;

extern QActive *const weigh_ao;
extern QActive *const portion_ao;
extern QActive *const archive_ao;
void dp_weigh_start(void);
void dp_portion_start_ao(void);
void dp_archive_start(void);
void dp_products_init(void);
uint32_t dp_now(void);
uint32_t dp_clock_us(void);
void dp_sensor_hw_init(void);
dp_bus *dp_sensor_bus(void);
dp_spi *dp_card_bus(void);
void dp_adc_arm(void);
bool dp_adc_take(uint16_t *result);
void dp_marker(unsigned channel, bool value);
void dp_response_edge(void);
void dp_arm_powercut(unsigned remaining_bytes);
void dp_uart_irq_enable(void);
bool dp_uart_enqueue(char const *data, unsigned len);
void dp_rx_byte_isr(uint8_t byte, bool error, BaseType_t *woken);
unsigned dp_msp_used(void);
uint32_t dp_switch_count(void);
void dp_qp_discard_log(void);
#endif
