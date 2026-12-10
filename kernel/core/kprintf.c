/*
 * GlyphexOS - allocation-free printf for the kernel.
 */
#include <glyphex/kprintf.h>
#include <stdint.h>
#include <stdbool.h>

struct out {
    char  *buf;
    size_t size;
    size_t pos;
};

static void put(struct out *o, char c)
{
    if (o->pos + 1 < o->size)
        o->buf[o->pos] = c;
    o->pos++;
}

static void put_num(struct out *o, unsigned long long v, unsigned base, bool upper,
                    bool neg, char sign_char, int width, bool left, bool zero)
{
    char tmp[24];
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    int n = 0;

    do {
        tmp[n++] = digits[v % base];
        v /= base;
    } while (v);

    char sign = neg ? '-' : sign_char;
    int len = n + (sign ? 1 : 0);
    int pad = width > len ? width - len : 0;

    if (!left && !zero)
        while (pad-- > 0) put(o, ' ');
    if (sign)
        put(o, sign);
    if (!left && zero)
        while (pad-- > 0) put(o, '0');
    while (n > 0)
        put(o, tmp[--n]);
    if (left)
        while (pad-- > 0) put(o, ' ');
}

int kvsnprintf(char *buf, size_t size, const char *fmt, va_list ap)
{
    struct out o = { buf, size, 0 };

    for (const char *p = fmt; *p; p++) {
        if (*p != '%') {
            put(&o, *p);
            continue;
        }
        p++;
        bool left = false, zero = false;
        char sign_char = 0;
        for (;; p++) {
            if (*p == '-') left = true;
            else if (*p == '0') zero = true;
            else if (*p == '+') sign_char = '+';
            else if (*p == ' ') { if (!sign_char) sign_char = ' '; }
            else break;
        }
        int width = 0;
        if (*p == '*') {
            width = va_arg(ap, int);
            if (width < 0) { left = true; width = -width; }
            p++;
        } else {
            while (*p >= '0' && *p <= '9') width = width * 10 + (*p++ - '0');
        }
        int prec = -1;
        if (*p == '.') {
            p++;
            prec = 0;
            if (*p == '*') { prec = va_arg(ap, int); p++; }
            else while (*p >= '0' && *p <= '9') prec = prec * 10 + (*p++ - '0');
        }
        int lng = 0;   /* -2 hh, -1 h, 0 int, 1 long, 2 long long, 3 size_t, 4 intmax */
        if (*p == 'h') { lng = -1; p++; if (*p == 'h') { lng = -2; p++; } }
        else if (*p == 'l') { lng = 1; p++; if (*p == 'l') { lng = 2; p++; } }
        else if (*p == 'z') { lng = 3; p++; }
        else if (*p == 'j') { lng = 4; p++; }

        char c = *p;
        if (!c) break;
        switch (c) {
        case 'd': case 'i': {
            long long v;
            if (lng == 2 || lng == 4) v = va_arg(ap, long long);
            else if (lng == 1) v = va_arg(ap, long);
            else if (lng == 3) v = (long long)va_arg(ap, size_t);
            else v = va_arg(ap, int);
            if (lng == -1) v = (short)v;
            if (lng == -2) v = (signed char)v;
            bool neg = v < 0;
            unsigned long long u = neg ? (unsigned long long)(-(v + 1)) + 1 : (unsigned long long)v;
            put_num(&o, u, 10, false, neg, sign_char, width, left, zero);
            break;
        }
        case 'u': case 'x': case 'X': case 'o': {
            unsigned long long v;
            if (lng == 2 || lng == 4) v = va_arg(ap, unsigned long long);
            else if (lng == 1) v = va_arg(ap, unsigned long);
            else if (lng == 3) v = va_arg(ap, size_t);
            else v = va_arg(ap, unsigned int);
            if (lng == -1) v = (unsigned short)v;
            if (lng == -2) v = (unsigned char)v;
            unsigned base = (c == 'u') ? 10 : (c == 'o') ? 8 : 16;
            put_num(&o, v, base, c == 'X', false, 0, width, left, zero);
            break;
        }
        case 'p': {
            uintptr_t v = (uintptr_t)va_arg(ap, void *);
            put(&o, '0'); put(&o, 'x');
            put_num(&o, v, 16, false, false, 0, 8, false, true);
            break;
        }
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            int len = 0;
            while (s[len] && (prec < 0 || len < prec)) len++;
            int pad = width > len ? width - len : 0;
            if (!left) while (pad-- > 0) put(&o, ' ');
            for (int i = 0; i < len; i++) put(&o, s[i]);
            if (left) while (pad-- > 0) put(&o, ' ');
            break;
        }
        case 'c': {
            char ch = (char)va_arg(ap, int);
            int pad = width > 1 ? width - 1 : 0;
            if (!left) while (pad-- > 0) put(&o, ' ');
            put(&o, ch);
            if (left) while (pad-- > 0) put(&o, ' ');
            break;
        }
        case 'f': case 'F': case 'g': case 'e': {
            /* Fixed-point only (g/e print like f): enough for log lines.
             * Before 0.5.1 these fell into "default" without consuming the
             * argument, so every later value in the line was wrong. */
            double v = va_arg(ap, double);
            if (prec < 0) prec = 6;
            if (prec > 9) prec = 9;
            if (v != v) { put(&o, 'n'); put(&o, 'a'); put(&o, 'n'); break; }
            bool neg = v < 0;
            if (neg) v = -v;
            if (v > 1.8e19) { if (neg) put(&o, '-'); put(&o, 'i'); put(&o, 'n'); put(&o, 'f'); break; }
            unsigned long long scale = 1;
            for (int i = 0; i < prec; i++) scale *= 10;
            double r = v * (double)scale + 0.5;
            unsigned long long whole, frac;
            if (r < 1.8e19) {
                unsigned long long all = (unsigned long long)r;
                whole = all / scale;
                frac = all % scale;
            } else {
                whole = (unsigned long long)v;
                frac = 0;
            }
            int fw = width - (prec ? prec + 1 : 0);
            put_num(&o, whole, 10, false, neg, sign_char, fw > 0 ? fw : 0, left && !prec, zero);
            if (prec) {
                put(&o, '.');
                char t[10];
                for (int i = prec - 1; i >= 0; i--) { t[i] = (char)('0' + frac % 10); frac /= 10; }
                for (int i = 0; i < prec; i++) put(&o, t[i]);
            }
            break;
        }
        case '%':
            put(&o, '%');
            break;
        default:
            put(&o, '%');
            put(&o, c);
            break;
        }
    }
    if (o.size)
        o.buf[o.pos < o.size ? o.pos : o.size - 1] = '\0';
    return (int)o.pos;
}

int ksnprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = kvsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return n;
}
