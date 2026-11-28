/* Isolated measurements for the DosePulse scheduling and resource design.
 * DP_DIAG:1mutex,2binary,3stackreference,4stackcheck,5stackunchecked,
 * 6starvation,7queue,8heap,9notification. Never substitutes a product run. */
#include "main.h"
#include "dp_run.h"
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"
#include "queue.h"
#include <stdio.h>
#include <stdbool.h>
#include <string.h>
#include <inttypes.h>
extern UART_HandleTypeDef huart2;
static TaskHandle_t low_h,mid_h,high_h;
static StaticTask_t tcb[4];
static StackType_t low_stack[256],mid_stack[128],high_stack[256],idle_stack[64];
static StaticSemaphore_t sem_buf;
static SemaphoreHandle_t resource;
static StaticQueue_t queue_buf;
static uint32_t queue_store[4];
static QueueHandle_t queue;
static volatile unsigned round_no, low_count, high_count, isr_count;
static volatile uint32_t epoch;
static uint32_t switches;
static volatile bool live;
static char output[200];
static void say(const char *s) { HAL_UART_Transmit(&huart2,(uint8_t *)s,(uint16_t)strlen(s),100); }
void dp_assert_fail(const char *file,unsigned line) {
    __disable_irq();
    snprintf(output,sizeof(output),"FATAL assert file=%s line=%u\r\n",file,line);say(output);for(;;){}
}
void vApplicationMallocFailedHook(void) { __disable_irq();say("FATAL malloc_failed\r\n");for(;;){} }
void vApplicationStackOverflowHook(TaskHandle_t t,char *name) {
    (void)t;__disable_irq();say("FATAL stack ");say(name);say("\r\n");for(;;){}
}
void dp_trace_switch(void *t) { (void)t;++switches;GPIOB->ODR^=GPIO_PIN_1; }
void vApplicationGetIdleTaskMemory(StaticTask_t **t,StackType_t **s,uint32_t *n) {
    *t=&tcb[3];*s=idle_stack;*n=64;
}
void vPortSetupTimerInterrupt(void) { HAL_SYSTICK_Config(SystemCoreClock/1000u); }
static void spin_ms(uint32_t ms) {
    uint32_t start=HAL_GetTick();while(HAL_GetTick()-start<ms){ __asm volatile("nop"); }
}
static uint32_t runtime(TaskHandle_t task) {
    TaskStatus_t st;vTaskGetInfo(task,&st,pdTRUE,eInvalid);return st.ulRunTimeCounter;
}
/* The high task blocks first; low takes the resource before admitting high+mid.
 * Low must perform40ms CPU work; mid can postpone it by80ms without inheritance. */
static void low_task(void *arg) {
    (void)arg;
#if DP_DIAG == 1 || DP_DIAG == 2
    for(unsigned n=0;n<30;n++) {
        xSemaphoreTake(resource,portMAX_DELAY);
        round_no=n;epoch=HAL_GetTick();
        GPIOA->BSRR=GPIO_PIN_6;
        xTaskNotifyGive(high_h);
        xTaskNotifyGive(mid_h);
        spin_ms(40);
        GPIOA->BRR=GPIO_PIN_6;
        xSemaphoreGive(resource);
        ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    say("DIAG done inversion n=30\r\n");
#elif DP_DIAG == 3 || DP_DIAG == 4 || DP_DIAG == 5
    /* Real stack pressure. The guard also reveals unchecked writes below the
     * advertised stack region without writing unrelated application objects. */
    extern void dp_stack_load(unsigned);
    for(unsigned n=0;n<30;n++) { dp_stack_load(4);vTaskDelay(1); }
    snprintf(output,sizeof(output),"DIAG stack_done free_words=%u\r\n",(unsigned)uxTaskGetStackHighWaterMark(NULL));say(output);
#elif DP_DIAG == 6
    for(;;) {++low_count;vTaskDelay(1);}
#elif DP_DIAG == 7
    unsigned sent=0,lost=0,received=0,timeouts=0;uint32_t item;
    for(unsigned n=0;n<100;n++) {
        item=n;
        if(xQueueSend(queue,&item,0)==pdTRUE)sent++;else lost++;
    }
    item=100;
    if(xQueueSend(queue,&item,pdMS_TO_TICKS(20))!=pdTRUE)timeouts++;
    while(xQueueReceive(queue,&item,0)==pdTRUE)received++;
    snprintf(output,sizeof(output),"DIAG queue produced=100 sent=%u lost=%u received=%u timeout=%u\r\n",sent,lost,received,timeouts);say(output);say("DIAG done queue\r\n");
#elif DP_DIAG == 8
    /* Dynamic object creation uses the selected256/64B heap and actual hook. */
    for(unsigned n=0;n<16;n++) { QueueHandle_t q=xQueueCreate(8,sizeof(uint32_t));configASSERT(q); }
#elif DP_DIAG == 9
    for(unsigned n=0;n<30;n++) {
        vTaskDelay(pdMS_TO_TICKS(30));
        epoch=HAL_GetTick();GPIOA->ODR^=GPIO_PIN_6;xTaskNotifyGive(high_h);
        ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
    }
    say("DIAG notify_done n=30; send30 UART N bytes for ISR samples\r\n");
#endif
    vTaskSuspend(NULL);for(;;){}
}
__attribute__((noinline)) void dp_stack_load(unsigned depth) {
    volatile unsigned char frame[96];
    for(unsigned i=0;i<sizeof(frame);i++)frame[i]=(unsigned char)(depth+i);
    if(depth)dp_stack_load(depth-1);
    __asm volatile(""::"r"(frame):"memory");
    if(frame[0]!=(unsigned char)depth)dp_assert_fail("frame",depth);
}
static void mid_task(void *arg) {
    (void)arg;
    for(;;){ulTaskNotifyTake(pdTRUE,portMAX_DELAY);GPIOA->BSRR=GPIO_PIN_9;spin_ms(80);GPIOA->BRR=GPIO_PIN_9;}
}
static void high_task(void *arg) {
    (void)arg;
#if DP_DIAG == 6
    for(unsigned n=0;n<30;n++) {
        vTaskDelay(pdMS_TO_TICKS(20));
        uint32_t idle_before=runtime(xTaskGetIdleTaskHandle()),low_before=runtime(low_h),before=low_count;
        GPIOA->BSRR=GPIO_PIN_10;spin_ms(100);GPIOA->BRR=GPIO_PIN_10;
        uint32_t idle_after=runtime(xTaskGetIdleTaskHandle()),low_after=runtime(low_h),after=low_count;
        snprintf(output,sizeof(output),"DIAG starvation n=%u low_delta=%" PRIu32 " idle_ms=%" PRIu32 " low_ms=%" PRIu32 "\r\n",n,after-before,idle_after-idle_before,low_after-low_before);say(output);
    }
    say("DIAG done starvation n=30\r\n");
    vTaskSuspend(low_h);
    vTaskSuspend(NULL);
#else
    for(;;) {
        ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
        uint32_t start=HAL_GetTick();
#if DP_DIAG == 1 || DP_DIAG == 2
        xSemaphoreTake(resource,portMAX_DELAY);
        GPIOA->ODR^=GPIO_PIN_10;
        uint32_t wait=HAL_GetTick()-start;
        xSemaphoreGive(resource);
        snprintf(output,sizeof(output),"DIAG inversion n=%u wait_ms=%" PRIu32 " from_low_ms=%" PRIu32 "\r\n",round_no,wait,HAL_GetTick()-epoch);say(output);
#else
        GPIOA->ODR^=GPIO_PIN_10;
        snprintf(output,sizeof(output),"DIAG notify n=%u lag_ms=%" PRIu32 " isr=%u switches=%" PRIu32 "\r\n",high_count++,start-epoch,isr_count,switches);say(output);
#endif
        xTaskNotifyGive(low_h);
    }
#endif
}
void USART2_IRQHandler(void) {
    uint32_t flags=USART2->ISR;
    USART2->ICR=USART_ICR_ORECF|USART_ICR_FECF|USART_ICR_NECF|USART_ICR_PECF;
    if(flags&USART_ISR_RXNE_RXFNE) {
        uint8_t value=(uint8_t)USART2->RDR;
        if(live && value=='N') {
            epoch=HAL_GetTick();++isr_count;GPIOA->ODR^=GPIO_PIN_7;
            BaseType_t woken=pdFALSE;vTaskNotifyGiveFromISR(high_h,&woken);portYIELD_FROM_ISR(woken);
        }
    }
}
void dp_run_start(void) {
    GPIO_InitTypeDef g={0};g.Mode=GPIO_MODE_OUTPUT_PP;g.Speed=GPIO_SPEED_FREQ_HIGH;
    g.Pin=GPIO_PIN_6|GPIO_PIN_7|GPIO_PIN_9|GPIO_PIN_10;HAL_GPIO_Init(GPIOA,&g);
    g.Pin=GPIO_PIN_0|GPIO_PIN_1|GPIO_PIN_2;HAL_GPIO_Init(GPIOB,&g);
    snprintf(output,sizeof(output),"BOOT DosePulse OS_DIAG=%u tick=%u heap=%u check=%u\r\n",DP_DIAG,DP_TICK_HZ,DP_HEAP_SIZE,DP_STACK_CHECK);say(output);
}
void dp_run_poll(void) {
#if DP_DIAG == 1
    resource=xSemaphoreCreateMutexStatic(&sem_buf);
#else
    resource=xSemaphoreCreateBinaryStatic(&sem_buf);xSemaphoreGive(resource);
#endif
    queue=xQueueCreateStatic(4,sizeof(uint32_t),(uint8_t *)queue_store,&queue_buf);
    configASSERT(resource&&queue);
    /* All backing storage remains large; only the measured stack declaration
     * shrinks in4/5. The actual load passes below its bottom into own padding. */
#if DP_DIAG == 4 || DP_DIAG == 5
    low_h=xTaskCreateStatic(low_task,"load",96,0,1,low_stack+160,&tcb[0]);
#else
    low_h=xTaskCreateStatic(low_task,"low",256,0,1,low_stack,&tcb[0]);
#endif
    mid_h=xTaskCreateStatic(mid_task,"mid",128,0,2,mid_stack,&tcb[1]);
    high_h=xTaskCreateStatic(high_task,"high",256,0,3,high_stack,&tcb[2]);
    HAL_NVIC_SetPriority(USART2_IRQn,1,0);HAL_NVIC_EnableIRQ(USART2_IRQn);
    USART2->CR1|=USART_CR1_RXNEIE_RXFNEIE;USART2->CR3|=USART_CR3_EIE;
    live=true;vTaskStartScheduler();dp_assert_fail("start",0);
}
