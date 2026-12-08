/* Host-test stub of <glyphex/klog.h>. */
#ifndef GLYPHEX_KLOG_H
#define GLYPHEX_KLOG_H
#include <stdio.h>
extern int g_log_errors;
#define LOGE(...) (g_log_errors++, fprintf(stderr, "E " LOG_TAG ": " __VA_ARGS__), fputc('\n', stderr))
#define LOGW(...) (fprintf(stderr, "W " LOG_TAG ": " __VA_ARGS__), fputc('\n', stderr))
#define LOGI(...) (fprintf(stderr, "I " LOG_TAG ": " __VA_ARGS__), fputc('\n', stderr))
#define LOGD(...) ((void)0)
#include <stddef.h>
enum { KLOG_ERR = 3, KLOG_WARN = 4, KLOG_INFO = 6, KLOG_DEBUG = 7 };
static inline void klog(int l, const char *t, const char *f, ...) { (void)l; (void)t; (void)f; }
static inline void klog_sync(void) {}
static inline int klog_recent_errors(char out[][96], int max) { (void)out; (void)max; return 0; }
static inline void klog_hexdump(int l, const char *t, const char *x, const void *d, size_t n) { (void)l; (void)t; (void)x; (void)d; (void)n; }
#endif
