#ifndef TDC_PW_INTERNAL_H
#define TDC_PW_INTERNAL_H

#include "tdc/outputs.h"
#include "audio_ring.h"
#include "mixer.h"
#include "slate.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

/* PipeWire/SPA headers use GNU statement expressions; suppress -Wpedantic only around them. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#include <pipewire/pipewire.h>
#include <spa/buffer/meta.h>
#include <spa/param/audio/format-utils.h>
#include <spa/param/latency-utils.h>
#include <spa/param/video/format-utils.h>
#include <spa/param/props.h>
#include <spa/pod/builder.h>
#include <spa/utils/result.h>
#pragma GCC diagnostic pop

#define TDC_PW_CAMERA_DEFAULT_W   1280u
#define TDC_PW_CAMERA_DEFAULT_H   720u
#define TDC_PW_CAMERA_DEFAULT_FPS 30u
#define TDC_PW_VIDEO_SLOTS        3u
#define TDC_PW_MIC_RATE           48000u
#define TDC_PW_MIC_CHANNELS       2u

typedef struct TdcPwVideoSlot {
    uint8_t       *pixels;
    size_t         capacity;
    size_t         size;
    uint32_t       width;
    uint32_t       height;
    TdcSlateFormat fmt;
    TdcGeneration  session_gen;
    TdcGeneration  video_epoch;
    uint64_t       sequence;
    uint64_t       pts_ns;
} TdcPwVideoSlot;

typedef struct TdcPwCamera {
    struct TdcOutputManager *mgr;
    struct pw_stream        *stream;
    struct spa_hook          stream_listener;
    struct spa_source       *timer;
    struct spa_source       *frame_event;
    _Atomic bool             streaming;
    bool                     preference_pending;

    /* Negotiated format (updated under pw_thread_loop lock). */
    bool                     has_format;
    uint32_t                 spa_format;
    TdcSlateFormat           slate_fmt;
    TdcDiagVideoFormat       diag_fmt;
    uint32_t                 width;
    uint32_t                 height;
    uint32_t                 fps_num;
    uint32_t                 fps_den;
    uint32_t                 stride;
    size_t                   frame_bytes;
    TdcGeneration            negotiated_format_gen;
    TdcNodeId                node_id;
    TdcPwRegState            reg_state;
    TdcPwActivityState       act_state;
    uint64_t                 meta_seq;

    /* Lock-free seqlock mirror of negotiated format for render thread queries. */
    _Atomic uint32_t         neg_seq;
    _Atomic uint32_t         neg_has_format;
    _Atomic uint32_t         neg_width;
    _Atomic uint32_t         neg_height;
    _Atomic uint32_t         neg_slate_fmt;
    _Atomic uint32_t         neg_fps_num;
    _Atomic uint32_t         neg_fps_den;

    /* Pre-rendered immutable slates (swapped only under pw_thread_loop lock
     * when stream format changes; read lock-free in RT on_process). */
    uint8_t                 *slate_stopped;
    uint8_t                 *slate_reconfig;
    size_t                   slate_bytes;

    /* Triple-buffered live frame handoff (non-RT producer -> RT on_process). */
    TdcPwVideoSlot           slots[TDC_PW_VIDEO_SLOTS];
    _Atomic uint32_t         published_slot; /* index 0..2 or UINT32_MAX if none */
    _Atomic uint32_t         rt_reading_slot;
    uint32_t                 next_write_slot;

    /* Atomic video publication eligibility gate (updated synchronously on Stop). */
    _Atomic TdcGeneration    gate_session_gen;
    _Atomic TdcGeneration    gate_video_epoch;
    _Atomic uint32_t         gate_content_state; /* TdcVideoContentState */

    /* RT statistics (wait-free). */
    _Atomic uint64_t         frames_published;
    _Atomic uint64_t         slates_published;
    _Atomic uint64_t         live_published;
} TdcPwCamera;

typedef struct TdcPwMic {
    struct TdcOutputManager *mgr;
    struct pw_stream        *stream;
    struct spa_hook          stream_listener;

    bool                     has_format;
    uint32_t                 sample_rate;
    uint32_t                 channels;
    uint32_t                 quantum_frames;
    TdcGeneration            negotiated_format_gen;
    TdcNodeId                node_id;
    TdcPwRegState            reg_state;
    TdcPwActivityState       act_state;

    TdcAudioRing             ring;
    TdcMixer                 mix;

    _Atomic uint64_t         buffers_published;
    _Atomic uint64_t         live_buffers;
    _Atomic uint64_t         silence_buffers;
} TdcPwMic;

struct TdcOutputManager {
    TdcOutputConfig          cfg;
    TdcOutputEventFn         on_event;
    void                    *user_data;

    struct pw_thread_loop   *loop;
    struct pw_context       *context;
    struct pw_core          *core;
    struct spa_hook          core_listener;
    bool                     pw_connected;

    TdcPwCamera              camera;
    TdcPwMic                 mic;

    _Atomic uint64_t         event_seq;
};

/* Internal helpers across pw_*.c */
void tdc_pw_emit_node_event(struct TdcOutputManager *mgr, const TdcPwNodeReport *report);

bool tdc_pw_camera_init(struct TdcOutputManager *mgr);
void tdc_pw_camera_destroy(struct TdcOutputManager *mgr);

bool tdc_pw_mic_init(struct TdcOutputManager *mgr);
void tdc_pw_mic_destroy(struct TdcOutputManager *mgr);

/* Phase 2 / media-pipeline producer APIs (Agent A internal). */
bool tdc_outputs_camera_streaming(const TdcOutputManager *mgr);
void tdc_outputs_prefer_camera_format(TdcOutputManager *mgr, TdcPreferredOutputFormat pref);

/* Lock-free snapshot of the currently negotiated PipeWire camera format. */
bool tdc_outputs_get_camera_format(const TdcOutputManager *mgr,
                                   uint32_t *out_width,
                                   uint32_t *out_height,
                                   TdcSlateFormat *out_fmt,
                                   uint32_t *out_fps_num,
                                   uint32_t *out_fps_den);

/* Zero-extra-copy slot handoff (single producer thread -> lock-free RT consumer). */
uint8_t *tdc_outputs_begin_video_slot(TdcOutputManager *mgr,
                                      size_t size,
                                      uint32_t *out_slot_idx);

bool tdc_outputs_commit_video_slot(TdcOutputManager *mgr,
                                   uint32_t slot_idx,
                                   size_t size,
                                   uint32_t width,
                                   uint32_t height,
                                   TdcSlateFormat fmt,
                                   TdcGeneration session_gen,
                                   TdcGeneration video_epoch,
                                   uint64_t sequence,
                                   uint64_t pts_ns);

bool tdc_outputs_publish_video_frame(TdcOutputManager *mgr,
                                     const uint8_t *pixels,
                                     size_t size,
                                     uint32_t width,
                                     uint32_t height,
                                     TdcSlateFormat fmt,
                                     TdcGeneration session_gen,
                                     TdcGeneration video_epoch,
                                     uint64_t sequence);

uint32_t tdc_outputs_push_audio_pcm(TdcOutputManager *mgr,
                                    const int16_t *pcm,
                                    uint32_t sample_count,
                                    uint64_t now_ns);

/* Thread-safe diagnostics/test snapshots of PipeWire node IDs & counters. */
bool tdc_outputs_get_camera_status(TdcOutputManager *mgr,
                                   TdcNodeId *out_node_id,
                                   TdcPwRegState *out_reg,
                                   TdcPwActivityState *out_act,
                                   uint64_t *out_slates,
                                   uint64_t *out_live);

bool tdc_outputs_get_mic_status(TdcOutputManager *mgr,
                                TdcNodeId *out_node_id,
                                TdcPwRegState *out_reg,
                                TdcPwActivityState *out_act,
                                uint64_t *out_live_bufs,
                                uint64_t *out_silence_bufs);

#endif /* TDC_PW_INTERNAL_H */
