#define _GNU_SOURCE
#include "platform_internal.h"
#include "timed_video.h"

#include <assert.h>
#include <stdatomic.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    _Atomic unsigned published;
    uint64_t due[3];
} Results;

static void record(void *user, const TdcVideoLayout *layout,
                   TdcTimedPicture *picture, const uint8_t *bytes)
{
    Results *r = user;
    assert(layout->epoch == 2 && layout->delay_ms == 90);
    assert(picture->sequence >= 1 && picture->sequence <= 3);
    assert(bytes[0] == picture->sequence && bytes[layout->pw_bytes] == 42);
    assert(tdc_clock_monotonic_ns() / 1000 >= picture->due_us);
    r->due[picture->sequence - 1] = picture->due_us;
    atomic_fetch_add(&r->published, 1);
}

int main(void)
{
    TdcTimedVideo *q = NULL;
    Results r = {0};
    TdcVideoLayout layout = {
        .epoch = 1, .width = 16, .height = 16, .format = TDC_SLATE_FMT_BGRA,
        .pw_bytes = 1024, .v4l2_bytes = 384,
    };
    /* No scene delay means no queue, even when both outputs are active. */
    assert(!tdc_timed_video_begin(&q, layout, record, &r) && !q);
    layout.delay_ms = 2000;
    assert(tdc_timed_video_begin(&q, layout, record, &r));
    assert(tdc_timed_video_submit(q, (TdcTimedPicture){.sequence = 99},
                                  0, tdc_clock_monotonic_ns() / 1000));

    /* Reconfigure with a two-second timer pending. The new session must
     * deliver its last frame even when no further packets arrive. */
    layout.epoch = 2;
    layout.delay_ms = 90;
    uint64_t start = tdc_clock_monotonic_ns() / 1000;
    for (unsigned i = 0; i < 3; ++i) {
        uint8_t *dst = tdc_timed_video_begin(&q, layout, record, &r);
        assert(dst);
        memset(dst, i + 1, layout.pw_bytes);
        memset(dst + layout.pw_bytes, 42, layout.v4l2_bytes);
        uint64_t ready = start + i * 60000 + (i == 1 ? 15000 : 0);
        assert(tdc_timed_video_submit(q, (TdcTimedPicture){.sequence = i + 1},
                                      i * 60000, ready));
    }
    for (unsigned i = 0; i < 250 && atomic_load(&r.published) < 3; ++i)
        usleep(5000);
    layout.delay_ms = 0;
    assert(!tdc_timed_video_begin(&q, layout, record, &r) && !q);
    assert(atomic_load(&r.published) == 3);
    assert(r.due[0] == start + 90000);
    /* The 15 ms arrival spike is absorbed inside the configured delay. */
    assert(r.due[1] - r.due[0] < 70000 && r.due[2] - r.due[1] > 50000);
    tdc_timed_video_stop(&q);
    return 0;
}
