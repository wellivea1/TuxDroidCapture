#define _POSIX_C_SOURCE 200809L

#include "platform_internal.h"

#include <time.h>

uint64_t tdc_clock_monotonic_ns(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0u;
    }
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

double tdc_clock_monotonic_ms(void) {
    return (double)tdc_clock_monotonic_ns() / 1000000.0;
}
