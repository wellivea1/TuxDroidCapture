#ifndef TDC_VIDEO_DELAY_H
#define TDC_VIDEO_DELAY_H
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Render-thread queue. Decimate rather than exceeding the memory budget at 4K. */
typedef struct {
    uint8_t *bytes;
    size_t stride, capacity;
    unsigned head, count;
    uint64_t epoch, layout, last, when[128];
    int ms;
} TdcVideoDelay;

static inline bool tdc_delay_frame(TdcVideoDelay *q, uint64_t now, uint64_t epoch, uint64_t layout,
                                   int ms, uint8_t *a, size_t na, uint8_t *b, size_t nb)
{
    if (a == b || !b)
        nb = 0;
    if (!a)
        na = 0;
    size_t size = na + nb;
    if (ms <= 0 || size != q->stride || layout != q->layout || epoch != q->epoch || ms != q->ms) {
        free(q->bytes);
        *q = (TdcVideoDelay){.epoch = epoch, .layout = layout, .ms = ms, .stride = size};
    }
    if (ms <= 0 || !size)
        return true;
    uint64_t delay = (uint64_t)ms * 1000000;
    if (!q->bytes) {
        q->capacity = (256u * 1024 * 1024) / size;
        size_t need = 4 + (unsigned)ms * 60 / 1000;
        if (q->capacity > need)
            q->capacity = need;
        if (q->capacity < 2)
            return false;
        q->bytes = malloc(size * q->capacity);
        if (!q->bytes)
            return false;
    }
    while (q->count && q->when[q->head] + delay <= now) {
        q->head = (q->head + 1) % q->capacity;
        --q->count;
    }
    /* Keep the most recent due picture in the slot immediately behind head. */
    unsigned ready = (q->head + q->capacity - 1) % q->capacity;
    bool due = q->when[ready] != 0 && q->when[ready] + delay <= now;
    if (q->count + 1 < q->capacity && now - q->last >= delay / (q->capacity - 1)) {
        unsigned tail = (q->head + q->count++) % q->capacity;
        q->when[tail] = q->last = now;
        if (na)
            memcpy(q->bytes + tail * size, a, na);
        if (nb)
            memcpy(q->bytes + tail * size + na, b, nb);
    }
    if (!due)
        return false;
    if (na)
        memcpy(a, q->bytes + ready * size, na);
    if (nb)
        memcpy(b, q->bytes + ready * size + na, nb);
    return true;
}
#endif
