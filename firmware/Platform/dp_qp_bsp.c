#include "main.h"
#include "dp_run.h"
#include "qpc.h"
#include <stdio.h>
#include <string.h>

extern UART_HandleTypeDef huart2;
extern void dp_qp_launch(void);
static StaticTask_t idle_task;
static StackType_t idle_stack[configMINIMAL_STACK_SIZE];

static void boot_line(char const *s) {
    HAL_UART_Transmit(&huart2, (uint8_t *)s, (uint16_t)strlen(s), 100);
}
void dp_probe_mark(unsigned index) {
    static uint16_t const pins[3] = {GPIO_PIN_6,GPIO_PIN_7,GPIO_PIN_9};
    HAL_GPIO_TogglePin(GPIOA, pins[index]);
}
void dp_trace_switch(void *task) {
    (void)task;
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
void vPortSetupTimerInterrupt(void) { HAL_SYSTICK_Config(SystemCoreClock / 1000u); }
void vApplicationTickHook(void) {
    BaseType_t woken = pdFALSE;
    QTIMEEVT_TICK_FROM_ISR(0U, &woken, 0);
    portYIELD_FROM_ISR(woken);
}
void QF_onStartup(void) { }
void QF_onCleanup(void) { }
void dp_run_start(void) {
    GPIO_InitTypeDef g={0};
    g.Mode=GPIO_MODE_OUTPUT_PP;
    g.Speed=GPIO_SPEED_FREQ_HIGH;
    g.Pin=GPIO_PIN_6|GPIO_PIN_7|GPIO_PIN_9;
    HAL_GPIO_Init(GPIOA,&g);
    g.Pin=GPIO_PIN_1|GPIO_PIN_2;
    HAL_GPIO_Init(GPIOB,&g);
    boot_line("BOOT DosePulse build=" DP_BUILD_ID " schema=1 board=C031C6 clock=SysTick48MHz\r\n");
    QF_init();
    dp_qp_launch();
}
void dp_run_poll(void) { (void)QF_run(); }
