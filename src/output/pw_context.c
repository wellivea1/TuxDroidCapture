#define _GNU_SOURCE

#include "pw_internal.h"
#include "platform_internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

static pthread_once_t g_pw_init_once = PTHREAD_ONCE_INIT;

static void init_pipewire_once(void)
{
    pw_init(NULL, NULL);
}

void tdc_pw_emit_node_event(struct TdcOutputManager *mgr, const TdcPwNodeReport *report)
{
    if (mgr == NULL || mgr->on_event == NULL || report == NULL) {
        return;
    }
    TdcEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = TDC_EVENT_PW_NODE_CHANGED;
    ev.origin = (report->output == TDC_OUTPUT_CAMERA) ? TDC_ORIGIN_PW_CAMERA : TDC_ORIGIN_PW_MIC;
    ev.sequence = atomic_fetch_add_explicit(&mgr->event_seq, 1u, memory_order_relaxed) + 1u;
    ev.observed_at_us = tdc_clock_monotonic_ns() / 1000ULL;
    ev.error = report->error;
    ev.data.pw_node = *report;
    mgr->on_event(&ev, mgr->user_data);
}

static void on_core_error(void *userdata, uint32_t id, int seq, int res, const char *message)
{
    (void)seq;
    (void)message;
    TdcOutputManager *mgr = (TdcOutputManager *)userdata;
    if (id == PW_ID_CORE && res == -EPIPE) {
        mgr->pw_connected = false;
        mgr->camera.reg_state = TDC_PW_REG_FAILED;
        mgr->camera.act_state = TDC_PW_ACTIVITY_IDLE;
        mgr->camera.node_id = TDC_NODE_ID_INVALID;
        mgr->mic.reg_state = TDC_PW_REG_FAILED;
        mgr->mic.act_state = TDC_PW_ACTIVITY_IDLE;
        mgr->mic.node_id = TDC_NODE_ID_INVALID;

        TdcPwNodeReport cam_rep;
        memset(&cam_rep, 0, sizeof(cam_rep));
        cam_rep.output = TDC_OUTPUT_CAMERA;
        cam_rep.registration = TDC_PW_REG_FAILED;
        cam_rep.activity = TDC_PW_ACTIVITY_IDLE;
        cam_rep.node_id = TDC_NODE_ID_INVALID;
        cam_rep.error = TDC_ERR_PIPEWIRE;
        tdc_pw_emit_node_event(mgr, &cam_rep);

        TdcPwNodeReport mic_rep;
        memset(&mic_rep, 0, sizeof(mic_rep));
        mic_rep.output = TDC_OUTPUT_MICROPHONE;
        mic_rep.registration = TDC_PW_REG_FAILED;
        mic_rep.activity = TDC_PW_ACTIVITY_IDLE;
        mic_rep.node_id = TDC_NODE_ID_INVALID;
        mic_rep.error = TDC_ERR_PIPEWIRE;
        tdc_pw_emit_node_event(mgr, &mic_rep);
    }
}

static const struct pw_core_events g_core_events = {
    PW_VERSION_CORE_EVENTS,
    .error = on_core_error,
};

TdcOutputManager *tdc_outputs_create(const TdcOutputConfig *cfg,
                                     TdcOutputEventFn on_event,
                                     void *user_data)
{
    pthread_once(&g_pw_init_once, init_pipewire_once);

    TdcOutputManager *mgr = (TdcOutputManager *)calloc(1u, sizeof(*mgr));
    if (mgr == NULL) {
        return NULL;
    }
    if (cfg != NULL) {
        mgr->cfg = *cfg;
    }
    mgr->on_event = on_event;
    mgr->user_data = user_data;
    atomic_init(&mgr->event_seq, 0u);

    mgr->loop = pw_thread_loop_new("tdc-pipewire", NULL);
    if (mgr->loop == NULL) {
        free(mgr);
        return NULL;
    }

    mgr->context = pw_context_new(pw_thread_loop_get_loop(mgr->loop), NULL, 0);
    if (mgr->context == NULL) {
        pw_thread_loop_destroy(mgr->loop);
        free(mgr);
        return NULL;
    }

    if (pw_thread_loop_start(mgr->loop) < 0) {
        pw_context_destroy(mgr->context);
        pw_thread_loop_destroy(mgr->loop);
        free(mgr);
        return NULL;
    }

    pw_thread_loop_lock(mgr->loop);
    mgr->core = pw_context_connect(mgr->context, NULL, 0);
    if (mgr->core == NULL) {
        pw_thread_loop_unlock(mgr->loop);
        tdc_outputs_destroy(mgr);
        return NULL;
    }
    mgr->pw_connected = true;
    pw_core_add_listener(mgr->core, &mgr->core_listener, &g_core_events, mgr);

    bool ok_cam = tdc_pw_camera_init(mgr);
    bool ok_mic = tdc_pw_mic_init(mgr);
    pw_thread_loop_unlock(mgr->loop);

    if (!ok_cam || !ok_mic) {
        tdc_outputs_destroy(mgr);
        return NULL;
    }
    return mgr;
}

void tdc_outputs_destroy(TdcOutputManager *mgr)
{
    if (mgr == NULL) {
        return;
    }
    if (mgr->loop != NULL) {
        pw_thread_loop_lock(mgr->loop);
        tdc_pw_camera_destroy(mgr);
        tdc_pw_mic_destroy(mgr);
        if (mgr->core != NULL) {
            spa_hook_remove(&mgr->core_listener);
            pw_core_disconnect(mgr->core);
            mgr->core = NULL;
        }
        pw_thread_loop_unlock(mgr->loop);

        pw_thread_loop_stop(mgr->loop);
        if (mgr->context != NULL) {
            pw_context_destroy(mgr->context);
            mgr->context = NULL;
        }
        pw_thread_loop_destroy(mgr->loop);
        mgr->loop = NULL;
    }
    free(mgr);
}

void tdc_outputs_set_video_gate(TdcOutputManager *mgr,
                                TdcGeneration session_gen,
                                TdcGeneration video_epoch,
                                TdcVideoContentState content_state)
{
    if (mgr == NULL) {
        return;
    }
    TdcPwCamera *cam = &mgr->camera;
    /* Set non-live content state first if revoking, or generations first if enabling. */
    if (content_state != TDC_VIDEO_CONTENT_LIVE_FRAME) {
        atomic_store_explicit(&cam->gate_content_state, (uint32_t)content_state, memory_order_release);
        atomic_store_explicit(&cam->gate_session_gen, session_gen, memory_order_release);
        atomic_store_explicit(&cam->gate_video_epoch, video_epoch, memory_order_release);
        atomic_store_explicit(&cam->published_slot, UINT32_MAX, memory_order_release);
    } else {
        atomic_store_explicit(&cam->gate_session_gen, session_gen, memory_order_release);
        atomic_store_explicit(&cam->gate_video_epoch, video_epoch, memory_order_release);
        atomic_store_explicit(&cam->gate_content_state, (uint32_t)content_state, memory_order_release);
    }
}

void tdc_outputs_set_audio_gate(TdcOutputManager *mgr,
                                bool session_live,
                                bool audio_enabled)
{
    if (mgr == NULL) {
        return;
    }
    if (!session_live) atomic_fetch_add(&mgr->mic.mix.fence,1);
    tdc_audio_ring_set_gate(&mgr->mic.ring, session_live, audio_enabled);
}

void tdc_outputs_set_muted(TdcOutputManager *mgr, bool muted)
{
    if (mgr == NULL) {
        return;
    }
    if (muted) atomic_fetch_add(&mgr->mic.mix.fence,1);
    tdc_audio_ring_set_muted(&mgr->mic.ring, muted);
}

bool tdc_outputs_camera_streaming(const TdcOutputManager *mgr)
{
    if (mgr == NULL) {
        return false;
    }
    return atomic_load_explicit(&mgr->camera.streaming, memory_order_acquire);
}

bool tdc_outputs_get_camera_format(const TdcOutputManager *mgr,
                                   uint32_t *out_width,
                                   uint32_t *out_height,
                                   TdcSlateFormat *out_fmt,
                                   uint32_t *out_fps_num,
                                   uint32_t *out_fps_den)
{
    if (mgr == NULL) {
        return false;
    }
    const TdcPwCamera *cam = &mgr->camera;
    for (uint32_t tries = 0u; tries < 8u; ++tries) {
        uint32_t s0 = atomic_load_explicit(&cam->neg_seq, memory_order_acquire);
        if ((s0 & 1u) != 0u) {
            continue;
        }
        uint32_t has = atomic_load_explicit(&cam->neg_has_format, memory_order_relaxed);
        uint32_t w = atomic_load_explicit(&cam->neg_width, memory_order_relaxed);
        uint32_t h = atomic_load_explicit(&cam->neg_height, memory_order_relaxed);
        uint32_t f = atomic_load_explicit(&cam->neg_slate_fmt, memory_order_relaxed);
        uint32_t fn = atomic_load_explicit(&cam->neg_fps_num, memory_order_relaxed);
        uint32_t fd = atomic_load_explicit(&cam->neg_fps_den, memory_order_relaxed);
        atomic_thread_fence(memory_order_acquire);
        uint32_t s1 = atomic_load_explicit(&cam->neg_seq, memory_order_acquire);
        if (s0 == s1) {
            if (has == 0u || w < 2u || h < 2u) {
                return false;
            }
            if (out_width != NULL) *out_width = w;
            if (out_height != NULL) *out_height = h;
            if (out_fmt != NULL) *out_fmt = (TdcSlateFormat)f;
            if (out_fps_num != NULL) *out_fps_num = fn;
            if (out_fps_den != NULL) *out_fps_den = fd;
            return true;
        }
    }
    return false;
}

uint8_t *tdc_outputs_begin_video_slot(TdcOutputManager *mgr,
                                      size_t size,
                                      uint32_t *out_slot_idx)
{
    if (mgr == NULL || size == 0u || out_slot_idx == NULL) {
        return NULL;
    }
    TdcPwCamera *cam = &mgr->camera;
    /* Pairs with the claim in on_camera_process(): a store followed by a load of
     * the other variable on both sides needs one total order. */
    uint32_t pub = atomic_load(&cam->published_slot);
    uint32_t rdr = atomic_load(&cam->rt_reading_slot);

    uint32_t pick = cam->next_write_slot % TDC_PW_VIDEO_SLOTS;
    for (uint32_t tries = 0u; tries < TDC_PW_VIDEO_SLOTS; ++tries) {
        uint32_t cand = (pick + tries) % TDC_PW_VIDEO_SLOTS;
        if (cand != pub && cand != rdr) {
            pick = cand;
            break;
        }
    }
    cam->next_write_slot = (pick + 1u) % TDC_PW_VIDEO_SLOTS;

    TdcPwVideoSlot *slot = &cam->slots[pick];
    if (slot->capacity < size) {
        uint8_t *buf = (uint8_t *)realloc(slot->pixels, size);
        if (buf == NULL) {
            return NULL;
        }
        slot->pixels = buf;
        slot->capacity = size;
    }
    *out_slot_idx = pick;
    return slot->pixels;
}

bool tdc_outputs_commit_video_slot(TdcOutputManager *mgr,
                                   uint32_t slot_idx,
                                   size_t size,
                                   uint32_t width,
                                   uint32_t height,
                                   TdcSlateFormat fmt,
                                   TdcGeneration session_gen,
                                   TdcGeneration video_epoch,
                                   uint64_t sequence,
                                   uint64_t pts_ns)
{
    if (mgr == NULL || slot_idx >= TDC_PW_VIDEO_SLOTS || size == 0u) {
        return false;
    }
    TdcPwCamera *cam = &mgr->camera;
    TdcPwVideoSlot *slot = &cam->slots[slot_idx];
    if (slot->pixels == NULL || slot->capacity < size) {
        return false;
    }
    slot->size = size;
    slot->width = width;
    slot->height = height;
    slot->fmt = fmt;
    slot->session_gen = session_gen;
    slot->video_epoch = video_epoch;
    slot->sequence = sequence;
    slot->pts_ns = (pts_ns != 0u) ? pts_ns : tdc_clock_monotonic_ns();

    atomic_store(&cam->published_slot, slot_idx);
    if (atomic_load_explicit(&cam->streaming, memory_order_acquire)
        && cam->frame_event != NULL && mgr->loop != NULL) {
        (void)pw_loop_signal_event(pw_thread_loop_get_loop(mgr->loop), cam->frame_event);
    }
    return true;
}

bool tdc_outputs_publish_video_frame(TdcOutputManager *mgr,
                                     const uint8_t *pixels,
                                     size_t size,
                                     uint32_t width,
                                     uint32_t height,
                                     TdcSlateFormat fmt,
                                     TdcGeneration session_gen,
                                     TdcGeneration video_epoch,
                                     uint64_t sequence)
{
    if (mgr == NULL || pixels == NULL || size == 0u) {
        return false;
    }
    uint32_t slot_idx = 0u;
    uint8_t *dst = tdc_outputs_begin_video_slot(mgr, size, &slot_idx);
    if (dst == NULL) {
        return false;
    }
    memcpy(dst, pixels, size);
    return tdc_outputs_commit_video_slot(mgr, slot_idx, size, width, height, fmt,
                                         session_gen, video_epoch, sequence,
                                         tdc_clock_monotonic_ns());
}

uint32_t tdc_outputs_push_audio_pcm(TdcOutputManager *mgr,
                                    const int16_t *pcm,
                                    uint32_t sample_count,
                                    uint64_t now_ns)
{
    if (mgr == NULL || pcm == NULL || sample_count == 0u) {
        return 0u;
    }
    return tdc_audio_ring_push(&mgr->mic.ring, pcm, sample_count, now_ns);
}

bool tdc_outputs_get_camera_status(TdcOutputManager *mgr,
                                   TdcNodeId *out_node_id,
                                   TdcPwRegState *out_reg,
                                   TdcPwActivityState *out_act,
                                   uint64_t *out_slates,
                                   uint64_t *out_live)
{
    if (mgr == NULL || mgr->loop == NULL) {
        return false;
    }
    pw_thread_loop_lock(mgr->loop);
    if (out_node_id != NULL) {
        *out_node_id = mgr->camera.node_id;
    }
    if (out_reg != NULL) {
        *out_reg = mgr->camera.reg_state;
    }
    if (out_act != NULL) {
        *out_act = mgr->camera.act_state;
    }
    pw_thread_loop_unlock(mgr->loop);

    if (out_slates != NULL) {
        *out_slates = atomic_load_explicit(&mgr->camera.slates_published, memory_order_relaxed);
    }
    if (out_live != NULL) {
        *out_live = atomic_load_explicit(&mgr->camera.live_published, memory_order_relaxed);
    }
    return true;
}

bool tdc_outputs_get_mic_status(TdcOutputManager *mgr,
                                TdcNodeId *out_node_id,
                                TdcPwRegState *out_reg,
                                TdcPwActivityState *out_act,
                                uint64_t *out_live_bufs,
                                uint64_t *out_silence_bufs)
{
    if (mgr == NULL || mgr->loop == NULL) {
        return false;
    }
    pw_thread_loop_lock(mgr->loop);
    if (out_node_id != NULL) {
        *out_node_id = mgr->mic.node_id;
    }
    if (out_reg != NULL) {
        *out_reg = mgr->mic.reg_state;
    }
    if (out_act != NULL) {
        *out_act = mgr->mic.act_state;
    }
    pw_thread_loop_unlock(mgr->loop);

    if (out_live_bufs != NULL) {
        *out_live_bufs = atomic_load_explicit(&mgr->mic.live_buffers, memory_order_relaxed);
    }
    if (out_silence_bufs != NULL) {
        *out_silence_bufs = atomic_load_explicit(&mgr->mic.silence_buffers, memory_order_relaxed);
    }
    return true;
}
