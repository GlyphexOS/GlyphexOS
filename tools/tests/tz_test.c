/*
 * Host test for userspace/system/timezone.c: prints the offset of every
 * city at many instants; tz_test.sh compares them with the host's IANA
 * database (Python zoneinfo).
 */
#include <glyphex/timezone.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    long long from = argc > 1 ? atoll(argv[1]) : 1793491200LL;   /* 2026-11-01 */
    long long to = argc > 2 ? atoll(argv[2]) : 1893456000LL;     /* 2030-01-01 */
    for (int i = 0; i < tz_count(); i++) {
        const struct tz_city *c = tz_at(i);
        for (long long t = from; t < to; t += 3600 * 5 + 1234)
            printf("%s %lld %d\n", c->id, t, tz_rule_offset_min(c->rule, t, NULL));
    }
    return 0;
}
