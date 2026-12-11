/* Host-test stub of FreeRTOS task.h. */
#ifndef HOST_TASK_H
#define HOST_TASK_H
#include "FreeRTOS.h"
static inline BaseType_t xTaskCreate(void (*f)(void *), const char *n, unsigned s, void *a, UBaseType_t p, TaskHandle_t *h)
{ (void)f; (void)n; (void)s; (void)a; (void)p; if (h) *h = 0; return 0; }
static inline uint32_t ulTaskNotifyTake(BaseType_t c, TickType_t t) { (void)c; (void)t; return 0; }
static inline void xTaskNotifyGive(TaskHandle_t h) { (void)h; }
static inline void vTaskDelay(TickType_t t) { (void)t; }
static inline void vTaskDelete(TaskHandle_t h) { (void)h; }
static inline TaskHandle_t xTaskGetCurrentTaskHandle(void) { return 0; }   /* fb.c viewports: one task */
#endif
