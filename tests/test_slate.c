#include "slate.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

int main(void) {
    const uint32_t w = 640u, h = 360u;

    size_t bgra_sz = tdc_slate_buffer_size(w, h, TDC_SLATE_FMT_BGRA);
    size_t nv12_sz = tdc_slate_buffer_size(w, h, TDC_SLATE_FMT_NV12);
    size_t i420_sz = tdc_slate_buffer_size(w, h, TDC_SLATE_FMT_I420);
    assert(bgra_sz == (size_t)w * h * 4u);
    assert(nv12_sz == (size_t)w * h * 3u / 2u);
    assert(i420_sz == nv12_sz);

    uint8_t *bgra = malloc(bgra_sz);
    uint8_t *nv12 = malloc(nv12_sz);
    uint8_t *i420 = malloc(i420_sz);
    assert(bgra && nv12 && i420);

    assert(tdc_slate_render(TDC_SLATE_STOPPED, w, h, TDC_SLATE_FMT_BGRA, bgra, bgra_sz));
    assert(tdc_slate_render(TDC_SLATE_STOPPED, w, h, TDC_SLATE_FMT_NV12, nv12, nv12_sz));
    assert(tdc_slate_render(TDC_SLATE_RECONFIGURING, w, h, TDC_SLATE_FMT_I420, i420, i420_sz));

    /* Verify corner pixel is our dark neutral background and center has rendered text pixels. */
    assert(bgra[0] == 30u && bgra[1] == 27u && bgra[2] == 25u);
    bool saw_bright = false;
    for (size_t i = 0u; i < (size_t)w * h; i++) {
        if (nv12[i] > 120u) {
            saw_bright = true;
            break;
        }
    }
    assert(saw_bright);

    /* Reject invalid odd shape and undersized destination. */
    assert(!tdc_slate_render(TDC_SLATE_STOPPED, 641u, 360u, TDC_SLATE_FMT_BGRA, bgra, bgra_sz));
    assert(!tdc_slate_render(TDC_SLATE_STOPPED, w, h, TDC_SLATE_FMT_BGRA, bgra, bgra_sz - 1u));

    free(bgra);
    free(nv12);
    free(i420);
    printf("test_slate: PASS\n");
    return 0;
}
