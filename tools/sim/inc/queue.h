#ifndef SIM_QUEUE_H
#define SIM_QUEUE_H
#include "FreeRTOS.h"
QueueHandle_t xQueueCreate(UBaseType_t len, UBaseType_t size);
BaseType_t xQueueSend(QueueHandle_t q, const void *item, TickType_t t);
BaseType_t xQueueSendToFront(QueueHandle_t q, const void *item, TickType_t t);
BaseType_t xQueueReceive(QueueHandle_t q, void *item, TickType_t t);
BaseType_t xQueuePeek(QueueHandle_t q, void *item, TickType_t t);
void vQueueDelete(QueueHandle_t q);
#endif
