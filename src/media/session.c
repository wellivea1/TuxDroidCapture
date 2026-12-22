#define _GNU_SOURCE

#include "session.h"
#include "audio_pipe.h"
#include "av_clock.h"
#include "cpu_renderer.h"
#include "decoder.h"
#include "export_stream.h"
#include "platform_internal.h"
#include "process.h"
#include "scrcpy_argv.h"
#include "slate.h"
#include "vk_renderer.h"

#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

struct TdcMediaSession {
    TdcLaunchPlan       plan;
    TdcMediaSessionDeps deps;

    int                 export_fd;
    bool                has_child;
    TdcProcess          child;

    pthread_t           thread;
    bool                thread_started;
    volatile int        cancel_flag;

    pthread_mutex_t     live_mu;
    TdcComposition      composition;
    bool                preview_active;
    TdcGeneration       preview_vis_gen;
    TdcSize             preview_canvas;

    TdcGeneration       video_epoch;
    uint64_t            video_seq;
    uint64_t            event_seq;

    /* Scratch buffers & dedicated single-owner Vulkan GPU renderer on session thread */
    TdcVkRenderer      *vk_renderer;
    TdcDiagRenderPath   render_path;
    char                shader_dir_copy[TDC_PATH_MAX];
    uint8_t            *out_bgra;
    size_t              out_bgra_cap;
    uint8_t            *out_nv12;
    size_t              out_nv12_cap;
    int                 timer_fd;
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
    ev.sequence = ++s->event_seq;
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

typedef struct RenderCtx {
    TdcMediaSession *s;
    TdcAvClock      *clk;
    uint64_t         packet_arrival_us;
} RenderCtx;

static void on_session_decoded_frame(const TdcDecodedFrame *frame, void *userdata)
{
    RenderCtx *rctx = (RenderCtx *)userdata;
    TdcMediaSession *s = rctx->s;
    if (s->cancel_flag != 0) {
        return;
    }

    /* 1. Presentation pacing via stable-anchor av_clock + CLOCK_MONOTONIC timerfd. */
    bool late = false;
    uint64_t target_us = tdc_av_clock_schedule_video(rctx->clk,
                                                     frame->pts_us,
                                                     rctx->packet_arrival_us,
                                                     &late);
    uint64_t now_us = tdc_clock_monotonic_ns() / 1000ULL;
    if (target_us > now_us + 500ULL && s->timer_fd >= 0 && s->cancel_flag == 0) {
        /* Cap wait to 100 ms safety bound so stop stays responsive. */
        uint64_t capped = (target_us > now_us + 100000ULL) ? (now_us + 100000ULL) : target_us;
        (void)tdc_timerfd_wait_until_us(s->timer_fd, capped);
    }
    if (s->cancel_flag != 0) {
        return;
    }

    /* Snapshot live composition + preview visibility safely. */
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

    uint32_t out_w = (s->deps.output_width >= 16u) ? (s->deps.output_width & ~1u) : 1280u;
    uint32_t out_h = (s->deps.output_height >= 16u) ? (s->deps.output_height & ~1u) : 720u;

    size_t bgra_bytes = (size_t)out_w * (size_t)out_h * 4u;
    size_t nv12_bytes = tdc_slate_buffer_size(out_w, out_h, TDC_SLATE_FMT_NV12);
    if (s->out_bgra_cap < bgra_bytes) {
        uint8_t *nb = (uint8_t *)realloc(s->out_bgra, bgra_bytes);
        if (nb == NULL) return;
        s->out_bgra = nb;
        s->out_bgra_cap = bgra_bytes;
    }
    if (s->out_nv12_cap < nv12_bytes) {
        uint8_t *nb = (uint8_t *)realloc(s->out_nv12, nv12_bytes);
        if (nb == NULL) return;
        s->out_nv12 = nb;
        s->out_nv12_cap = nv12_bytes;
    }

    TdcCpuSourceFrame src = {
        .width = frame->width,
        .height = frame->height,
        .format = frame->format,
        .data = frame->data,
        .size = frame->size,
    };

    s->video_seq++;

    /* 2. Compose & publish to PipeWire camera + optional V4L2 sink.
     * Prefer single-owner Vulkan GPU 4-scaler + GPU NV12 packing; fall back to CPU cleanly. */
    bool out_ok = false;
    if (s->vk_renderer != NULL && tdc_vk_renderer_shaders_ready(s->vk_renderer)) {
        out_ok = tdc_vk_renderer_compose(s->vk_renderer, &src, &comp, TDC_COMPOSITION_OUTPUT,
                                         out_w, out_h,
                                         s->out_bgra, s->out_bgra_cap,
                                         s->out_nv12, s->out_nv12_cap);
        if (out_ok) {
            s->render_path = TDC_DIAG_RENDER_VULKAN;
        }
    }
    if (!out_ok) {
        s->render_path = TDC_DIAG_RENDER_CPU;
        out_ok = tdc_cpu_compose_output(&src, &comp, out_w, out_h, TDC_SLATE_FMT_NV12,
                                        s->out_bgra, s->out_bgra_cap,
                                        s->out_nv12, s->out_nv12_cap);
    }

    if (out_ok) {
        if (s->deps.outputs != NULL) {
            tdc_outputs_set_video_gate(s->deps.outputs,
                                       s->plan.token.session_gen,
                                       s->video_epoch,
                                       TDC_VIDEO_CONTENT_LIVE_FRAME);
            (void)tdc_outputs_publish_video_frame(s->deps.outputs,
                                                  s->out_nv12, nv12_bytes,
                                                  out_w, out_h,
                                                  TDC_SLATE_FMT_NV12,
                                                  s->plan.token.session_gen,
                                                  s->video_epoch,
                                                  s->video_seq);
        }
        if (s->deps.v4l2_sink != NULL) {
            (void)tdc_v4l2_sink_write_frame(s->deps.v4l2_sink,
                                            s->out_nv12, nv12_bytes,
                                            TDC_SLATE_FMT_NV12);
        }
    }

    /* 3. Compose & publish to GTK4 preview mailbox ONLY if preview consumer is active. */
    if (prev_active && s->deps.preview_mailbox != NULL) {
        uint32_t pw = (prev_canvas.width >= 16u) ? (prev_canvas.width & ~1u) : out_w;
        uint32_t ph = (prev_canvas.height >= 16u) ? (prev_canvas.height & ~1u) : out_h;
        size_t pbytes = (size_t)pw * (size_t)ph * 4u;
        uint8_t *ppix = (uint8_t *)malloc(pbytes);
        if (ppix != NULL) {
            bool ok = false;
            if (out_ok && pw == out_w && ph == out_h && comp.preview_scaler == comp.output_scaler) {
                memcpy(ppix, s->out_bgra, pbytes);
                ok = true;
            } else if (s->vk_renderer != NULL && tdc_vk_renderer_shaders_ready(s->vk_renderer)) {
                ok = tdc_vk_renderer_compose(s->vk_renderer, &src, &comp, TDC_COMPOSITION_PREVIEW,
                                             pw, ph, ppix, pbytes, NULL, 0u);
            }
            if (!ok) {
                ok = tdc_cpu_compose_bgra(&src, &comp, TDC_COMPOSITION_PREVIEW,
                                          pw, ph, ppix, pbytes);
            }
            if (ok) {
                TdcPreviewFrameDesc desc;
                memset(&desc, 0, sizeof(desc));
                desc.kind = TDC_PREVIEW_KIND_CPU_BGRA;
                desc.path = TDC_DIAG_PREVIEW_MEMORY;
                desc.token.session_gen = s->plan.token.session_gen;
                desc.token.video_epoch = s->video_epoch;
                desc.token.composition_rev = comp.composition_rev;
                desc.token.preview_vis_gen = prev_vis_gen;
                desc.frame_sequence = s->video_seq;
                desc.size.width = pw;
                desc.size.height = ph;
                desc.ready_at_us = tdc_clock_monotonic_ns() / 1000ULL;
                desc.payload.cpu.pixels = ppix;
                desc.payload.cpu.stride = pw * 4u;
                desc.payload.cpu.bytes = pbytes;

                TdcPreviewFrame *pf = tdc_preview_frame_create(&desc, free_preview_pixels, ppix);
                if (pf != NULL) {
                    (void)tdc_preview_mailbox_publish(s->deps.preview_mailbox, pf);
                    tdc_preview_frame_unref(pf);
                } else {
                    free(ppix);
                }
            } else {
                free(ppix);
            }
        }
    }

    /* 4. Emit metadata-only video frame report to controller. */
    TdcEventData ed;
    memset(&ed, 0, sizeof(ed));
    ed.video_frame.video_epoch = s->video_epoch;
    ed.video_frame.frame_sequence = s->video_seq;
    ed.video_frame.source_pts_us = frame->pts_us;
    ed.video_frame.received_at_us = rctx->packet_arrival_us;
    ed.video_frame.ready_at_us = tdc_clock_monotonic_ns() / 1000ULL;
    ed.video_frame.source_size.width = frame->width;
    ed.video_frame.source_size.height = frame->height;
    ed.video_frame.keyframe = frame->keyframe;
    session_emit(s, TDC_EVENT_VIDEO_FRAME_READY, TDC_ORIGIN_VIDEO_PIPELINE, TDC_OK, &ed);
}

static void *session_thread_main(void *arg)
{
    TdcMediaSession *s = (TdcMediaSession *)arg;

    TdcExportReader reader;
    tdc_export_reader_init(&reader, s->export_fd);

    TdcAvClock av_clk;
    tdc_av_clock_init(&av_clk, s->plan.start_options.pacing);

    TdcVideoDecoder *vdec = NULL;
    TdcAudioPipe *apipe = NULL;
    bool session_started_emitted = false;
    bool audio_active = false;
    TdcError stop_err = TDC_OK;

    /* Create single-owner Vulkan GPU renderer exclusively on this session thread. */
    s->render_path = TDC_DIAG_RENDER_CPU;
    if (s->shader_dir_copy[0] != '\0') {
        TdcVkCapabilities vk_caps;
        s->vk_renderer = tdc_vk_renderer_create(s->shader_dir_copy, &vk_caps);
        if (s->vk_renderer != NULL && tdc_vk_renderer_shaders_ready(s->vk_renderer)) {
            s->render_path = TDC_DIAG_RENDER_VULKAN;
        }
    }

    s->video_epoch = (s->deps.initial_video_epoch != TDC_GENERATION_NONE)
                         ? s->deps.initial_video_epoch
                         : UINT64_C(1);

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
                s->video_epoch++;
                if (vdec != NULL) {
                    tdc_video_decoder_request_keyframe(vdec);
                }
                if (s->deps.outputs != NULL) {
                    tdc_outputs_set_video_gate(s->deps.outputs,
                                               s->plan.token.session_gen,
                                               s->video_epoch,
                                               TDC_VIDEO_CONTENT_RECONFIGURING_SLATE);
                }
                TdcEventData ed;
                memset(&ed, 0, sizeof(ed));
                ed.video_epoch.video_epoch = s->video_epoch;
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
                if (vdec != NULL) {
                    tdc_video_decoder_destroy(vdec);
                    vdec = NULL;
                    s->video_epoch++;
                }
                TdcDecoderConfig dcfg = {
                    .codec = (TdcWireCodec)hdr.codec,
                    .allow_vaapi = s->deps.allow_vaapi,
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
                                               s->video_epoch,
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
                    ed.session_started.video_epoch = s->video_epoch;
                    ed.session_started.initial_size.width = hdr.width;
                    ed.session_started.initial_size.height = hdr.height;
                    ed.session_started.video_enabled = true;
                    ed.session_started.audio_enabled =
                        (s->plan.profile.requested.audio_source == TDC_AUDIO_PHONE_MIC);
                    session_emit(s, TDC_EVENT_SESSION_STARTED, TDC_ORIGIN_SESSION, TDC_OK, &ed);
                } else {
                    TdcEventData ed;
                    memset(&ed, 0, sizeof(ed));
                    ed.video_epoch.video_epoch = s->video_epoch;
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
                RenderCtx rctx = { .s = s, .clk = &av_clk, .packet_arrival_us = now_us };
                (void)tdc_video_decoder_decode(vdec, payload, hdr.size, hdr.pts_us, kf,
                                               on_session_decoded_frame, &rctx);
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
                    double comp_ppm = tdc_av_clock_update_audio(&av_clk, hdr.pts_us, playout_us);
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
    if (s->vk_renderer != NULL) {
        tdc_vk_renderer_destroy(s->vk_renderer);
        s->vk_renderer = NULL;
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
    s->timer_fd = tdc_timerfd_create_monotonic();
    if (initial_comp != NULL) {
        s->composition = *initial_comp;
    } else {
        tdc_composition_defaults(&s->composition);
    }
    s->preview_active = true;
    s->preview_vis_gen = 1u;
    s->preview_canvas.width = (deps->output_width >= 16u) ? deps->output_width : 1280u;
    s->preview_canvas.height = (deps->output_height >= 16u) ? deps->output_height : 720u;

    if (pthread_mutex_init(&s->live_mu, NULL) != 0) {
        if (s->timer_fd >= 0) close(s->timer_fd);
        close(export_fd);
        free(s);
        return NULL;
    }

    if (pthread_create(&s->thread, NULL, session_thread_main, s) != 0) {
        pthread_mutex_destroy(&s->live_mu);
        if (s->timer_fd >= 0) close(s->timer_fd);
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
    session->cancel_flag = 1;
    if (session->export_fd >= 0) {
        (void)shutdown(session->export_fd, SHUT_RDWR);
    }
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
    if (session->timer_fd >= 0) {
        close(session->timer_fd);
        session->timer_fd = -1;
    }
    pthread_mutex_destroy(&session->live_mu);
    free(session->out_bgra);
    free(session->out_nv12);
    free(session);
}
