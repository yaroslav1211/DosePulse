#ifndef FREERTOS_CONFIG_H
#define FREERTOS_CONFIG_H
#include <stdint.h>
extern uint32_t HAL_GetTick(void);
void dp_assert_fail(const char *,unsigned);
void dp_trace_switch(void *);
#ifndef DP_TICK_HZ
#define DP_TICK_HZ 1000
#endif
#ifndef DP_HEAP_SIZE
#define DP_HEAP_SIZE 256
#endif
#ifndef DP_STACK_CHECK
#define DP_STACK_CHECK 2
#endif
#define configENABLE_MPU 0
#define configUSE_PREEMPTION 1
#define configUSE_TIME_SLICING 1
#define configCPU_CLOCK_HZ 48000000UL
#define configTICK_RATE_HZ DP_TICK_HZ
#define configMAX_PRIORITIES 6
#define configMINIMAL_STACK_SIZE 64
#define configMAX_TASK_NAME_LEN 12
#define configTICK_TYPE_WIDTH_IN_BITS TICK_TYPE_WIDTH_32_BITS
#define configIDLE_SHOULD_YIELD 1
#define configSUPPORT_STATIC_ALLOCATION 1
#define configSUPPORT_DYNAMIC_ALLOCATION 1
#define configTOTAL_HEAP_SIZE DP_HEAP_SIZE
#define configUSE_MUTEXES 1
#define configUSE_RECURSIVE_MUTEXES 0
#define configUSE_COUNTING_SEMAPHORES 0
#define configUSE_TASK_NOTIFICATIONS 1
#define configUSE_TIMERS 0
#define configCHECK_FOR_STACK_OVERFLOW DP_STACK_CHECK
#define configUSE_MALLOC_FAILED_HOOK 1
#define configUSE_IDLE_HOOK 0
#ifdef DP_QP
#define configUSE_TICK_HOOK 1
#else
#define configUSE_TICK_HOOK 0
#endif
#define configUSE_TICKLESS_IDLE 0
#define configUSE_TRACE_FACILITY 1
#define configGENERATE_RUN_TIME_STATS 1
#define configUSE_STATS_FORMATTING_FUNCTIONS 0
#define portCONFIGURE_TIMER_FOR_RUN_TIME_STATS() ((void)0)
#define portGET_RUN_TIME_COUNTER_VALUE() HAL_GetTick()
#define traceTASK_SWITCHED_IN() dp_trace_switch((void *)pxCurrentTCB)
#ifdef DP_QP_PRODUCT
void dp_qpeak(void *queue,unsigned count);
#define traceQUEUE_SEND(q) dp_qpeak((void *)(q),(unsigned)(q)->uxMessagesWaiting+1U)
#define traceQUEUE_SEND_FROM_ISR(q) traceQUEUE_SEND(q)
#endif
#define configASSERT(x) do { if(!(x)) dp_assert_fail(__FILE__,__LINE__); } while(0)
#define INCLUDE_vTaskDelay 1
#define INCLUDE_xTaskDelayUntil 1
#define INCLUDE_vTaskSuspend 1
#define INCLUDE_uxTaskGetStackHighWaterMark 1
#define INCLUDE_xTaskGetIdleTaskHandle 1
#define INCLUDE_xTaskGetSchedulerState 1
#define INCLUDE_vTaskPrioritySet 1
#define INCLUDE_uxTaskPriorityGet 1
#define SysTick_Handler xPortSysTickHandler
#endif
