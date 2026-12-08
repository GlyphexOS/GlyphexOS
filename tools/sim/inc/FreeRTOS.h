/* gxsim: minimal FreeRTOS types. */
#ifndef SIM_FREERTOS_H
#define SIM_FREERTOS_H
#include <stdint.h>
typedef void *TaskHandle_t;
typedef void *QueueHandle_t;
typedef long BaseType_t;
typedef unsigned long UBaseType_t;
typedef uint32_t TickType_t;
typedef uint32_t StackType_t;
#define pdPASS 1
#define pdTRUE 1
#define pdFALSE 0
#define pdMS_TO_TICKS(x) ((TickType_t)(x))
#define portMAX_DELAY 0xFFFFFFFFu
#define tskIDLE_PRIORITY 0
#define configMAX_PRIORITIES 16
#endif
