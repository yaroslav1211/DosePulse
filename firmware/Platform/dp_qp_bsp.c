#include "main.h"
#include "dp_run.h"
#include "qpc.h"
#include <stdio.h>
#include <string.h>

extern UART_HandleTypeDef huart2;
extern void dp_qp_launch(void);
static StaticTask_t idle_task;
static StackType_t idle_stack[configMINIMAL_STACK_SIZE];
#ifdef DP_QP_PRODUCT
#include "dp_ao.h"
extern uint8_t _estack, _Min_Stack_Size;
static uint32_t switches;
static uint32_t serviced_tick_ms;
extern void xPortSysTickHandler(void);
static void paint_msp(void) {
    volatile uint32_t *at=(uint32_t *)((uintptr_t)&_estack-(uintptr_t)&_Min_Stack_Size);
    uintptr_t limit=(uintptr_t)__get_MSP()-64;
    while((uintptr_t)at<limit) *at++=0xD05ECAFEu;
}
unsigned dp_msp_used(void) {
    volatile uint32_t const *at=(uint32_t *)((uintptr_t)&_estack-(uintptr_t)&_Min_Stack_Size);
    while((uintptr_t)at<(uintptr_t)&_estack && *at==0xD05ECAFEu)++at;
    return (unsigned)((uintptr_t)&_estack-(uintptr_t)at);
}
uint32_t dp_switch_count(void) { return switches; }
#endif

static void boot_line(char const *s) {
    HAL_UART_Transmit(&huart2, (uint8_t *)s, (uint16_t)strlen(s), 100);
}
void dp_probe_mark(unsigned index) {
    static uint16_t const pins[3] = {GPIO_PIN_6,GPIO_PIN_7,GPIO_PIN_9};
    HAL_GPIO_TogglePin(GPIOA, pins[index]);
}
void dp_trace_switch(void *task) {
    (void)task;
#ifdef DP_QP_PRODUCT
    ++switches;
#endif
    GPIOB->ODR ^= GPIO_PIN_1;
}
void dp_assert_fail(char const *s, unsigned line) {
    __disable_irq();
    char buf[96];
    snprintf(buf, sizeof(buf), "FATAL %s %u\r\n", s, line);
    boot_line(buf);
    for (;;) { }
}
Q_NORETURN Q_onError(char const * const module, int_t const id) {
    dp_assert_fail(module, (unsigned)id);
    for (;;) { }
}
void vApplicationStackOverflowHook(TaskHandle_t task, char *name) {
    (void)task;
    dp_assert_fail(name, 0);
}
void vApplicationMallocFailedHook(void) { dp_assert_fail("heap", 0); }
void vApplicationGetIdleTaskMemory(StaticTask_t **task, StackType_t **stack, uint32_t *size) {
    *task = &idle_task;
    *stack = idle_stack;
    *size = configMINIMAL_STACK_SIZE;
}
void vPortSetupTimerInterrupt(void) {
#ifdef DP_QP_PRODUCT
    serviced_tick_ms = HAL_GetTick();
#endif
    HAL_SYSTICK_Config(SystemCoreClock / 1000u);
}
#ifdef DP_QP_PRODUCT
void dp_qp_systick(void) {
    /* Wokwi may enter SysTick with PRIMASK set. Defer the kernel tick until
     * an unmasked entry so it cannot post into an interrupted queue update. */
    if (__get_PRIMASK() || xTaskGetSchedulerState() == taskSCHEDULER_NOT_STARTED) return;
    uint32_t const now = HAL_GetTick();
    uint32_t const tick_ms = 1000U / configTICK_RATE_HZ;
    while (now - serviced_tick_ms >= tick_ms) {
        serviced_tick_ms += tick_ms;
        GPIOB->BSRR = GPIO_PIN_2;
        xPortSysTickHandler();
        GPIOB->BRR = GPIO_PIN_2;
    }
}
#endif
void vApplicationTickHook(void) {
    BaseType_t woken = pdFALSE;
    QTIMEEVT_TICK_FROM_ISR(0U, &woken, 0);
    portYIELD_FROM_ISR(woken);
}
void QF_onStartup(void) {
#ifdef DP_QP_PRODUCT
    dp_uart_irq_enable();
#endif
}
void QF_onCleanup(void) { }
void dp_run_start(void) {
#ifdef DP_QP_PRODUCT
    paint_msp();
    dp_sensor_hw_init();
#else
    GPIO_InitTypeDef g={0};
    g.Mode=GPIO_MODE_OUTPUT_PP;
    g.Speed=GPIO_SPEED_FREQ_HIGH;
    g.Pin=GPIO_PIN_6|GPIO_PIN_7|GPIO_PIN_9;
    HAL_GPIO_Init(GPIOA,&g);
    g.Pin=GPIO_PIN_1|GPIO_PIN_2;
    HAL_GPIO_Init(GPIOB,&g);
#endif
    boot_line("BOOT DosePulse build=" DP_BUILD_ID " schema=1 board=C031C6 clock=SysTick48MHz\r\n");
    QF_init();
#ifdef DP_QP_PRODUCT
    dp_products_init();
#else
    dp_qp_launch();
#endif
}
void dp_run_poll(void) { (void)QF_run(); }
