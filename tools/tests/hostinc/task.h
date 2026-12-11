/* Host-test stub of FreeRTOS task.h. */
#ifndef HOST_TASK_H
#define HOST_TASK_H
#include "FreeRTOS.h"
#ifdef UPDATE_TEST
/* update_test.c sets this to run a created task to its end at once (the
 * updater's check and download tasks end with vTaskDelete(NULL)). */
extern int host_task_run_sync;
#endif
static inline BaseType_t xTaskCreate(void (*f)(void *), const char *n, unsigned s, void *a, UBaseType_t p, TaskHandle_t *h)
{
    (void)n; (void)s; (void)p; if (h) *h = 0;
#ifdef UPDATE_TEST
    if (host_task_run_sync) { f(a); return pdPASS; }
#endif
    (void)f; (void)a;
    return 0;
}
static inline uint32_t ulTaskNotifyTake(BaseType_t c, TickType_t t) { (void)c; (void)t; return 0; }
static inline void xTaskNotifyGive(TaskHandle_t h) { (void)h; }
static inline void vTaskDelay(TickType_t t) { (void)t; }
static inline void vTaskDelete(TaskHandle_t h) { (void)h; }
static inline TaskHandle_t xTaskGetCurrentTaskHandle(void) { return 0; }   /* fb.c viewports: one task */
#endif
