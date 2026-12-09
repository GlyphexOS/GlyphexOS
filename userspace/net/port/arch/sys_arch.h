/* GlyphexOS - lwIP OS abstraction on FreeRTOS */
#ifndef GLYPHEX_LWIP_SYS_ARCH_H
#define GLYPHEX_LWIP_SYS_ARCH_H

#include "FreeRTOS.h"
#include "semphr.h"
#include "queue.h"
#include "task.h"

typedef SemaphoreHandle_t sys_sem_t;
typedef SemaphoreHandle_t sys_mutex_t;
typedef QueueHandle_t sys_mbox_t;
typedef TaskHandle_t sys_thread_t;
typedef uint32_t sys_prot_t;

#define sys_sem_valid(s)          (*(s) != NULL)
#define sys_sem_set_invalid(s)    (*(s) = NULL)
#define sys_mutex_valid(m)        (*(m) != NULL)
#define sys_mutex_set_invalid(m)  (*(m) = NULL)
#define sys_mbox_valid(m)         (*(m) != NULL)
#define sys_mbox_set_invalid(m)   (*(m) = NULL)

#endif
