#define _GNU_SOURCE

#include "session.h"
#include "video_delay.h"
#include "timed_video.h"
#include "audio_pipe.h"
#include "av_clock.h"
#include "cpu_renderer.h"
#include "decoder.h"
#include "export_stream.h"
#include "platform_internal.h"
#include "process.h"
#include "scrcpy_argv.h"
#include "slate.h"
#include "timing_csv.h"
#include "vk_renderer.h"

#include <errno.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define TDC_DECODED_QUEUE_CAP 12u
#define TDC_BALANCED_QUEUE_CAP 3u
_Static_assert(TDC_DECODED_QUEUE_CAP > TDC_PACING_MAX_FRAMES + 1u,
               "a full playout delay must not drop frames");
#define TDC_REPORT_INTERVAL_US UINT64_C(50000)

typedef struct TdcDecodedSlot {
    uint8_t           *data;
    size_t             cap;
    size_t             size;
    void              *hw_frame; /* Owned ref via tdc_hw_frame_ref(), or NULL for CPU */
    uint32_t           width;
    uint32_t           height;
    TdcDiagVideoFormat format;
    int64_t            pts_us;
    uint64_t           arrival_us;
    uint64_t           decoded_us;
    TdcGeneration      video_epoch;
    bool               keyframe;
    uint64_t           serial;
} TdcDecodedSlot;

struct TdcMediaSession {
    TdcLaunchPlan       plan;
    TdcMediaSessionDeps deps;

    int                 export_fd;
    bool                has_child;
    TdcProcess          child;

    pthread_t           thread;
    bool                thread_started;
    volatile int        cancel_flag;

    /* Live mutable settings snapshot (shared with UI/main thread) */
    pthread_mutex_t     live_mu;
    TdcComposition      composition;
    bool                preview_active;
    TdcGeneration       preview_vis_gen;
    TdcSize             preview_canvas;
    TdcTimingCsv       *timing;

    /* Shared A/V clock protected by clk_mu */
    pthread_mutex_t     clk_mu;
    TdcAvClock          av_clk;

    /* Mode-aware decoded frame ring: reader/decoder -> render/pacing thread.
     *  - MINIMUM pacing: latest only, or one pair within scene delay.
     *  - BALANCED pacing: up to TDC_BALANCED_QUEUE_CAP, so a stall cannot build up delay.
     *  - SMOOTH pacing:  FIFO up to TDC_DECODED_QUEUE_CAP (absorbs Wi-Fi DTIM bursts). */
    pthread_mutex_t     frame_mu;
    pthread_cond_t      frame_cond;
    pthread_cond_t      stop_cond;  /* Ends a pacing wait. Not signaled per frame */
    TdcDecodedSlot      queue[TDC_DECODED_QUEUE_CAP];
    uint32_t            q_head;
    uint32_t            q_count;
    uint64_t            decoded_serial;
    bool                render_stop;

    _Atomic uint64_t    video_epoch;
    uint64_t            video_seq;
    uint64_t            last_publish_us;
    _Atomic uint64_t    dropped_frames;
    uint64_t            late_frames;
    TdcGeneration       reported_epoch;
    uint64_t            reported_us;
    int64_t             traced_pts_us;
    pthread_mutex_t     publish_mu;
    bool                video_revoked;
    bool                v4l2_streaming_reported;
    _Atomic uint64_t    event_seq;

    /* Single-owner Vulkan GPU renderer + scratch buffers (owned exclusively by render thread) */
    TdcVkRenderer      *vk_renderer;
    TdcDiagRenderPath   render_path;
    char                shader_dir_copy[TDC_PATH_MAX];
    uint8_t            *out_bgra;
    size_t              out_bgra_cap;
    uint8_t            *out_nv12;
    size_t              out_nv12_cap;
    uint8_t            *fallback_nv12;
    size_t              fallback_nv12_cap;
    TdcDecodedSlot      work_slot;
    TdcVideoDelay       delay; /* synchronous allocation/thread fallback */
    TdcTimedVideo      *timed;
};

static void session_emit(TdcMediaSession *s,
                         TdcEventKind kind,
                         TdcEventOrigin origin,
                         TdcError err,
                         const TdcEventData *data)
{
    if (s == NULL || s->deps.on_event == NULL) {
        return;
    }
    TdcEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = kind;
    ev.origin = origin;
    if (s->deps.session_token.kind == TDC_OP_SESSION
        && s->deps.session_token.operation_rev != TDC_REVISION_NONE) {
        ev.token = s->deps.session_token;
    } else {
        ev.token.kind = TDC_OP_SESSION;
        ev.token.operation_rev = s->plan.token.session_gen;
        ev.token.deps.session = s->plan.token;
    }
    ev.sequence = atomic_fetch_add_explicit(&s->event_seq, 1u, memory_order_relaxed) + 1u;
    ev.observed_at_us = tdc_clock_monotonic_ns() / 1000ULL;
    ev.error = err;
    if (data != NULL) {
        ev.data = *data;
    }
    s->deps.on_event(&ev, s->deps.event_user_data);
}

static void free_preview_pixels(TdcPreviewFrame *frame, void *user_data)
{
    (void)frame;
    free(user_data);
}

static void release_preview_dmabuf(TdcPreviewFrame *frame, void *user_data)
{
    (void)frame;
    tdc_vk_dmabuf_preview_release(user_data);
}

static void clear_decoded_slot(TdcDecodedSlot *slot)
{
    if (slot->hw_frame != NULL) {
        tdc_hw_frame_unref(slot->hw_frame);
        slot->hw_frame = NULL;
    }
    slot->size = 0u;
    slot->serial = 0u;
}

typedef struct DecodeCtx {
    TdcMediaSession *s;
    uint64_t         packet_arrival_us;
} DecodeCtx;

/* Runs on reader/decoder thread: deposits decoded frame into the bounded ring
 * so the socket reader NEVER stalls on Vulkan, PipeWire, or pacing.
 *  - MINIMUM pacing: latest only, except a burst pair with explicit delay.
 *  - BALANCED pacing: a few frames, then drop-oldest.
 *  - SMOOTH pacing:  FIFO depth up to TDC_DECODED_QUEUE_CAP (absorbs Wi-Fi DTIM bursts). */
static void on_session_decoded_frame(const TdcDecodedFrame *frame, void *userdata)
{
    DecodeCtx *dctx = (DecodeCtx *)userdata;
    TdcMediaSession *s = dctx->s;
    if (s->cancel_flag != 0 || frame == NULL
        || (frame->hw_frame == NULL && (frame->data == NULL || frame->size == 0u))) {
        return;
    }

    TdcPacing pacing = s->plan.start_options.pacing;
    uint32_t max_q = pacing == TDC_PACING_MINIMUM ? 1u
                   : pacing == TDC_PACING_BALANCED ? TDC_BALANCED_QUEUE_CAP
                   : TDC_DECODED_QUEUE_CAP;
    TdcGeneration ep = atomic_load_explicit(&s->video_epoch, memory_order_acquire);

    pthread_mutex_lock(&s->frame_mu);
    if (max_q == 1 && s->q_count && s->deps.outputs) {
        /* Three USB packets can arrive while the GPU is still rendering
         * the first. Preserve the middle picture only if the last pair
         * arrived within half a source period and the scene already delays
         * video by at least one period. Never wait to assemble a pair. */
        unsigned last = (s->q_head + s->q_count - 1) % TDC_DECODED_QUEUE_CAP;
        const TdcDecodedSlot *prev = &s->queue[last];
        int offset = atomic_load(&s->deps.outputs->mic.mix.offset);
        uint64_t dt = (uint64_t)frame->pts_us - (uint64_t)prev->pts_us;
        if (offset < 0 && prev->video_epoch == ep && dt >= 4000 && dt <= 120000
            && dt <= (uint64_t)(-offset) * 1000
            && dctx->packet_arrival_us - prev->arrival_us < dt / 2)
            max_q = 2;
    }
    while (s->q_count >= max_q) {
        /* Drop oldest unread frame to stay within latency budget. */
        clear_decoded_slot(&s->queue[s->q_head]);
        s->q_head = (s->q_head + 1u) % TDC_DECODED_QUEUE_CAP;
        s->q_count--;
        s->dropped_frames++;
    }
    uint32_t tail = (s->q_head + s->q_count) % TDC_DECODED_QUEUE_CAP;
    TdcDecodedSlot *slot = &s->queue[tail];
    if (slot->hw_frame != NULL) {
        tdc_hw_frame_unref(slot->hw_frame);
        slot->hw_frame = NULL;
    }

    if (frame->hw_frame != NULL) {
        slot->hw_frame = tdc_hw_frame_ref(frame->hw_frame);
        slot->size = 0u;
    } else {
        if (slot->cap < frame->size) {
            uint8_t *nb = (uint8_t *)realloc(slot->data, frame->size);
            if (nb == NULL) {
                pthread_mutex_unlock(&s->frame_mu);
                return;
            }
            slot->data = nb;
            slot->cap = frame->size;
        }
        memcpy(slot->data, frame->data, frame->size);
        slot->size = frame->size;
    }

    slot->width = frame->width;
    slot->height = frame->height;
    slot->format = frame->format;
    slot->pts_us = frame->pts_us;
    slot->arrival_us = dctx->packet_arrival_us;
    slot->decoded_us = tdc_clock_monotonic_ns() / 1000ULL;
    slot->video_epoch = ep;
    slot->keyframe = frame->keyframe;
    s->decoded_serial++;
    slot->serial = s->decoded_serial;
    s->q_count++;
    pthread_cond_signal(&s->frame_cond);
    pthread_mutex_unlock(&s->frame_mu);
}

static void nv12_to_i420(const uint8_t *nv12,
                         uint8_t *i420,
                         uint32_t width,
                         uint32_t height)
{
    size_t y_bytes = (size_t)width * (size_t)height;
    size_t uv_pairs = ((size_t)width / 2u) * ((size_t)height / 2u);
    memcpy(i420, nv12, y_bytes);
    const uint8_t *uv = nv12 + y_bytes;
    uint8_t *dst_u = i420 + y_bytes;
    uint8_t *dst_v = dst_u + uv_pairs;
    for (size_t i = 0u; i < uv_pairs; ++i) {
        dst_u[i] = uv[2u * i];
        dst_v[i] = uv[2u * i + 1u];
    }
}

static void emit_v4l2_report(TdcMediaSession *s)
{
    if (s == NULL || s->deps.on_event == NULL || s->deps.v4l2_sink == NULL) {
        return;
    }
    TdcEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = TDC_EVENT_V4L2_CHANGED;
    ev.origin = TDC_ORIGIN_V4L2;
    ev.token.kind = TDC_OP_V4L2;
    ev.token.operation_rev = UINT64_C(1);
    ev.sequence = atomic_fetch_add_explicit(&s->event_seq, 1u, memory_order_relaxed) + 1u;
    ev.observed_at_us = tdc_clock_monotonic_ns() / 1000ULL;
    tdc_v4l2_sink_report(s->deps.v4l2_sink, &ev.data.v4l2);
    ev.error = ev.data.v4l2.error;
    s->deps.on_event(&ev, s->deps.event_user_data);
}

/* When this frame may be published. */
static uint64_t paced_target(const TdcMediaSession *s,
                             uint64_t target_us,
                             double frame_dt_us,
                             uint32_t queued_behind)
{
    /* After a stall longer than the playout delay, space queued frames apart.
     * Recover faster when at least three more pictures are already waiting.
     * Balanced only keeps them from landing on the same display refresh. */
    if (s->last_publish_us != 0u && queued_behind > 0u) {
        double step = s->plan.start_options.pacing == TDC_PACING_BALANCED ? 0.5
                    : queued_behind >= 3u ? 0.78 : 0.88;
        uint64_t min_step = (uint64_t)(frame_dt_us * step);
        uint64_t max_step = (uint64_t)(frame_dt_us * 1.15);
        if (target_us < s->last_publish_us + min_step) {
            return s->last_publish_us + min_step;
        }
        if (queued_behind >= 9u && target_us > s->last_publish_us + max_step) {
            return s->last_publish_us + max_step;
        }
    }
    return target_us;
}

static void wait_until(TdcMediaSession *s, uint64_t pace_us, double frame_dt_us)
{
    if (s->plan.start_options.pacing == TDC_PACING_MINIMUM || s->cancel_flag != 0) {
        return;
    }
    uint64_t now_us = tdc_clock_monotonic_ns() / 1000ULL;
    if (pace_us > now_us + 100ULL) {
        uint64_t max_wait = (uint64_t)fmax(frame_dt_us * 1.5, 50000.0);
        uint64_t capped_us = (pace_us > now_us + max_wait) ? (now_us + max_wait) : pace_us;
        struct timespec abs_ts;
        abs_ts.tv_sec = (time_t)(capped_us / 1000000ULL);
        abs_ts.tv_nsec = (long)((capped_us % 1000000ULL) * 1000ULL);

        pthread_mutex_lock(&s->frame_mu);
        while (!s->render_stop && s->cancel_flag == 0) {
            int rc = pthread_cond_timedwait(&s->stop_cond, &s->frame_mu, &abs_ts);
            if (rc == ETIMEDOUT) {
                break;
            }
        }
        pthread_mutex_unlock(&s->frame_mu);
    }
}

/* The controller only needs to know that frames keep coming. Reporting every
 * one of them woke the UI thread 60 times a second for nothing. */
static void report_video_frame(TdcMediaSession *s, const TdcDecodedSlot *slot,
                               uint64_t ready_us)
{
    if (!slot->keyframe && slot->video_epoch == s->reported_epoch
        && ready_us < s->reported_us + TDC_REPORT_INTERVAL_US) {
        return;
    }
    s->reported_epoch = slot->video_epoch;
    s->reported_us = ready_us;

    TdcEventData ed;
    memset(&ed, 0, sizeof(ed));
    ed.video_frame.video_epoch = slot->video_epoch;
    ed.video_frame.frame_sequence = s->video_seq;
    ed.video_frame.source_pts_us = slot->pts_us;
    ed.video_frame.received_at_us = slot->arrival_us;
    ed.video_frame.ready_at_us = ready_us;
    ed.video_frame.source_size.width = slot->width;
    ed.video_frame.source_size.height = slot->height;
    ed.video_frame.keyframe = slot->keyframe;
    session_emit(s, TDC_EVENT_VIDEO_FRAME_READY, TDC_ORIGIN_VIDEO_PIPELINE, TDC_OK, &ed);
}

/* Final schedule for a frame whose picture is finished. */
static uint64_t schedule_finished(TdcMediaSession *s, const TdcDecodedSlot *slot,
                                  uint64_t started_us, uint64_t finished_us,
                                  uint32_t queued_behind, double *frame_dt_us)
{
    pthread_mutex_lock(&s->clk_mu);
    uint64_t target_us = tdc_av_clock_frame_ready(&s->av_clk, slot->pts_us,
                                                  slot->decoded_us,
                                                  finished_us - started_us);
    double deadline_us = (double)slot->pts_us + s->av_clk.offset_us
                         + s->av_clk.target_playout_delay_us;
    *frame_dt_us = s->av_clk.frame_interval_us;
    pthread_mutex_unlock(&s->clk_mu);
    if (s->plan.start_options.pacing == TDC_PACING_MINIMUM) {
        return finished_us;
    }
    if ((double)finished_us > deadline_us + 1000.0) {
        s->late_frames++;
    }
    return paced_target(s, target_us, *frame_dt_us, queued_behind);
}

/* Serialize just the sink handoff with synchronous session invalidation.
 * Neither rendering nor a timer wait holds this lock. */
void tdc_media_session_revoke_video(TdcMediaSession *s)
{
    if (!s)
        return;
    pthread_mutex_lock(&s->publish_mu);
    s->video_revoked = true;
    pthread_mutex_unlock(&s->publish_mu);
}

static bool begin_publish(TdcMediaSession *s, TdcGeneration epoch)
{
    pthread_mutex_lock(&s->publish_mu);
    if (s->video_revoked || atomic_load(&s->video_epoch) != epoch) {
        pthread_mutex_unlock(&s->publish_mu);
        return false;
    }
    return true;
}

/* A scene delay has its own clock. This thread is the only writer to
 * either sink while active, and is joined before direct rendering resumes. */
static void publish_delayed(void *user, const TdcVideoLayout *layout,
                            TdcTimedPicture *picture, const uint8_t *bytes)
{
    TdcMediaSession *s = user;
    TdcOutputManager *outputs = s->deps.outputs;
    pthread_mutex_lock(&s->frame_mu);
    bool stopped = s->render_stop;
    pthread_mutex_unlock(&s->frame_mu);
    if (stopped || atomic_load(&outputs->mic.mix.offset) != -layout->delay_ms
        || !begin_publish(s, layout->epoch))
        return;

    bool sent = false, report = false;
    if (layout->pw_bytes && tdc_outputs_camera_streaming(outputs)) {
        uint32_t w, h;
        TdcSlateFormat fmt;
        if (tdc_outputs_get_camera_format(outputs, &w, &h, &fmt, NULL, NULL)
            && w == layout->width && h == layout->height && fmt == layout->format) {
            tdc_outputs_set_video_gate(outputs, s->plan.token.session_gen,
                                       layout->epoch, TDC_VIDEO_CONTENT_LIVE_FRAME);
            sent = tdc_outputs_publish_video_frame(outputs, bytes, layout->pw_bytes,
                                                   w, h, fmt, s->plan.token.session_gen,
                                                   layout->epoch, picture->sequence);
        }
    }
    if (picture->has_v4l2) {
        const uint8_t *nv12 = bytes + (layout->shared ? 0 : layout->pw_bytes);
        if (tdc_v4l2_sink_write_frame_ts(s->deps.v4l2_sink, nv12, layout->v4l2_bytes,
                                         TDC_SLATE_FMT_NV12, tdc_clock_monotonic_ns()) == TDC_OK) {
            sent = true;
            if (!s->v4l2_streaming_reported) {
                s->v4l2_streaming_reported = true;
                report = true;
            }
        }
    }
    pthread_mutex_unlock(&s->publish_mu);
    if (report)
        emit_v4l2_report(s);
    if (picture->timing.frame) {
        if (sent) {
            picture->timing.output_frame = picture->sequence;
            picture->timing.output_ms = (double)tdc_clock_monotonic_ns() / 1000000.0;
        }
        pthread_mutex_lock(&s->live_mu);
        if (s->timing)
            (void)tdc_timing_csv_write_capture(s->timing, &picture->timing);
        pthread_mutex_unlock(&s->live_mu);
    }
}

static void trace_frame(TdcMediaSession *s, const TdcDecodedSlot *slot,
                        uint64_t rendered_us, uint64_t target_us,
                        uint64_t published_us, uint32_t queued,
                        uint64_t started_us, uint64_t output_frame, uint64_t output_us,
                        TdcTimedPicture *pending)
{
    pthread_mutex_lock(&s->live_mu);
    if (s->timing != NULL) {
        TdcCaptureTimingRow row = {
            .session = s->plan.token.session_gen,
            .frame = s->video_seq,
            .packet_ms = (double)slot->arrival_us / 1000.0,
            .decode_start_ms = (double)slot->arrival_us / 1000.0,
            .decode_end_ms = (double)slot->decoded_us / 1000.0,
            .convert_end_ms = (double)rendered_us / 1000.0,
            .publish_ms = (double)published_us / 1000.0,
            .source_gap_ms = (s->traced_pts_us != 0)
                                 ? (double)(slot->pts_us - s->traced_pts_us) / 1000.0
                                 : NAN,
            .queue_dropped = s->dropped_frames,
            .queue_late = s->late_frames,
            .source_pts_ms = (double)slot->pts_us / 1000.0,
            .target_ms = (double)target_us / 1000.0,
            .queued = queued,
            .render_start_ms = (double)started_us / 1000.0,
            .output_frame = output_frame,
            .output_ms = output_us ? (double)output_us / 1000.0 : NAN,
        };
        if (pending)
            pending->timing = row;
        else
            (void)tdc_timing_csv_write_capture(s->timing, &row);
        s->traced_pts_us = slot->pts_us;
    } else {
        s->traced_pts_us = 0;
    }
    pthread_mutex_unlock(&s->live_mu);
}

static void render_decoded_slot(TdcMediaSession *s,
                                TdcDecodedSlot *slot,
                                uint32_t queued_behind)
{
    /* 1. Map the source timestamp to the host clock. Composition runs before the
     * smooth-pacing wait, and its cost is part of the playout delay. */
    bool late = false;
    double frame_dt_us = 33333.3;
    uint64_t started_us = tdc_clock_monotonic_ns() / 1000ULL;
    pthread_mutex_lock(&s->clk_mu);
    (void)tdc_av_clock_schedule_video(&s->av_clk, slot->pts_us, slot->arrival_us, &late);
    pthread_mutex_unlock(&s->clk_mu);

    if (s->cancel_flag != 0) {
        return;
    }

    /* 2. Snapshot live composition + preview visibility + active virtual outputs. */
    TdcComposition comp;
    bool prev_active = false;
    TdcGeneration prev_vis_gen = 0u;
    TdcSize prev_canvas = {0u, 0u};

    pthread_mutex_lock(&s->live_mu);
    comp = s->composition;
    prev_active = s->preview_active;
    prev_vis_gen = s->preview_vis_gen;
    prev_canvas = s->preview_canvas;
    pthread_mutex_unlock(&s->live_mu);

    bool pw_active = (s->deps.outputs != NULL
                      && (tdc_outputs_camera_streaming(s->deps.outputs) || s->video_seq == 0u));
    bool v4l2_active = (s->deps.v4l2_sink != NULL);
    bool want_preview = (prev_active && s->deps.preview_mailbox != NULL);

    s->video_seq++;

    /* Fast skip when preview is hidden/unmapped AND no virtual output consumer is active:
     * zero GPU submission, zero DMA-BUF refs, zero CPU copies! */
    if (!pw_active && !v4l2_active && !want_preview) {
        tdc_timed_video_stop(&s->timed);
        uint64_t target_us = schedule_finished(s, slot, started_us, started_us,
                                               queued_behind, &frame_dt_us);
        wait_until(s, target_us, frame_dt_us);
        if (s->cancel_flag != 0) {
            return;
        }
        uint64_t pub_us = tdc_clock_monotonic_ns() / 1000ULL;
        s->last_publish_us = pub_us;
        trace_frame(s, slot, started_us, target_us, pub_us, queued_behind, started_us, 0, 0, NULL);
        report_video_frame(s, slot, pub_us);
        return;
    }

    uint32_t def_w = (s->deps.output_width >= 16u) ? (s->deps.output_width & ~1u) : 1280u;
    uint32_t def_h = (s->deps.output_height >= 16u) ? (s->deps.output_height & ~1u) : 720u;

    /* Dynamically follow PipeWire's negotiated resolution & pixel format so
     * consumers negotiating 1080p/720p/480p or NV12/I420/BGRA always get live video. */
    uint32_t pw_w = def_w;
    uint32_t pw_h = def_h;
    TdcSlateFormat pw_fmt = TDC_SLATE_FMT_NV12;
    if (pw_active) {
        uint32_t nw = 0u, nh = 0u;
        TdcSlateFormat nf = TDC_SLATE_FMT_NV12;
        if (tdc_outputs_get_camera_format(s->deps.outputs, &nw, &nh, &nf, NULL, NULL)
            && nw >= 16u && nh >= 16u) {
            pw_w = nw & ~1u;
            pw_h = nh & ~1u;
            pw_fmt = nf;
        }
    }

    uint32_t v4l2_w = def_w;
    uint32_t v4l2_h = def_h;
    TdcSlateFormat v4l2_fmt = TDC_SLATE_FMT_NV12;
    if (v4l2_active) {
        tdc_v4l2_sink_get_format(s->deps.v4l2_sink, &v4l2_w, &v4l2_h, &v4l2_fmt);
    }

    uint32_t out_w = pw_active ? pw_w : (v4l2_active ? v4l2_w : def_w);
    uint32_t out_h = pw_active ? pw_h : (v4l2_active ? v4l2_h : def_h);
    bool v4l2_diff_size = (v4l2_active && pw_active && (v4l2_w != pw_w || v4l2_h != pw_h));

    bool need_primary_bgra = (pw_active && pw_fmt == TDC_SLATE_FMT_BGRA);
    bool need_primary_nv12 = (pw_active && pw_fmt != TDC_SLATE_FMT_BGRA)
                             || (v4l2_active && !v4l2_diff_size);

    size_t primary_nv12_bytes = tdc_slate_buffer_size(out_w, out_h, TDC_SLATE_FMT_NV12);
    size_t primary_bgra_bytes = tdc_slate_buffer_size(out_w, out_h, TDC_SLATE_FMT_BGRA);
    size_t pw_bytes = pw_active ? tdc_slate_buffer_size(pw_w, pw_h, pw_fmt) : 0u;

    int offset = s->deps.outputs ? atomic_load(&s->deps.outputs->mic.mix.offset) : 0;
    size_t v4l2_nv12_bytes = v4l2_active
        ? tdc_slate_buffer_size(v4l2_w, v4l2_h, TDC_SLATE_FMT_NV12) : 0;
    TdcVideoLayout delayed_layout = {
        .epoch = slot->video_epoch, .delay_ms = -offset,
        .width = pw_w, .height = pw_h, .format = pw_fmt,
        .pw_bytes = pw_bytes, .v4l2_bytes = v4l2_nv12_bytes,
        .shared = pw_active && v4l2_active && !v4l2_diff_size && pw_fmt == TDC_SLATE_FMT_NV12,
    };
    uint8_t *delayed = tdc_timed_video_begin(&s->timed, delayed_layout, publish_delayed, s);
    uint8_t *delayed_v4l2 = delayed && v4l2_active
        ? delayed + (delayed_layout.shared ? 0 : pw_bytes) : NULL;

    /* Zero-extra-copy destination buffer wiring:
     *   - PipeWire NV12/BGRA -> write Vulkan readback directly into PipeWire slot.
     *   - V4L2-only (or PipeWire BGRA + V4L2 NV12) -> write directly into V4L2 MMAP buffer! */
    uint32_t pw_slot_idx = UINT32_MAX;
    uint8_t *pw_slot_ptr = NULL;
    if (pw_active && pw_bytes > 0u) {
        pw_slot_ptr = delayed ? delayed
                              : tdc_outputs_begin_video_slot(s->deps.outputs, pw_bytes, &pw_slot_idx);
    }

    uint8_t *v4l2_mmap_ptr = NULL;
    size_t v4l2_mmap_size = 0u;
    TdcSlateFormat v4l2_mmap_fmt = TDC_SLATE_FMT_NV12;
    bool v4l2_direct_primary = false;
    bool v4l2_direct_secondary = false;

    uint8_t *primary_nv12_dst = NULL;
    size_t primary_nv12_cap = 0u;
    uint8_t *primary_bgra_dst = NULL;
    size_t primary_bgra_cap = 0u;

    if (need_primary_bgra && pw_slot_ptr != NULL) {
        primary_bgra_dst = pw_slot_ptr;
        primary_bgra_cap = primary_bgra_bytes;
    }

    if (need_primary_nv12) {
        if (pw_active && pw_fmt == TDC_SLATE_FMT_NV12 && pw_slot_ptr != NULL) {
            primary_nv12_dst = pw_slot_ptr;
            primary_nv12_cap = primary_nv12_bytes;
        } else if (delayed_v4l2 && !v4l2_diff_size) {
            primary_nv12_dst = delayed_v4l2;
            primary_nv12_cap = v4l2_nv12_bytes;
        } else if (v4l2_active && !v4l2_diff_size
                   && (!pw_active || pw_fmt == TDC_SLATE_FMT_BGRA)) {
            v4l2_mmap_ptr = tdc_v4l2_sink_begin_frame(s->deps.v4l2_sink,
                                                      &v4l2_mmap_size, &v4l2_mmap_fmt);
            if (v4l2_mmap_ptr != NULL && v4l2_mmap_fmt == TDC_SLATE_FMT_NV12
                && v4l2_mmap_size >= primary_nv12_bytes) {
                primary_nv12_dst = v4l2_mmap_ptr;
                primary_nv12_cap = v4l2_mmap_size;
                v4l2_direct_primary = true;
            }
        }
        if (primary_nv12_dst == NULL) {
            if (s->out_nv12_cap < primary_nv12_bytes) {
                uint8_t *nb = (uint8_t *)realloc(s->out_nv12, primary_nv12_bytes);
                if (nb == NULL) {
                    if (v4l2_direct_primary) tdc_v4l2_sink_abort_frame(s->deps.v4l2_sink);
                    return;
                }
                s->out_nv12 = nb;
                s->out_nv12_cap = primary_nv12_bytes;
            }
            primary_nv12_dst = s->out_nv12;
            primary_nv12_cap = s->out_nv12_cap;
        }
    }

    bool same_scaler = (comp.preview_scaler == comp.output_scaler);
    uint32_t pw = out_w;
    uint32_t ph = out_h;
    if (want_preview && !same_scaler) {
        pw = (prev_canvas.width >= 16u) ? (prev_canvas.width & ~1u) : out_w;
        ph = (prev_canvas.height >= 16u) ? (prev_canvas.height & ~1u) : out_h;
        if (pw > out_w) pw = out_w;
        if (ph > out_h) ph = out_h;
    }

    bool vk_ready = (s->vk_renderer != NULL && tdc_vk_renderer_shaders_ready(s->vk_renderer));
    bool try_dmabuf_prev = (want_preview && s->deps.prefer_dmabuf_preview
                            && vk_ready && tdc_vk_renderer_can_export_dmabuf(s->vk_renderer));

    TdcVkDmaBufPreview prev_dma;
    memset(&prev_dma, 0, sizeof(prev_dma));
    prev_dma.dmabuf_fd = -1;
    prev_dma.acquire_sync_fd = -1;

    uint8_t *ppix = NULL;
    size_t pbytes = want_preview ? ((size_t)pw * (size_t)ph * 4u) : 0u;

    bool out_ok = false;
    bool prev_ok = false;
    bool prev_is_dmabuf = false;

    TdcVkDmaBufInput dma_in;
    bool have_dma_in = false;
    TdcCpuSourceFrame cpu_src = {
        .width = slot->width,
        .height = slot->height,
        .format = slot->format,
        .data = slot->data,
        .size = slot->size,
    };

    /* 3a. Zero-copy Vulkan GPU path: VA-API DRM_PRIME import + linear BGRA DMA-BUF export! */
    if (vk_ready) {
        if (slot->hw_frame != NULL && tdc_vk_renderer_can_import_dmabuf(s->vk_renderer)) {
            TdcHwDmaBufPlanes pl;
            if (tdc_hw_frame_get_dmabuf(slot->hw_frame, &pl)) {
                memset(&dma_in, 0, sizeof(dma_in));
                dma_in.width = pl.width;
                dma_in.height = pl.height;
                dma_in.plane_count = pl.plane_count;
                for (uint32_t i = 0u; i < 2u; ++i) {
                    dma_in.fds[i] = pl.fds[i];
                    dma_in.offsets[i] = pl.offsets[i];
                    dma_in.pitches[i] = pl.pitches[i];
                    dma_in.modifiers[i] = pl.modifiers[i];
                    dma_in.obj_sizes[i] = pl.obj_sizes[i];
                    dma_in.obj_indices[i] = pl.obj_indices[i];
                }
                have_dma_in = true;
            }
        }

        if (!have_dma_in && slot->hw_frame != NULL) {
            size_t fb_sz = 0u;
            if (tdc_hw_frame_transfer_cpu_nv12(slot->hw_frame,
                                               &s->fallback_nv12,
                                               &s->fallback_nv12_cap,
                                               &fb_sz)) {
                cpu_src.format = TDC_DIAG_VIDEO_NV12;
                cpu_src.data = s->fallback_nv12;
                cpu_src.size = fb_sz;
            }
        }

        if (try_dmabuf_prev && (have_dma_in || cpu_src.data != NULL)) {
            TdcVkComposeRequest vreq;
            memset(&vreq, 0, sizeof(vreq));
            if (have_dma_in) {
                vreq.dmabuf_src = &dma_in;
                vreq.hw_release_fn = tdc_hw_frame_unref;
                vreq.hw_release_ud = tdc_hw_frame_ref(slot->hw_frame);
            } else {
                vreq.cpu_src = &cpu_src;
            }
            vreq.comp = &comp;
            vreq.primary_target = TDC_COMPOSITION_OUTPUT;
            vreq.out_width = out_w;
            vreq.out_height = out_h;
            vreq.out_bgra = primary_bgra_dst;
            vreq.out_bgra_cap = primary_bgra_cap;
            vreq.out_nv12 = primary_nv12_dst;
            vreq.out_nv12_cap = primary_nv12_cap;
            vreq.prev_width = pw;
            vreq.prev_height = ph;
            vreq.prev_dmabuf_out = &prev_dma;
            vreq.prev_same_as_output = (same_scaler && pw == out_w && ph == out_h
                                        && primary_bgra_dst == NULL);

            if (tdc_vk_renderer_compose_ex(s->vk_renderer, &vreq)) {
                out_ok = true;
                prev_ok = true;
                prev_is_dmabuf = true;
                s->render_path = TDC_DIAG_RENDER_VULKAN;
            } else if (vreq.hw_release_ud != NULL) {
                tdc_hw_frame_unref(vreq.hw_release_ud);
            }
        }

        /* Fallback to Vulkan + CPU BGRA preview (e.g. non-DMA-BUF tests or all export slots busy). */
        if (!out_ok && (have_dma_in || cpu_src.data != NULL)) {
            if (want_preview && pbytes > 0u) {
                ppix = (uint8_t *)malloc(pbytes);
            }
            TdcVkComposeRequest vreq;
            memset(&vreq, 0, sizeof(vreq));
            if (have_dma_in) {
                vreq.dmabuf_src = &dma_in;
                vreq.hw_release_fn = tdc_hw_frame_unref;
                vreq.hw_release_ud = tdc_hw_frame_ref(slot->hw_frame);
            } else {
                vreq.cpu_src = &cpu_src;
            }
            vreq.comp = &comp;
            vreq.primary_target = TDC_COMPOSITION_OUTPUT;
            vreq.out_width = out_w;
            vreq.out_height = out_h;
            vreq.out_nv12 = primary_nv12_dst;
            vreq.out_nv12_cap = primary_nv12_cap;
            if (primary_bgra_dst != NULL) {
                vreq.out_bgra = primary_bgra_dst;
                vreq.out_bgra_cap = primary_bgra_cap;
                if (ppix != NULL && !(same_scaler && pw == out_w && ph == out_h)) {
                    vreq.prev_width = pw;
                    vreq.prev_height = ph;
                    vreq.prev_bgra = ppix;
                    vreq.prev_bgra_cap = pbytes;
                }
            } else if (ppix != NULL && same_scaler && pw == out_w && ph == out_h) {
                vreq.out_bgra = ppix;
                vreq.out_bgra_cap = pbytes;
            } else if (ppix != NULL) {
                vreq.prev_width = pw;
                vreq.prev_height = ph;
                vreq.prev_bgra = ppix;
                vreq.prev_bgra_cap = pbytes;
            }
            if (tdc_vk_renderer_compose_ex(s->vk_renderer, &vreq)) {
                out_ok = true;
                if (ppix != NULL) {
                    if (primary_bgra_dst != NULL && same_scaler && pw == out_w && ph == out_h) {
                        memcpy(ppix, primary_bgra_dst, pbytes);
                    }
                    prev_ok = true;
                }
                s->render_path = TDC_DIAG_RENDER_VULKAN;
            } else {
                if (vreq.hw_release_ud != NULL) {
                    tdc_hw_frame_unref(vreq.hw_release_ud);
                }
                /* If DMA-BUF import failed on this modifier, retry CPU upload once! */
                if (have_dma_in && slot->hw_frame != NULL) {
                    size_t fb_sz = 0u;
                    if (tdc_hw_frame_transfer_cpu_nv12(slot->hw_frame,
                                                       &s->fallback_nv12,
                                                       &s->fallback_nv12_cap,
                                                       &fb_sz)) {
                        cpu_src.format = TDC_DIAG_VIDEO_NV12;
                        cpu_src.data = s->fallback_nv12;
                        cpu_src.size = fb_sz;
                        have_dma_in = false;
                        vreq.dmabuf_src = NULL;
                        vreq.hw_release_fn = NULL;
                        vreq.hw_release_ud = NULL;
                        vreq.cpu_src = &cpu_src;
                        if (tdc_vk_renderer_compose_ex(s->vk_renderer, &vreq)) {
                            out_ok = true;
                            if (ppix != NULL) {
                                if (primary_bgra_dst != NULL && same_scaler
                                    && pw == out_w && ph == out_h) {
                                    memcpy(ppix, primary_bgra_dst, pbytes);
                                }
                                prev_ok = true;
                            }
                            s->render_path = TDC_DIAG_RENDER_VULKAN;
                        }
                    }
                }
            }
        }
    }

    /* 3b. Deterministic CPU reference fallback when Vulkan is unavailable. */
    if (!out_ok) {
        s->render_path = TDC_DIAG_RENDER_CPU;
        if (cpu_src.data == NULL && slot->hw_frame != NULL) {
            size_t fb_sz = 0u;
            if (tdc_hw_frame_transfer_cpu_nv12(slot->hw_frame,
                                               &s->fallback_nv12,
                                               &s->fallback_nv12_cap,
                                               &fb_sz)) {
                cpu_src.format = TDC_DIAG_VIDEO_NV12;
                cpu_src.data = s->fallback_nv12;
                cpu_src.size = fb_sz;
            }
        }
        if (want_preview && ppix == NULL && pbytes > 0u) {
            ppix = (uint8_t *)malloc(pbytes);
        }
        if (s->out_bgra_cap < primary_bgra_bytes) {
            uint8_t *nb = (uint8_t *)realloc(s->out_bgra, primary_bgra_bytes);
            if (nb != NULL) {
                s->out_bgra = nb;
                s->out_bgra_cap = primary_bgra_bytes;
            }
        }
        if (cpu_src.data != NULL && s->out_bgra != NULL && s->out_bgra_cap >= primary_bgra_bytes) {
            bool native = primary_nv12_dst && tdc_cpu_copy_native_nv12(
                &cpu_src, &comp, out_w, out_h, primary_nv12_dst, primary_nv12_cap);
            bool need_bgra = primary_bgra_dst || (ppix && same_scaler && pw == out_w && ph == out_h);
            if (native && !need_bgra) {
                out_ok = true;
            } else if (primary_nv12_dst && !native) {
                out_ok = tdc_cpu_compose_output(&cpu_src, &comp, out_w, out_h, TDC_SLATE_FMT_NV12,
                                                s->out_bgra, s->out_bgra_cap,
                                                primary_nv12_dst, primary_nv12_cap);
            } else {
                out_ok = tdc_cpu_compose_bgra(&cpu_src, &comp, TDC_COMPOSITION_OUTPUT,
                                              out_w, out_h, s->out_bgra, s->out_bgra_cap);
            }
            if (out_ok && primary_bgra_dst != NULL) {
                memcpy(primary_bgra_dst, s->out_bgra, primary_bgra_bytes);
            }
            if (out_ok && ppix != NULL) {
                if (same_scaler && pw == out_w && ph == out_h) {
                    memcpy(ppix, s->out_bgra, pbytes);
                    prev_ok = true;
                } else {
                    prev_ok = tdc_cpu_compose_bgra(&cpu_src, &comp, TDC_COMPOSITION_PREVIEW,
                                                   pw, ph, ppix, pbytes);
                }
            }
        }
    }

    /* If PipeWire negotiated I420, deinterleave NV12 -> planar I420 into PipeWire slot
     * BEFORE the pacing wait so conversion latency is absorbed into the cushion. */
    if (out_ok && pw_active && pw_fmt == TDC_SLATE_FMT_I420
        && pw_slot_ptr != NULL && primary_nv12_dst != NULL) {
        nv12_to_i420(primary_nv12_dst, pw_slot_ptr, pw_w, pw_h);
    }

    /* Rare dual-resolution case: PipeWire consumer negotiated a different resolution
     * than V4L2. Render V4L2's exact resolution into its MMAP buffer before pacing. */
    bool v4l2_sec_ok = false;
    if (out_ok && v4l2_diff_size && v4l2_nv12_bytes > 0u) {
        uint8_t *sec_dst = NULL;
        size_t sec_cap = 0u;
        if (!delayed_v4l2)
            v4l2_mmap_ptr = tdc_v4l2_sink_begin_frame(s->deps.v4l2_sink,
                                                      &v4l2_mmap_size, &v4l2_mmap_fmt);
        if (delayed_v4l2) {
            sec_dst = delayed_v4l2;
            sec_cap = v4l2_nv12_bytes;
        } else if (v4l2_mmap_ptr != NULL && v4l2_mmap_fmt == TDC_SLATE_FMT_NV12
            && v4l2_mmap_size >= v4l2_nv12_bytes) {
            sec_dst = v4l2_mmap_ptr;
            sec_cap = v4l2_mmap_size;
            v4l2_direct_secondary = true;
        } else {
            if (s->out_nv12_cap < v4l2_nv12_bytes) {
                uint8_t *nb = (uint8_t *)realloc(s->out_nv12, v4l2_nv12_bytes);
                if (nb != NULL) {
                    s->out_nv12 = nb;
                    s->out_nv12_cap = v4l2_nv12_bytes;
                }
            }
            if (s->out_nv12 != NULL && s->out_nv12_cap >= v4l2_nv12_bytes) {
                sec_dst = s->out_nv12;
                sec_cap = s->out_nv12_cap;
            }
        }
        if (sec_dst != NULL) {
            if (vk_ready && (have_dma_in || cpu_src.data != NULL)) {
                TdcVkComposeRequest sreq;
                memset(&sreq, 0, sizeof(sreq));
                if (have_dma_in) {
                    sreq.dmabuf_src = &dma_in;
                    sreq.hw_release_fn = tdc_hw_frame_unref;
                    sreq.hw_release_ud = tdc_hw_frame_ref(slot->hw_frame);
                } else {
                    sreq.cpu_src = &cpu_src;
                }
                sreq.comp = &comp;
                sreq.primary_target = TDC_COMPOSITION_OUTPUT;
                sreq.secondary_output = true;
                sreq.out_width = v4l2_w;
                sreq.out_height = v4l2_h;
                sreq.out_nv12 = sec_dst;
                sreq.out_nv12_cap = sec_cap;
                v4l2_sec_ok = tdc_vk_renderer_compose_ex(s->vk_renderer, &sreq);
                if (!v4l2_sec_ok && sreq.hw_release_ud != NULL) {
                    tdc_hw_frame_unref(sreq.hw_release_ud);
                }
            }
            if (!v4l2_sec_ok && cpu_src.data != NULL)
                v4l2_sec_ok = tdc_cpu_copy_native_nv12(&cpu_src, &comp, v4l2_w, v4l2_h,
                                                        sec_dst, sec_cap);
            if (!v4l2_sec_ok && cpu_src.data != NULL) {
                size_t sb_bytes = (size_t)v4l2_w * (size_t)v4l2_h * 4u;
                if (s->out_bgra_cap < sb_bytes) {
                    uint8_t *nb = (uint8_t *)realloc(s->out_bgra, sb_bytes);
                    if (nb != NULL) {
                        s->out_bgra = nb;
                        s->out_bgra_cap = sb_bytes;
                    }
                }
                if (s->out_bgra != NULL && s->out_bgra_cap >= sb_bytes) {
                    v4l2_sec_ok = tdc_cpu_compose_output(&cpu_src, &comp, v4l2_w, v4l2_h,
                                                         TDC_SLATE_FMT_NV12,
                                                         s->out_bgra, s->out_bgra_cap,
                                                         sec_dst, sec_cap);
                }
            }
        }
        if (!v4l2_sec_ok && v4l2_direct_secondary) {
            tdc_v4l2_sink_abort_frame(s->deps.v4l2_sink);
            v4l2_direct_secondary = false;
        }
    }

    if (!out_ok && v4l2_direct_primary) {
        tdc_v4l2_sink_abort_frame(s->deps.v4l2_sink);
        v4l2_direct_primary = false;
    }

    /* If the output thread is unavailable, retain scene synchronization
     * with the bounded synchronous queue. Release it on recovery. */
    if (delayed && s->delay.bytes) {
        free(s->delay.bytes);
        s->delay = (TdcVideoDelay){0};
    }
    uint8_t *secondary = !v4l2_active ? NULL :
        (v4l2_direct_primary || v4l2_direct_secondary) ? v4l2_mmap_ptr :
        v4l2_diff_size ? (v4l2_sec_ok ? s->out_nv12 : NULL) : primary_nv12_dst;
    uint64_t layout = ((uint64_t)pw_w << 40) | ((uint64_t)pw_h << 24)
                    | ((uint64_t)pw_fmt << 16) | ((uint64_t)pw_active << 1) | v4l2_active;
    TdcDelayStamp stamp = {slot->pts_us, slot->arrival_us, s->video_seq};
    if (!delayed && out_ok && !tdc_delay_frame(&s->delay, stamp, slot->video_epoch, layout, -offset,
                                   pw_slot_ptr, pw_bytes, secondary,
                                   v4l2_diff_size ? v4l2_nv12_bytes : primary_nv12_bytes)) {
        if (v4l2_direct_primary || v4l2_direct_secondary)
            tdc_v4l2_sink_abort_frame(s->deps.v4l2_sink);
        out_ok = false;
    }

    uint64_t rendered_us = tdc_clock_monotonic_ns() / 1000ULL;
    uint64_t target_us = schedule_finished(s, slot, started_us, rendered_us,
                                           queued_behind, &frame_dt_us);

    /* 3c. Cadence pacing (only remaining slack after GPU work). */
    wait_until(s, target_us, frame_dt_us);

    if (s->cancel_flag != 0) {
        if (v4l2_direct_primary || v4l2_direct_secondary) {
            tdc_v4l2_sink_abort_frame(s->deps.v4l2_sink);
        }
        if (prev_is_dmabuf && prev_dma.release_ctx != NULL) {
            tdc_vk_dmabuf_preview_release(prev_dma.release_ctx);
        }
        free(ppix);
        return;
    }

    uint64_t pub_ns = tdc_clock_monotonic_ns();
    uint64_t pub_us = pub_ns / 1000ULL;
    s->last_publish_us = pub_us;
    uint64_t output_us = 0;

    /* 4. Count a handoff only when an output accepts the picture. */
    if (out_ok && !delayed && begin_publish(s, slot->video_epoch)) {
        bool sent = false, report = false;
        if (pw_active && pw_slot_ptr != NULL && pw_slot_idx != UINT32_MAX) {
            tdc_outputs_set_video_gate(s->deps.outputs,
                                       s->plan.token.session_gen,
                                       slot->video_epoch,
                                       TDC_VIDEO_CONTENT_LIVE_FRAME);
            sent = tdc_outputs_commit_video_slot(s->deps.outputs, pw_slot_idx, pw_bytes,
                                                 pw_w, pw_h, pw_fmt, s->plan.token.session_gen,
                                                 slot->video_epoch, s->video_seq, pub_ns);
        }
        if (v4l2_active) {
            TdcError verr = TDC_ERR_INVALID_STATE;
            if (v4l2_direct_primary || v4l2_direct_secondary) {
                verr = tdc_v4l2_sink_commit_frame(s->deps.v4l2_sink, pub_ns);
            } else if (v4l2_diff_size && v4l2_sec_ok && s->out_nv12 != NULL) {
                verr = tdc_v4l2_sink_write_frame_ts(s->deps.v4l2_sink,
                                                    s->out_nv12, v4l2_nv12_bytes,
                                                    TDC_SLATE_FMT_NV12, pub_ns);
            } else if (!v4l2_diff_size && primary_nv12_dst != NULL) {
                verr = tdc_v4l2_sink_write_frame_ts(s->deps.v4l2_sink,
                                                    primary_nv12_dst, primary_nv12_bytes,
                                                    TDC_SLATE_FMT_NV12, pub_ns);
            }
            sent = sent || verr == TDC_OK;
            if (verr == TDC_OK && !s->v4l2_streaming_reported) {
                s->v4l2_streaming_reported = true;
                report = true;
            }
        }
        pthread_mutex_unlock(&s->publish_mu);
        if (report)
            emit_v4l2_report(s);
        if (sent) {
            output_us = tdc_clock_monotonic_ns() / 1000ULL;
        }
    }

    TdcTimedPicture picture = {
        .sequence = s->video_seq,
        .has_v4l2 = v4l2_active && (!v4l2_diff_size || v4l2_sec_ok),
    };
    trace_frame(s, slot, rendered_us, target_us, pub_us, queued_behind, started_us,
                output_us ? s->delay.ready_frame : 0, output_us, delayed && out_ok ? &picture : NULL);
    if (delayed && out_ok) {
        if (!tdc_timed_video_submit(s->timed, picture, slot->pts_us, pub_us))
            s->dropped_frames++;
    }

    /* 5. Publish preview frame (zero-copy DMA-BUF or zero-copy CPU BGRA). */
    if (prev_ok && prev_is_dmabuf && prev_dma.release_ctx != NULL) {
        TdcPreviewFrameDesc desc;
        memset(&desc, 0, sizeof(desc));
        desc.kind = TDC_PREVIEW_KIND_DMABUF;
        desc.path = TDC_DIAG_PREVIEW_DMABUF;
        desc.token.session_gen = s->plan.token.session_gen;
        desc.token.video_epoch = slot->video_epoch;
        desc.token.composition_rev = comp.composition_rev;
        desc.token.preview_vis_gen = prev_vis_gen;
        desc.frame_sequence = s->video_seq;
        desc.size.width = prev_dma.width;
        desc.size.height = prev_dma.height;
        desc.ready_at_us = pub_us;
        desc.payload.dmabuf.drm_fourcc = prev_dma.drm_fourcc;
        desc.payload.dmabuf.drm_modifier = prev_dma.drm_modifier;
        desc.payload.dmabuf.plane_count = 1u;
        desc.payload.dmabuf.planes[0].fd = prev_dma.dmabuf_fd;
        desc.payload.dmabuf.planes[0].offset = prev_dma.offset;
        desc.payload.dmabuf.planes[0].stride = prev_dma.stride;
        for (uint32_t i = 1u; i < TDC_PREVIEW_MAX_PLANES; ++i) {
            desc.payload.dmabuf.planes[i].fd = -1;
        }
        desc.payload.dmabuf.acquire_sync_fd = prev_dma.acquire_sync_fd;

        /* The camera picture has left already. GTK draws as soon as it hears
         * of a preview. One that is still being composed would miss that
         * refresh and often be replaced before the next. */
        if (prev_dma.acquire_sync_fd >= 0) {
            struct pollfd pfd = { .fd = prev_dma.acquire_sync_fd, .events = POLLIN, .revents = 0 };
            (void)poll(&pfd, 1u, 50);
        }

        TdcPreviewFrame *pf = tdc_preview_frame_create(&desc, release_preview_dmabuf,
                                                       prev_dma.release_ctx);
        if (pf != NULL) {
            (void)tdc_preview_mailbox_publish(s->deps.preview_mailbox, pf);
            tdc_preview_frame_unref(pf);
            prev_dma.release_ctx = NULL;
        } else {
            tdc_vk_dmabuf_preview_release(prev_dma.release_ctx);
            prev_dma.release_ctx = NULL;
        }
    } else if (prev_ok && ppix != NULL) {
        TdcPreviewFrameDesc desc;
        memset(&desc, 0, sizeof(desc));
        desc.kind = TDC_PREVIEW_KIND_CPU_BGRA;
        desc.path = TDC_DIAG_PREVIEW_MEMORY;
        desc.token.session_gen = s->plan.token.session_gen;
        desc.token.video_epoch = slot->video_epoch;
        desc.token.composition_rev = comp.composition_rev;
        desc.token.preview_vis_gen = prev_vis_gen;
        desc.frame_sequence = s->video_seq;
        desc.size.width = pw;
        desc.size.height = ph;
        desc.ready_at_us = pub_us;
        desc.payload.cpu.pixels = ppix;
        desc.payload.cpu.stride = pw * 4u;
        desc.payload.cpu.bytes = pbytes;

        TdcPreviewFrame *pf = tdc_preview_frame_create(&desc, free_preview_pixels, ppix);
        if (pf != NULL) {
            (void)tdc_preview_mailbox_publish(s->deps.preview_mailbox, pf);
            tdc_preview_frame_unref(pf);
            ppix = NULL;
        }
    }
    free(ppix);

    /* 6. Emit metadata-only video frame report to controller. */
    report_video_frame(s, slot, tdc_clock_monotonic_ns() / 1000ULL);
}

static void *render_thread_main(void *arg)
{
    TdcMediaSession *s = (TdcMediaSession *)arg;

    /* Single-owner Vulkan GPU renderer lives exclusively on this render thread. */
    s->render_path = TDC_DIAG_RENDER_CPU;
    if (s->shader_dir_copy[0] != '\0') {
        TdcVkCapabilities vk_caps;
        s->vk_renderer = tdc_vk_renderer_create(s->shader_dir_copy, &vk_caps);
        if (s->vk_renderer != NULL && tdc_vk_renderer_shaders_ready(s->vk_renderer)) {
            s->render_path = TDC_DIAG_RENDER_VULKAN;
        }
    }

    for (;;) {
        pthread_mutex_lock(&s->frame_mu);
        while (!s->render_stop && s->cancel_flag == 0 && s->q_count == 0u) {
            pthread_cond_wait(&s->frame_cond, &s->frame_mu);
        }
        if (s->cancel_flag != 0 || (s->render_stop && s->q_count == 0u)) {
            pthread_mutex_unlock(&s->frame_mu);
            break;
        }

        /* Pop FIFO head into work_slot by swapping buffers (O(1), zero pixel copy!). */
        TdcDecodedSlot *head = &s->queue[s->q_head];
        TdcDecodedSlot tmp = s->work_slot;
        s->work_slot = *head;
        *head = tmp;
        clear_decoded_slot(head);

        s->q_head = (s->q_head + 1u) % TDC_DECODED_QUEUE_CAP;
        s->q_count--;
        uint32_t behind = s->q_count;
        pthread_mutex_unlock(&s->frame_mu);

        render_decoded_slot(s, &s->work_slot, behind);
        clear_decoded_slot(&s->work_slot);
    }

    tdc_timed_video_stop(&s->timed);
    if (s->vk_renderer != NULL) {
        tdc_vk_renderer_destroy(s->vk_renderer);
        s->vk_renderer = NULL;
    }
    return NULL;
}

static void *session_thread_main(void *arg)
{
    TdcMediaSession *s = (TdcMediaSession *)arg;

    TdcExportReader reader;
    tdc_export_reader_init(&reader, s->export_fd);

    pthread_mutex_lock(&s->clk_mu);
    tdc_av_clock_init(&s->av_clk, s->plan.start_options.pacing);
    pthread_mutex_unlock(&s->clk_mu);

    TdcVideoDecoder *vdec = NULL;
    TdcAudioPipe *apipe = NULL;
    bool session_started_emitted = false;
    bool audio_active = false;
    TdcError stop_err = TDC_OK;

    TdcGeneration init_ep = (s->deps.initial_video_epoch != TDC_GENERATION_NONE)
                                ? s->deps.initial_video_epoch
                                : UINT64_C(1);
    atomic_store_explicit(&s->video_epoch, init_ep, memory_order_release);

    pthread_t render_th;
    bool render_started = (pthread_create(&render_th, NULL, render_thread_main, s) == 0);

    while (s->cancel_flag == 0) {
        TdcWireHeader hdr;
        const uint8_t *payload = NULL;
        TdcError err = tdc_export_read_packet(&reader, 250, &s->cancel_flag, &hdr, &payload);
        if (err == TDC_ERR_TIMEOUT) {
            continue;
        }
        if (err == TDC_ERR_CANCELED) {
            break;
        }
        if (err != TDC_OK) {
            stop_err = (err == TDC_ERR_IO) ? TDC_OK : err;
            break;
        }

        uint64_t now_ns = tdc_clock_monotonic_ns();
        uint64_t now_us = now_ns / 1000ULL;

        if (hdr.type == TDC_WIRE_MSG_HEARTBEAT) {
            TdcEventData ed;
            memset(&ed, 0, sizeof(ed));
            ed.heartbeat.sequence = hdr.sequence;
            ed.heartbeat.received_at_us = now_us;
            session_emit(s, TDC_EVENT_SESSION_HEARTBEAT, TDC_ORIGIN_EXPORT_READER, TDC_OK, &ed);
            continue;
        }

        if (hdr.type == TDC_WIRE_MSG_CLOSE) {
            break;
        }

        if (hdr.type == TDC_WIRE_MSG_DISABLED && hdr.stream == TDC_WIRE_STREAM_AUDIO) {
            audio_active = false;
            if (s->deps.outputs != NULL) {
                tdc_outputs_set_audio_gate(s->deps.outputs, true, false);
            }
            session_emit(s, TDC_EVENT_PCM_DISABLED, TDC_ORIGIN_AUDIO_PIPELINE, TDC_OK, NULL);
            continue;
        }

        if (hdr.type == TDC_WIRE_MSG_SESSION && hdr.stream == TDC_WIRE_STREAM_VIDEO) {
            if (session_started_emitted) {
                TdcGeneration next_ep =
                    atomic_fetch_add_explicit(&s->video_epoch, 1u, memory_order_acq_rel) + 1u;
                if (vdec != NULL) {
                    tdc_video_decoder_request_keyframe(vdec);
                }
                if (s->deps.outputs != NULL) {
                    tdc_outputs_set_video_gate(s->deps.outputs,
                                               s->plan.token.session_gen,
                                               next_ep,
                                               TDC_VIDEO_CONTENT_RECONFIGURING_SLATE);
                }
                TdcEventData ed;
                memset(&ed, 0, sizeof(ed));
                ed.video_epoch.video_epoch = next_ep;
                ed.video_epoch.source_size.width = hdr.width;
                ed.video_epoch.source_size.height = hdr.height;
                ed.video_epoch.client_resized = ((hdr.flags & TDC_WIRE_FLAG_CLIENT_RESIZED) != 0u);
                ed.video_epoch.awaiting_keyframe = true;
                session_emit(s, TDC_EVENT_VIDEO_EPOCH_CHANGED, TDC_ORIGIN_VIDEO_PIPELINE, TDC_OK, &ed);
            }
            continue;
        }

        if (hdr.type == TDC_WIRE_MSG_OPEN) {
            if (hdr.stream == TDC_WIRE_STREAM_VIDEO) {
                TdcGeneration cur_ep = atomic_load_explicit(&s->video_epoch, memory_order_acquire);
                if (vdec != NULL) {
                    tdc_video_decoder_destroy(vdec);
                    vdec = NULL;
                    cur_ep = atomic_fetch_add_explicit(&s->video_epoch, 1u, memory_order_acq_rel) + 1u;
                }
                TdcDecoderConfig dcfg = {
                    .codec = (TdcWireCodec)hdr.codec,
                    .allow_vaapi = s->deps.allow_vaapi,
                    .prefer_dmabuf = s->deps.allow_vaapi && (s->shader_dir_copy[0] != '\0'),
                    .vaapi_device = NULL,
                };
                vdec = tdc_video_decoder_create(&dcfg);
                if (vdec == NULL) {
                    stop_err = TDC_ERR_DECODE;
                    break;
                }
                if (s->deps.outputs != NULL) {
                    tdc_outputs_set_video_gate(s->deps.outputs,
                                               s->plan.token.session_gen,
                                               cur_ep,
                                               TDC_VIDEO_CONTENT_LIVE_FRAME);
                }
                if (!session_started_emitted) {
                    session_started_emitted = true;
                    TdcEventData ed;
                    memset(&ed, 0, sizeof(ed));
                    ed.session_started.effective.valid = true;
                    ed.session_started.effective.token = s->plan.token;
                    ed.session_started.effective.applied_draft_rev = s->plan.profile.draft_rev;
                    ed.session_started.effective.applied_validated_rev = s->plan.profile.validated_rev;
                    ed.session_started.effective.actual = s->plan.profile.requested;
                    ed.session_started.effective.actual.size.width = hdr.width;
                    ed.session_started.effective.actual.size.height = hdr.height;
                    ed.session_started.effective.start_options = s->plan.start_options;
                    if (s->plan.profile.requested.kind == TDC_SOURCE_CAMERA
                        && s->plan.profile.requested.source.camera.camera.kind == TDC_CAMERA_PHYSICAL) {
                        ed.session_started.effective.confirmed_camera =
                            s->plan.profile.requested.source.camera.camera;
                        ed.session_started.effective.physical_member_confirmed = true;
                    }
                    ed.session_started.video_epoch = cur_ep;
                    ed.session_started.initial_size.width = hdr.width;
                    ed.session_started.initial_size.height = hdr.height;
                    ed.session_started.video_enabled = true;
                    if (s->deps.outputs != NULL && !audio_active)
                        tdc_outputs_set_audio_gate(s->deps.outputs, true, false);
                    ed.session_started.audio_enabled =
                        (s->plan.profile.requested.audio_source == TDC_AUDIO_PHONE_MIC);
                    session_emit(s, TDC_EVENT_SESSION_STARTED, TDC_ORIGIN_SESSION, TDC_OK, &ed);
                } else {
                    TdcEventData ed;
                    memset(&ed, 0, sizeof(ed));
                    ed.video_epoch.video_epoch = cur_ep;
                    ed.video_epoch.source_size.width = hdr.width;
                    ed.video_epoch.source_size.height = hdr.height;
                    ed.video_epoch.client_resized = ((hdr.flags & TDC_WIRE_FLAG_CLIENT_RESIZED) != 0u);
                    ed.video_epoch.awaiting_keyframe = true;
                    session_emit(s, TDC_EVENT_VIDEO_EPOCH_CHANGED, TDC_ORIGIN_VIDEO_PIPELINE, TDC_OK, &ed);
                }
            } else if (hdr.stream == TDC_WIRE_STREAM_AUDIO) {
                if (apipe != NULL) {
                    tdc_audio_pipe_destroy(apipe);
                    apipe = NULL;
                }
                TdcAudioPipeConfig acfg = {
                    .codec = TDC_AUDIO_IN_PCM_S16LE,
                    .in_sample_rate = hdr.sample_rate,
                    .in_channels = hdr.channels,
                    .extradata = NULL,
                    .extradata_size = 0u,
                };
                apipe = tdc_audio_pipe_create(&acfg);
                if (apipe != NULL) {
                    audio_active = true;
                    if (s->deps.outputs != NULL) {
                        tdc_outputs_set_audio_gate(s->deps.outputs, true, true);
                    }
                }
            }
            continue;
        }

        if (hdr.type == TDC_WIRE_MSG_PACKET) {
            if (hdr.stream == TDC_WIRE_STREAM_VIDEO && vdec != NULL && payload != NULL) {
                if ((hdr.flags & TDC_WIRE_FLAG_CONFIG) != 0u) {
                    (void)tdc_video_decoder_set_config(vdec, payload, hdr.size);
                    continue;
                }
                bool kf = ((hdr.flags & TDC_WIRE_FLAG_KEYFRAME) != 0u);
                DecodeCtx dctx = { .s = s, .packet_arrival_us = now_us };
                (void)tdc_video_decoder_decode(vdec, payload, hdr.size, hdr.pts_us, kf,
                                               on_session_decoded_frame, &dctx);
            } else if (hdr.stream == TDC_WIRE_STREAM_AUDIO && apipe != NULL && audio_active && payload != NULL) {
                TdcAudioRing *ring = (s->deps.outputs != NULL) ? &s->deps.outputs->mic.ring : NULL;
                int pushed = tdc_audio_pipe_ingest(apipe, payload, hdr.size, hdr.pts_us, now_ns, ring);
                if (pushed > 0) {
                    uint64_t ring_delay_us = 0u;
                    if (ring != NULL) {
                        uint32_t level_frames = tdc_audio_ring_level(ring) / 2u;
                        ring_delay_us = ((uint64_t)level_frames * 1000000ULL) / 48000ULL;
                    }
                    uint64_t playout_us = now_us + ring_delay_us + tdc_audio_pipe_delay_us(apipe);
                    int32_t spare = ring != NULL ? tdc_audio_ring_take_spare(ring) : INT32_MAX;
                    int64_t spare_us = spare == INT32_MAX ? TDC_AV_AUDIO_SPARE_UNKNOWN
                                                          : (int64_t)spare * 1000000 / (48000 * 2);
                    int64_t frozen_us = ring != NULL
                        ? (int64_t)tdc_audio_ring_take_frozen(ring) * 1000 / 96 : 0;
                    pthread_mutex_lock(&s->clk_mu);
                    double comp_ppm = tdc_av_clock_update_audio(&s->av_clk, hdr.pts_us,
                                                                playout_us, spare_us);
                    int64_t skip_us = tdc_av_clock_audio_skip(&s->av_clk, frozen_us);
                    pthread_mutex_unlock(&s->clk_mu);
                    if (skip_us > 0) {
                        tdc_audio_ring_skip(ring, (uint32_t)(skip_us * 48 / 1000) * 2u);
                    }
                    (void)tdc_audio_pipe_set_compensation_ppm(apipe, comp_ppm);

                    bool has_pcm = false;
                    float peak = (ring != NULL) ? tdc_audio_ring_peak(ring, &has_pcm) : 0.0f;
                    double dbfs = (peak > 1e-6f) ? (20.0 * log10((double)peak)) : -120.0;

                    TdcEventData ed;
                    memset(&ed, 0, sizeof(ed));
                    ed.pcm.received_at_us = now_us;
                    ed.pcm.source_pts_us = hdr.pts_us;
                    ed.pcm.sample_rate = 48000u;
                    ed.pcm.channels = 2u;
                    ed.pcm.frames = (uint32_t)pushed / 2u;
                    ed.pcm.has_pcm = true;
                    ed.pcm.pre_mute_peak_dbfs = dbfs;
                    session_emit(s, TDC_EVENT_PCM_RECEIVED, TDC_ORIGIN_AUDIO_PIPELINE, TDC_OK, &ed);
                }
            }
        }
    }

    if (s->export_fd >= 0) {
        (void)shutdown(s->export_fd, SHUT_RDWR);
    }

    /* Drain/stop render thread cleanly before tearing down or emitting STOPPED/FAILED. */
    pthread_mutex_lock(&s->frame_mu);
    s->render_stop = true;
    pthread_cond_broadcast(&s->frame_cond);
    pthread_cond_broadcast(&s->stop_cond);
    pthread_mutex_unlock(&s->frame_mu);
    if (render_started) {
        (void)pthread_join(render_th, NULL);
    }

    if (apipe != NULL) {
        tdc_audio_pipe_destroy(apipe);
    }
    if (vdec != NULL) {
        tdc_video_decoder_destroy(vdec);
    }
    tdc_export_reader_destroy(&reader);

    if (stop_err != TDC_OK && s->cancel_flag == 0) {
        session_emit(s, TDC_EVENT_SESSION_FAILED, TDC_ORIGIN_SESSION, stop_err, NULL);
    } else {
        session_emit(s, TDC_EVENT_SESSION_STOPPED, TDC_ORIGIN_SESSION, TDC_OK, NULL);
    }
    return NULL;
}

TdcMediaSession *tdc_media_session_start_fd(const TdcLaunchPlan *plan,
                                            const TdcComposition *initial_comp,
                                            const TdcMediaSessionDeps *deps,
                                            int export_fd)
{
    if (plan == NULL || deps == NULL || export_fd < 0) {
        if (export_fd >= 0) close(export_fd);
        return NULL;
    }

    TdcMediaSession *s = (TdcMediaSession *)calloc(1u, sizeof(*s));
    if (s == NULL) {
        close(export_fd);
        return NULL;
    }
    s->plan = *plan;
    s->deps = *deps;
    if (deps->shader_dir != NULL && deps->shader_dir[0] != '\0') {
        (void)snprintf(s->shader_dir_copy, sizeof(s->shader_dir_copy), "%s", deps->shader_dir);
    }
    s->export_fd = export_fd;
    s->q_head = 0u;
    s->q_count = 0u;
    atomic_init(&s->video_epoch, UINT64_C(1));
    atomic_init(&s->event_seq, UINT64_C(0));
    if (initial_comp != NULL) {
        s->composition = *initial_comp;
    } else {
        tdc_composition_defaults(&s->composition);
    }
    s->preview_active = true;
    s->preview_vis_gen = 1u;
    s->preview_canvas.width = (deps->output_width >= 16u) ? deps->output_width : 1280u;
    s->preview_canvas.height = (deps->output_height >= 16u) ? deps->output_height : 720u;

    pthread_condattr_t cattr;
    pthread_condattr_init(&cattr);
    (void)pthread_condattr_setclock(&cattr, CLOCK_MONOTONIC);

    bool ok_mu = (pthread_mutex_init(&s->live_mu, NULL) == 0);
    bool ok_pub = ok_mu && (pthread_mutex_init(&s->publish_mu, NULL) == 0);
    bool ok_clk = ok_pub && (pthread_mutex_init(&s->clk_mu, NULL) == 0);
    bool ok_fmu = ok_clk && (pthread_mutex_init(&s->frame_mu, NULL) == 0);
    bool ok_fc = ok_fmu && (pthread_cond_init(&s->frame_cond, &cattr) == 0);
    bool ok_sc = ok_fc && (pthread_cond_init(&s->stop_cond, &cattr) == 0);
    pthread_condattr_destroy(&cattr);

    if (!ok_sc) {
        if (ok_fc) pthread_cond_destroy(&s->frame_cond);
        if (ok_fmu) pthread_mutex_destroy(&s->frame_mu);
        if (ok_clk) pthread_mutex_destroy(&s->clk_mu);
        if (ok_pub) pthread_mutex_destroy(&s->publish_mu);
        if (ok_mu) pthread_mutex_destroy(&s->live_mu);
        close(export_fd);
        free(s);
        return NULL;
    }

    if (pthread_create(&s->thread, NULL, session_thread_main, s) != 0) {
        pthread_cond_destroy(&s->frame_cond);
        pthread_cond_destroy(&s->stop_cond);
        pthread_mutex_destroy(&s->frame_mu);
        pthread_mutex_destroy(&s->clk_mu);
        pthread_mutex_destroy(&s->publish_mu);
        pthread_mutex_destroy(&s->live_mu);
        close(export_fd);
        free(s);
        return NULL;
    }
    s->thread_started = true;
    return s;
}

TdcMediaSession *tdc_media_session_start_process(const TdcLaunchPlan *plan,
                                                 const TdcComposition *initial_comp,
                                                 const TdcMediaSessionDeps *deps)
{
    if (plan == NULL || deps == NULL) {
        return NULL;
    }

    int sv[2] = {-1, -1};
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0) {
        return NULL;
    }

    const int child_export_fd = 7;
    TdcScrcpyArgv args;
    if (tdc_scrcpy_build_argv(deps->scrcpy_exe, plan, child_export_fd, &args) != TDC_OK) {
        close(sv[0]);
        close(sv[1]);
        return NULL;
    }

    char env_adb[TDC_PATH_MAX + 16u];
    char env_srv[TDC_PATH_MAX + 32u];
    const char *envp[3] = { NULL, NULL, NULL };
    size_t envc = 0u;
    if (deps->adb_exe != NULL && deps->adb_exe[0] != '\0'
        && snprintf(env_adb, sizeof(env_adb), "ADB=%s", deps->adb_exe) > 0) {
        envp[envc++] = env_adb;
    }
    if (deps->scrcpy_server_path != NULL && deps->scrcpy_server_path[0] != '\0'
        && snprintf(env_srv, sizeof(env_srv), "SCRCPY_SERVER_PATH=%s", deps->scrcpy_server_path) > 0) {
        envp[envc++] = env_srv;
    }

    TdcProcessSpawnOpts sopts = {
        .argv = args.argv,
        .env_overrides = (envc > 0u) ? envp : NULL,
        .capture_stdin = false,
        .capture_stdout = false,
        .capture_stderr = false,
        .inherit_fd = sv[1],
        .inherit_target = child_export_fd,
    };

    TdcProcess child;
    if (!tdc_process_spawn(&sopts, &child)) {
        close(sv[0]);
        close(sv[1]);
        return NULL;
    }
    close(sv[1]); /* Parent closes child end immediately. */

    TdcMediaSession *s = tdc_media_session_start_fd(plan, initial_comp, deps, sv[0]);
    if (s == NULL) {
        tdc_process_terminate(&child, 200);
        return NULL;
    }
    s->has_child = true;
    s->child = child;
    return s;
}

void tdc_media_session_set_timing(TdcMediaSession *session, TdcTimingCsv *timing)
{
    if (session == NULL) {
        return;
    }
    pthread_mutex_lock(&session->live_mu);
    session->timing = timing;
    pthread_mutex_unlock(&session->live_mu);
}

void tdc_media_session_set_composition(TdcMediaSession *session,
                                       const TdcComposition *comp)
{
    if (session == NULL || comp == NULL) {
        return;
    }
    pthread_mutex_lock(&session->live_mu);
    session->composition = *comp;
    pthread_mutex_unlock(&session->live_mu);
}

void tdc_media_session_set_preview_visibility(TdcMediaSession *session,
                                              bool active,
                                              TdcGeneration preview_vis_gen,
                                              TdcSize canvas_size)
{
    if (session == NULL) {
        return;
    }
    pthread_mutex_lock(&session->live_mu);
    session->preview_active = active;
    session->preview_vis_gen = preview_vis_gen;
    if (canvas_size.width >= 16u && canvas_size.height >= 16u) {
        session->preview_canvas = canvas_size;
    }
    pthread_mutex_unlock(&session->live_mu);
}

void tdc_media_session_stop_and_destroy(TdcMediaSession *session)
{
    if (session == NULL) {
        return;
    }
    tdc_media_session_revoke_video(session);
    session->cancel_flag = 1;
    if (session->export_fd >= 0) {
        (void)shutdown(session->export_fd, SHUT_RDWR);
    }
    pthread_mutex_lock(&session->frame_mu);
    session->render_stop = true;
    pthread_cond_broadcast(&session->frame_cond);
    pthread_cond_broadcast(&session->stop_cond);
    pthread_mutex_unlock(&session->frame_mu);

    if (session->has_child) {
        tdc_process_terminate(&session->child, 300);
        session->has_child = false;
    }
    if (session->thread_started) {
        (void)pthread_join(session->thread, NULL);
        session->thread_started = false;
    }
    if (session->export_fd >= 0) {
        close(session->export_fd);
        session->export_fd = -1;
    }
    pthread_cond_destroy(&session->frame_cond);
    pthread_cond_destroy(&session->stop_cond);
    pthread_mutex_destroy(&session->frame_mu);
    pthread_mutex_destroy(&session->clk_mu);
    pthread_mutex_destroy(&session->publish_mu);
    pthread_mutex_destroy(&session->live_mu);
    for (uint32_t i = 0u; i < TDC_DECODED_QUEUE_CAP; ++i) {
        clear_decoded_slot(&session->queue[i]);
        free(session->queue[i].data);
    }
    clear_decoded_slot(&session->work_slot);
    free(session->work_slot.data);
    free(session->delay.bytes);
    free(session->out_bgra);
    free(session->out_nv12);
    free(session->fallback_nv12);
    free(session);
}
