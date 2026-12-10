/*
 * GlyphexOS: pthread stand-in for QuickJS (third_party/quickjs, unmodified).
 * A JS runtime lives in one task (the browser's engine task), so the class-id
 * and Atomics locks need no real locking; Atomics.wait is not supported
 * (there are no shared-memory workers).
 */
#ifndef GX_QJS_PTHREAD_H
#define GX_QJS_PTHREAD_H
#include <errno.h>
#include <time.h>
typedef int gx_pthread_mutex_t;
typedef int gx_pthread_cond_t;
typedef int gx_pthread_condattr_t;
#define pthread_mutex_t gx_pthread_mutex_t
#define pthread_cond_t gx_pthread_cond_t
#define pthread_condattr_t gx_pthread_condattr_t
#undef PTHREAD_MUTEX_INITIALIZER
#define PTHREAD_MUTEX_INITIALIZER 0
static inline int gx_pt_ok(void *p) { (void)p; return 0; }
#define pthread_mutex_lock(m) gx_pt_ok(m)
#define pthread_mutex_unlock(m) gx_pt_ok(m)
#define pthread_cond_init(c, a) ((void)(a), gx_pt_ok(c))
#define pthread_cond_destroy(c) gx_pt_ok(c)
#define pthread_cond_signal(c) gx_pt_ok(c)
#define pthread_cond_wait(c, m) ((void)(m), gx_pt_ok(c))
#define pthread_cond_timedwait(c, m, t) ((void)(m), (void)(t), ETIMEDOUT)
#define pthread_condattr_init(a) gx_pt_ok(a)
#define pthread_condattr_setclock(a, c) ((void)(c), gx_pt_ok(a))
#define pthread_condattr_destroy(a) gx_pt_ok(a)
/* Atomics.wait's timeout path (never reached: no shared memory) */
#include <sys/time.h>
static inline int gx_clock_gettime(int clk, struct timespec *ts)
{
    struct timeval tv;
    (void)clk;
    gettimeofday(&tv, 0);
    ts->tv_sec = tv.tv_sec;
    ts->tv_nsec = tv.tv_usec * 1000;
    return 0;
}
#define clock_gettime gx_clock_gettime
#ifndef CLOCK_REALTIME
#define CLOCK_REALTIME 0
#endif
#endif
