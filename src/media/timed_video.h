#ifndef TDC_TIMED_VIDEO_H
#define TDC_TIMED_VIDEO_H

#include "slate.h"
#include "timing_csv.h"
#include <stddef.h>

/* Only an explicit scene video delay uses this queue. A single renderer
 * writes into the free tail while a single publisher owns the oldest slot. */
typedef struct TdcTimedVideo TdcTimedVideo;

typedef struct {
    uint64_t epoch;
    int delay_ms;
    uint32_t width, height;
    TdcSlateFormat format;
    size_t pw_bytes, v4l2_bytes;
    bool shared; /* Same NV12 picture for both consumers */
} TdcVideoLayout;

typedef struct {
    uint64_t sequence, due_us;
    bool has_v4l2;
    TdcCaptureTimingRow timing;
} TdcTimedPicture;

typedef void (*TdcTimedPublish)(void *user, const TdcVideoLayout *layout,
                                TdcTimedPicture *picture, const uint8_t *bytes);

/* Reconfiguration discards pending pictures and joins the old publisher
 * before the renderer can return to using the output slots directly. */
uint8_t *tdc_timed_video_begin(TdcTimedVideo **queue, TdcVideoLayout layout,
                               TdcTimedPublish publish, void *user);
bool tdc_timed_video_submit(TdcTimedVideo *queue, TdcTimedPicture picture,
                            int64_t pts_us, uint64_t ready_us);
void tdc_timed_video_stop(TdcTimedVideo **queue);

#endif
