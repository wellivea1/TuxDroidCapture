#include "platform_internal.h"

#include <assert.h>
#include <ctype.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    uint64_t t0 = tdc_clock_monotonic_ns();
    uint64_t t1 = tdc_clock_monotonic_ns();
    assert(t0 > 0u && t1 >= t0);
    assert(tdc_clock_monotonic_ms() > 0.0);

    char a[17], b[17];
    assert(tdc_random_alnum(a, 16u));
    assert(tdc_random_alnum(b, 16u));
    assert(strlen(a) == 16u && strlen(b) == 16u);
    assert(strcmp(a, b) != 0);
    for (size_t i = 0u; i < 16u; i++) {
        assert(isalnum((unsigned char)a[i]));
        assert(isalnum((unsigned char)b[i]));
    }

    tdc_secure_zero(a, sizeof(a));
    for (size_t i = 0u; i < sizeof(a); i++) {
        assert(a[i] == 0);
    }

    printf("test_platform: PASS\n");
    return 0;
}
