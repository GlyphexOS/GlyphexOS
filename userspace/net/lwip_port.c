/*
 * GlyphexOS - lwIP port: sys_arch on FreeRTOS, diagnostics into the kernel
 * log, random numbers. (third_party/lwip is unmodified.)
 */
#define LOG_TAG "net"
#include "lwip/opt.h"
#include "lwip/sys.h"
#include "lwip/err.h"
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/time.h>
#include <glyphex/arch.h>
#include <glyphex/soc.h>
#include <glyphex/panic.h>
#include <glyphex/kernel.h>

#include <stdarg.h>
#include <string.h>

void gx_lwip_diag(const char *fmt, ...)
{
    char b[160];
    va_list ap;
    va_start(ap, fmt);
    int n = kvsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    while (n > 0 && (b[n - 1] == '\n' || b[n - 1] == '\r')) b[--n] = 0;
    LOGD("lwip: %s", b);
}

void gx_lwip_assert(const char *msg, int line, const char *file)
{
    kernel_assert_failed(file, line, msg);
}

unsigned int gx_net_random(void)
{
    static uint32_t x;
    if (!x) {
        const struct soc_info *si = soc_info();
        x = (uint32_t)uptime_us() ^ si->uid[0] ^ (si->uid[1] << 7) ^ 0x9e3779b9u;
    }
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;      /* xorshift32 */
    x ^= (uint32_t)uptime_us();
    return x;
}

/* ------------------------------------------------------------ sys_arch */

void sys_init(void) {}
u32_t sys_now(void) { return uptime_ms(); }
u32_t sys_jiffies(void) { return uptime_ms(); }

sys_prot_t sys_arch_protect(void) { return irq_save(); }
void sys_arch_unprotect(sys_prot_t p) { irq_restore(p); }

err_t sys_sem_new(sys_sem_t *sem, u8_t count)
{
    *sem = xSemaphoreCreateCounting(0xffff, count);
    return *sem ? ERR_OK : ERR_MEM;
}
void sys_sem_free(sys_sem_t *sem) { vSemaphoreDelete(*sem); *sem = NULL; }
void sys_sem_signal(sys_sem_t *sem) { xSemaphoreGive(*sem); }
u32_t sys_arch_sem_wait(sys_sem_t *sem, u32_t timeout)
{
    uint32_t t0 = uptime_ms();
    if (xSemaphoreTake(*sem, timeout ? pdMS_TO_TICKS(timeout) : portMAX_DELAY) != pdTRUE) return SYS_ARCH_TIMEOUT;
    return uptime_ms() - t0;
}

err_t sys_mutex_new(sys_mutex_t *m)
{
    *m = xSemaphoreCreateRecursiveMutex();
    return *m ? ERR_OK : ERR_MEM;
}
void sys_mutex_free(sys_mutex_t *m) { vSemaphoreDelete(*m); *m = NULL; }
void sys_mutex_lock(sys_mutex_t *m) { xSemaphoreTakeRecursive(*m, portMAX_DELAY); }
void sys_mutex_unlock(sys_mutex_t *m) { xSemaphoreGiveRecursive(*m); }

err_t sys_mbox_new(sys_mbox_t *mb, int size)
{
    *mb = xQueueCreate(size > 0 ? (UBaseType_t)size : 16, sizeof(void *));
    return *mb ? ERR_OK : ERR_MEM;
}
void sys_mbox_free(sys_mbox_t *mb) { vQueueDelete(*mb); *mb = NULL; }
void sys_mbox_post(sys_mbox_t *mb, void *msg) { xQueueSend(*mb, &msg, portMAX_DELAY); }
err_t sys_mbox_trypost(sys_mbox_t *mb, void *msg) { return xQueueSend(*mb, &msg, 0) == pdTRUE ? ERR_OK : ERR_MEM; }
err_t sys_mbox_trypost_fromisr(sys_mbox_t *mb, void *msg)
{
    BaseType_t woken = pdFALSE;
    BaseType_t r = xQueueSendFromISR(*mb, &msg, &woken);
    portYIELD_FROM_ISR(woken);
    return r == pdTRUE ? ERR_OK : ERR_MEM;
}
u32_t sys_arch_mbox_fetch(sys_mbox_t *mb, void **msg, u32_t timeout)
{
    void *dummy;
    uint32_t t0 = uptime_ms();
    if (xQueueReceive(*mb, msg ? msg : &dummy, timeout ? pdMS_TO_TICKS(timeout) : portMAX_DELAY) != pdTRUE)
        return SYS_ARCH_TIMEOUT;
    return uptime_ms() - t0;
}
u32_t sys_arch_mbox_tryfetch(sys_mbox_t *mb, void **msg)
{
    void *dummy;
    return xQueueReceive(*mb, msg ? msg : &dummy, 0) == pdTRUE ? 0 : SYS_MBOX_EMPTY;
}

sys_thread_t sys_thread_new(const char *name, lwip_thread_fn fn, void *arg, int stacksize, int prio)
{
    TaskHandle_t t = NULL;
    if (xTaskCreate(fn, name, (configSTACK_DEPTH_TYPE)(stacksize > 0 ? stacksize : 2048), arg,
                    tskIDLE_PRIORITY + (UBaseType_t)prio, &t) != pdPASS)
        LOGE("cannot start the %s task", name);
    return t;
}
