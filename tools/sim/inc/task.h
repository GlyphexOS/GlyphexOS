#ifndef SIM_TASK_H
#define SIM_TASK_H
#include "FreeRTOS.h"
BaseType_t xTaskCreate(void (*f)(void *), const char *n, uint32_t s, void *a, UBaseType_t p, TaskHandle_t *h);
void vTaskDelay(TickType_t t);
void vTaskDelete(TaskHandle_t t);
uint32_t ulTaskNotifyTake(BaseType_t c, TickType_t t);
BaseType_t xTaskNotifyGive(TaskHandle_t h);
#endif
