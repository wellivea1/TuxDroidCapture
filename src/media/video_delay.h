#ifndef TDC_VIDEO_DELAY_H
#define TDC_VIDEO_DELAY_H
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    int64_t pts_us;
    uint64_t host_us, frame;
} TdcDelayStamp;

/* Render-thread queue. Decimate rather than exceeding the memory budget at 4K. */
typedef struct {
    uint8_t *bytes;
    size_t stride, capacity;
    unsigned head, count;
    uint64_t epoch, layout, elapsed_us, last_us, when[128], frames[128];
    TdcDelayStamp previous;
    uint64_t ready_frame;
    int ms;
} TdcVideoDelay;

static inline bool tdc_delay_frame(TdcVideoDelay *q, TdcDelayStamp stamp,
                                   uint64_t epoch, uint64_t layout, int ms,
                                   uint8_t *a, size_t na, uint8_t *b, size_t nb)
{
    if (a == b || !b)
        nb = 0;
    if (!a)
        na = 0;
    size_t size = na + nb;
    if (size != q->stride || layout != q->layout || epoch != q->epoch || ms != q->ms) {
        free(q->bytes);
        *q = (TdcVideoDelay){.epoch = epoch, .layout = layout, .ms = ms, .stride = size};
    }
    q->ready_frame = stamp.frame;
    if (ms <= 0 || !size)
        return true;
    q->ready_frame = 0;
    uint64_t delay = (uint64_t)ms * 1000;
    if (!q->bytes) {
        q->capacity = (256u * 1024 * 1024) / size;
        size_t need = 4 + (unsigned)ms * 60 / 1000;
        if (q->capacity > need)
            q->capacity = need;
        if (q->capacity > 128)
            q->capacity = 128;
        if (q->capacity < 2)
            return false;
        q->bytes = malloc(size * q->capacity);
        if (!q->bytes)
            return false;
    }

    /* Select pictures on the source timeline. A wakeup just before/after
     * a deadline must not alternate between N and N+1 pictures of delay.
     * Use host progress only for sources without advancing timestamps. */
    if (q->previous.frame) {
        if (stamp.pts_us < q->previous.pts_us) {
            q->head = q->count = 0;
            q->elapsed_us = q->last_us = 0;
            memset(q->frames, 0, sizeof(q->frames));
        } else if (stamp.pts_us > q->previous.pts_us) {
            q->elapsed_us += (uint64_t)stamp.pts_us - (uint64_t)q->previous.pts_us;
        } else if (stamp.host_us > q->previous.host_us) {
            q->elapsed_us += stamp.host_us - q->previous.host_us;
        }
    }
    q->previous = stamp;
    uint64_t now = q->elapsed_us;
    /* Allow 100 us for rounding of the source frame period. */
    while (q->count && now - q->when[q->head] + 100 >= delay) {
        q->head = (q->head + 1) % q->capacity;
        --q->count;
    }
    /* Keep the most recent due picture in the slot immediately behind head. */
    unsigned ready = (q->head + q->capacity - 1) % q->capacity;
    if (q->count + 1 < q->capacity
        && (!q->count || now - q->last_us >= delay / (q->capacity - 1))) {
        unsigned tail = (q->head + q->count++) % q->capacity;
        q->when[tail] = q->last_us = now;
        q->frames[tail] = stamp.frame;
        if (na)
            memcpy(q->bytes + tail * size, a, na);
        if (nb)
            memcpy(q->bytes + tail * size + na, b, nb);
    }
    q->ready_frame = q->frames[ready];
    if (!q->ready_frame)
        return false;
    if (na)
        memcpy(a, q->bytes + ready * size, na);
    if (nb)
        memcpy(b, q->bytes + ready * size + na, nb);
    return true;
}
#endif
