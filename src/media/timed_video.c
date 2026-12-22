#define _GNU_SOURCE
#include "timed_video.h"
#include "platform_internal.h"

#include <pthread.h>
#include <stdlib.h>
#include <time.h>

#define MAX_PICTURES 128u
#define MAX_BYTES (256u * 1024u * 1024u)

struct TdcTimedVideo {
    TdcVideoLayout layout;
    TdcTimedPublish publish;
    void *user;
    pthread_t thread;
    pthread_mutex_t mutex;
    pthread_cond_t wake;
    bool stop;
    uint8_t *bytes;
    size_t stride, capacity, head, count;

    /* Only the producer changes the tail and the source clock. */
    size_t tail;
    uint64_t last_due, last_enqueued;
    int64_t last_pts;
    unsigned samples;
    TdcTimedPicture pictures[MAX_PICTURES];
};

static void *publish_thread(void *user)
{
    TdcTimedVideo *q = user;
    pthread_mutex_lock(&q->mutex);
    while (!q->stop) {
        if (!q->count) {
            pthread_cond_wait(&q->wake, &q->mutex);
            continue;
        }
        TdcTimedPicture *p = &q->pictures[q->head];
        uint64_t now = tdc_clock_monotonic_ns() / 1000;
        if (now < p->due_us) {
            struct timespec until = {
                .tv_sec = (time_t)(p->due_us / 1000000),
                .tv_nsec = (long)(p->due_us % 1000000) * 1000L,
            };
            pthread_cond_timedwait(&q->wake, &q->mutex, &until);
            continue;
        }
        /* After a suspension, resume with the newest due picture. Keep the
         * slot counted until publish returns so it cannot be overwritten. */
        size_t next = (q->head + 1) % q->capacity;
        if (q->count == 1 || q->pictures[next].due_us > now) {
            pthread_mutex_unlock(&q->mutex);
            q->publish(q->user, &q->layout, p, q->bytes + q->head * q->stride);
            pthread_mutex_lock(&q->mutex);
        }
        q->head = next;
        --q->count;
    }
    pthread_mutex_unlock(&q->mutex);
    return NULL;
}

void tdc_timed_video_stop(TdcTimedVideo **queue)
{
    TdcTimedVideo *q = *queue;
    if (!q)
        return;
    pthread_mutex_lock(&q->mutex);
    q->stop = true;
    pthread_cond_signal(&q->wake);
    pthread_mutex_unlock(&q->mutex);
    pthread_join(q->thread, NULL);
    pthread_cond_destroy(&q->wake);
    pthread_mutex_destroy(&q->mutex);
    free(q->bytes);
    free(q);
    *queue = NULL;
}

static bool same_layout(TdcVideoLayout a, TdcVideoLayout b)
{
    return a.epoch == b.epoch && a.delay_ms == b.delay_ms && a.shared == b.shared
        && a.width == b.width && a.height == b.height && a.format == b.format
        && a.pw_bytes == b.pw_bytes && a.v4l2_bytes == b.v4l2_bytes;
}

uint8_t *tdc_timed_video_begin(TdcTimedVideo **queue, TdcVideoLayout layout,
                               TdcTimedPublish publish, void *user)
{
    TdcTimedVideo *q = *queue;
    if (q && same_layout(q->layout, layout))
        return q->bytes + q->tail * q->stride;
    tdc_timed_video_stop(queue);
    if (layout.delay_ms <= 0 || layout.pw_bytes > MAX_BYTES || layout.v4l2_bytes > MAX_BYTES)
        return NULL;
    size_t stride = layout.pw_bytes + (layout.shared ? 0 : layout.v4l2_bytes);
    if (!stride || MAX_BYTES / stride < 2)
        return NULL;

    q = calloc(1, sizeof(*q));
    if (!q)
        return NULL;
    q->layout = layout;
    q->publish = publish;
    q->user = user;
    q->stride = stride;
    /* Allow bursts up to 120 fps. Reserve a free slot for the next render. */
    q->capacity = 4 + (size_t)layout.delay_ms * 120 / 1000;
    if (q->capacity > MAX_PICTURES)
        q->capacity = MAX_PICTURES;
    if (q->capacity > MAX_BYTES / stride)
        q->capacity = MAX_BYTES / stride;
    q->bytes = malloc(stride * q->capacity);
    if (!q->bytes || pthread_mutex_init(&q->mutex, NULL) != 0)
        goto fail;
    pthread_condattr_t attr;
    if (pthread_condattr_init(&attr) != 0)
        goto fail_mutex;
    bool ok = pthread_condattr_setclock(&attr, CLOCK_MONOTONIC) == 0
           && pthread_cond_init(&q->wake, &attr) == 0;
    pthread_condattr_destroy(&attr);
    if (!ok)
        goto fail_mutex;
    if (pthread_create(&q->thread, NULL, publish_thread, q) != 0) {
        pthread_cond_destroy(&q->wake);
        goto fail_mutex;
    }
    *queue = q;
    return q->bytes;

fail_mutex:
    pthread_mutex_destroy(&q->mutex);
fail:
    free(q->bytes);
    free(q);
    return NULL;
}

/* Follow the source clock inside the requested scene delay. The anchor
 * tracks the pacing tick in Smooth and render completion in Minimum.
 * No incoming picture has to wait for a previous one to be delivered. */
static uint64_t deadline(TdcTimedVideo *q, int64_t pts, uint64_t ready)
{
    uint64_t delay = (uint64_t)q->layout.delay_ms * 1000;
    uint64_t due = ready + delay;
    uint64_t step = (uint64_t)pts - (uint64_t)q->last_pts;
    if (q->last_due && step > 0 && step <= 120000) {
        uint64_t expected = q->last_due + step;
        int64_t error = (int64_t)due - (int64_t)expected;
        /* Settle quickly after a cold start. Limit the correction to 1%
         * of a frame once the source is running. Reanchor on clock jumps. */
        if (llabs(error) < 120000) {
            int64_t limit = (int64_t)step / (q->samples < 12 ? 5 : 100);
            int64_t adjust = error / (q->samples < 12 ? 3 : 32);
            if (adjust > limit) adjust = limit;
            if (adjust < -limit) adjust = -limit;
            due = (uint64_t)((int64_t)expected + adjust);
            if (due < ready) due = ready;
            if (due > ready + delay + delay / 4) due = ready + delay + delay / 4;
        } else {
            q->samples = 0;
        }
    }
    q->last_pts = pts;
    q->last_due = due;
    ++q->samples;
    return due;
}

bool tdc_timed_video_submit(TdcTimedVideo *q, TdcTimedPicture picture,
                            int64_t pts_us, uint64_t ready_us)
{
    picture.due_us = deadline(q, pts_us, ready_us);
    /* Spread skips evenly when long delays at high resolution exceed the
     * memory budget. Never stall capture waiting for the output thread. */
    uint64_t spacing = (uint64_t)q->layout.delay_ms * 1000 / (q->capacity - 1);
    if (q->last_enqueued && picture.due_us < q->last_enqueued + spacing)
        return false;
    pthread_mutex_lock(&q->mutex);
    if (q->count + 1 >= q->capacity) {
        pthread_mutex_unlock(&q->mutex);
        return false;
    }
    q->pictures[q->tail] = picture;
    q->last_enqueued = picture.due_us;
    q->tail = (q->tail + 1) % q->capacity;
    if (++q->count == 1)
        pthread_cond_signal(&q->wake);
    pthread_mutex_unlock(&q->mutex);
    return true;
}
