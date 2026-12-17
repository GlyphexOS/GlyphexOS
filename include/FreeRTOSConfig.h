/*
 * GlyphexOS - FreeRTOS configuration for the i.MX6SLL (Cortex-A9, GIC PL390).
 */
#ifndef FREERTOS_CONFIG_H
#define FREERTOS_CONFIG_H

#include <stdint.h>

#define configCPU_CLOCK_HZ                      996000000UL
#define configTICK_RATE_HZ                      ((TickType_t)1000)
#define configUSE_PREEMPTION                    1
#define configUSE_TIME_SLICING                  1
#define configUSE_PORT_OPTIMISED_TASK_SELECTION 1
#define configMAX_PRIORITIES                    16
#define configMINIMAL_STACK_SIZE                ((uint16_t)1024)   /* words */
#define configMAX_TASK_NAME_LEN                 16
#define configTICK_TYPE_WIDTH_IN_BITS           TICK_TYPE_WIDTH_32_BITS
#define configIDLE_SHOULD_YIELD                 1
#define configUSE_TASK_NOTIFICATIONS            1
#define configTASK_NOTIFICATION_ARRAY_ENTRIES   2
#define configUSE_MUTEXES                       1
#define configUSE_RECURSIVE_MUTEXES             1
#define configUSE_COUNTING_SEMAPHORES           1
#define configQUEUE_REGISTRY_SIZE               16
#define configUSE_QUEUE_SETS                    0
#define configENABLE_BACKWARD_COMPATIBILITY     0
#define configNUM_THREAD_LOCAL_STORAGE_POINTERS 4
/* Slot 3 is the package a task works for (userspace/net/vpn.c). A new task
 * works for the same one as the task that starts it. */
#define traceTASK_CREATE(pxNewTCB) \
    do { if (pxCurrentTCB != NULL && pxCurrentTCB != (pxNewTCB)) \
             (pxNewTCB)->pvThreadLocalStoragePointers[3] = pxCurrentTCB->pvThreadLocalStoragePointers[3]; } while (0)
#define configUSE_NEWLIB_REENTRANT              1
#define configSTACK_DEPTH_TYPE                  uint32_t
#define configMESSAGE_BUFFER_LENGTH_TYPE        size_t

/* Memory: heap_3 (newlib malloc, protected by the scheduler lock). */
#define configSUPPORT_STATIC_ALLOCATION         0
#define configSUPPORT_DYNAMIC_ALLOCATION        1
#define configTOTAL_HEAP_SIZE                   (64u * 1024u * 1024u)   /* unused by heap_3 */
#define configAPPLICATION_ALLOCATED_HEAP        0

/* Hooks */
#define configUSE_IDLE_HOOK                     1
#define configUSE_TICK_HOOK                     1
#define configCHECK_FOR_STACK_OVERFLOW          2
#define configUSE_MALLOC_FAILED_HOOK            1
#define configUSE_DAEMON_TASK_STARTUP_HOOK      0

/* Run-time statistics (/proc/tasks) */
#define configGENERATE_RUN_TIME_STATS           1
#define configRUN_TIME_COUNTER_TYPE             uint64_t
#define configUSE_TRACE_FACILITY                1
#define configUSE_STATS_FORMATTING_FUNCTIONS    1
extern uint64_t time_runtime_counter(void);
#define portCONFIGURE_TIMER_FOR_RUN_TIME_STATS()
#define portGET_RUN_TIME_COUNTER_VALUE()        time_runtime_counter()

/* Software timers */
#define configUSE_TIMERS                        1
#define configTIMER_TASK_PRIORITY               (configMAX_PRIORITIES - 1)
#define configTIMER_QUEUE_LENGTH                16
#define configTIMER_TASK_STACK_DEPTH            2048

/* Cortex-A9 port: GIC (PL390) with 32 priority levels. */
#define configINTERRUPT_CONTROLLER_BASE_ADDRESS         0x00A01000UL
#define configINTERRUPT_CONTROLLER_CPU_INTERFACE_OFFSET (-0xF00L)
#define configUNIQUE_INTERRUPT_PRIORITIES               32
#define configMAX_API_CALL_INTERRUPT_PRIORITY           18
#define configUSE_TASK_FPU_SUPPORT                      2

void vConfigureTickInterrupt(void);
void vClearTickInterrupt(void);
#define configSETUP_TICK_INTERRUPT()   vConfigureTickInterrupt()
#define configCLEAR_TICK_INTERRUPT()   vClearTickInterrupt()

/* Assertions */
extern void vAssertCalled(const char *file, int line);
#define configASSERT(x) do { if (!(x)) vAssertCalled(__FILE__, __LINE__); } while (0)

/* API inclusion */
#define INCLUDE_vTaskPrioritySet                1
#define INCLUDE_uxTaskPriorityGet               1
#define INCLUDE_vTaskDelete                     1
#define INCLUDE_vTaskSuspend                    1
#define INCLUDE_xTaskDelayUntil                 1
#define INCLUDE_vTaskDelay                      1
#define INCLUDE_xTaskGetSchedulerState          1
#define INCLUDE_xTaskGetCurrentTaskHandle       1
#define INCLUDE_uxTaskGetStackHighWaterMark     1
#define INCLUDE_xTaskGetIdleTaskHandle          1
#define INCLUDE_eTaskGetState                   1
#define INCLUDE_xSemaphoreGetMutexHolder        1
#define INCLUDE_xTimerPendFunctionCall          1
#define INCLUDE_xTaskAbortDelay                 1
#define INCLUDE_xTaskGetHandle                  1

#endif
