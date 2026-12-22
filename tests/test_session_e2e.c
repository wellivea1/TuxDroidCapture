#define _GNU_SOURCE

#include "export_stream.h"
#include "platform_internal.h"
#include "pw_internal.h"
#include "pw_receiver.h"
#include "session.h"
#include "tdc/composition.h"
#include "tdc/preview.h"
#include "tdc/profiles.h"

#include <libavcodec/avcodec.h>
#include <libavutil/opt.h>

#include <assert.h>
#include <poll.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

typedef struct SessionEvents {
    _Atomic uint32_t started;
    _Atomic uint32_t video_frames;
    _Atomic uint32_t pcm_packets;
    _Atomic uint32_t heartbeats;
    _Atomic uint32_t stopped;
} SessionEvents;

static void on_session_ev(const TdcEvent *ev, void *user_data)
{
    SessionEvents *se = (SessionEvents *)user_data;
    if (ev == NULL || se == NULL) return;
    switch (ev->kind) {
    case TDC_EVENT_SESSION_STARTED:   atomic_fetch_add(&se->started, 1u); break;
    /* Reports are sparse. The sequence still counts every published frame. */
    case TDC_EVENT_VIDEO_FRAME_READY:
        atomic_store(&se->video_frames, (uint32_t)ev->data.video_frame.frame_sequence);
        break;
    case TDC_EVENT_PCM_RECEIVED:      atomic_fetch_add(&se->pcm_packets, 1u); break;
    case TDC_EVENT_SESSION_HEARTBEAT: atomic_fetch_add(&se->heartbeats, 1u); break;
    case TDC_EVENT_SESSION_STOPPED:   atomic_fetch_add(&se->stopped, 1u); break;
    default: break;
    }
}

typedef struct PreviewCheck {
    TdcPreviewMailbox *mailbox;
    _Atomic uint32_t shared, unfinished;
} PreviewCheck;

/* GTK draws right after this. A picture the GPU is still composing would
 * miss that refresh. Runs on the render thread, like the app's own hook. */
static void on_preview(void *user_data)
{
    PreviewCheck *check = user_data;
    TdcPreviewToken token = { .session_gen = 1u, .video_epoch = 1u, .preview_vis_gen = 1u };
    TdcPreviewFrame *frame = tdc_preview_mailbox_acquire(check->mailbox, token);
    if (frame == NULL) return;
    const TdcPreviewFrameDesc *desc = tdc_preview_frame_desc(frame);
    if (desc->kind == TDC_PREVIEW_KIND_DMABUF) {
        struct pollfd done = { .fd = desc->payload.dmabuf.acquire_sync_fd, .events = POLLIN };
        atomic_fetch_add(&check->shared, 1u);
        if (done.fd >= 0 && poll(&done, 1, 0) != 1) atomic_fetch_add(&check->unfinished, 1u);
    }
    tdc_preview_frame_unref(frame);
}

int main(int argc, char **argv)
{
    bool delay = argc > 2 && strcmp(argv[2], "--delay") == 0;
    bool preview = argc > 2 && strcmp(argv[2], "--preview") == 0;
    const char *shader_dir = (argc > 1) ? argv[1] : NULL;
    const AVCodec *enc = avcodec_find_encoder(AV_CODEC_ID_H264);
    if (enc == NULL) {
        puts("SKIP: No H.264 encoder available for synthetic E2E stream");
        return 77;
    }

    /* 1. Start live PipeWire virtual outputs (tuxdroid.camera + tuxdroid.microphone). */
    TdcOutputConfig ocfg;
    memset(&ocfg, 0, sizeof(ocfg));
    ocfg.preferred_video.width = 640u;
    ocfg.preferred_video.height = 360u;
    ocfg.preferred_video.fps = 30u;

    TdcOutputManager *outputs = tdc_outputs_create(&ocfg, NULL, NULL);
    if (outputs == NULL) {
        puts("SKIP: No reachable PipeWire daemon");
        return 77;
    }

    TdcNodeId cam_id = TDC_NODE_ID_INVALID, mic_id = TDC_NODE_ID_INVALID;
    TdcPwRegState cam_reg = TDC_PW_REG_UNAVAILABLE, mic_reg = TDC_PW_REG_UNAVAILABLE;
    for (int i = 0; i < 60; ++i) {
        tdc_outputs_get_camera_status(outputs, &cam_id, &cam_reg, NULL, NULL, NULL);
        tdc_outputs_get_mic_status(outputs, &mic_id, &mic_reg, NULL, NULL, NULL);
        if (cam_reg == TDC_PW_REG_REGISTERED && mic_reg == TDC_PW_REG_REGISTERED) break;
        usleep(50000);
    }
    assert(cam_reg == TDC_PW_REG_REGISTERED && mic_reg == TDC_PW_REG_REGISTERED);

    TdcPwReceiver *vrx = tdc_pw_receiver_start_video(TDC_PW_CAMERA_NODE_NAME);
    TdcPwReceiver *arx = tdc_pw_receiver_start_audio(TDC_PW_MIC_NODE_NAME);
    assert(vrx != NULL && arx != NULL);

    /* Wait for video format negotiation (640x360 NV12) and initial Stopped slate. */
    TdcPwVideoRxStats vstats;
    memset(&vstats, 0, sizeof(vstats));
    for (int i = 0; i < 80; ++i) {
        tdc_pw_receiver_video_stats(vrx, &vstats);
        if (vstats.has_format && vstats.frames_received >= 2u) break;
        usleep(50000);
    }
    assert(vstats.has_format && vstats.frames_received >= 2u);
    assert(vstats.last_luma_mean < 90.0); /* Neutral dark Stopped slate */

    /* 2. Start real TdcMediaSession fed over an AF_UNIX socketpair. */
    int sv[2] = {-1, -1};
    assert(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) == 0);

    static PreviewCheck check;
    TdcPreviewMailbox *mailbox = tdc_preview_mailbox_create(preview ? on_preview : NULL, &check);
    assert(mailbox != NULL);
    check.mailbox = mailbox;

    TdcLaunchPlan plan;
    memset(&plan, 0, sizeof(plan));
    plan.token.session_gen = 1u;
    plan.start_options.pacing = TDC_PACING_MINIMUM;
    tdc_capture_profile_defaults(TDC_SOURCE_CAMERA, &plan.profile.requested);
    plan.profile.requested.audio_source = TDC_AUDIO_PHONE_MIC;

    TdcComposition comp;
    tdc_composition_defaults(&comp);

    SessionEvents se;
    memset(&se, 0, sizeof(se));
    TdcMediaSessionDeps deps = {
        .outputs = outputs,
        .preview_mailbox = mailbox,
        .v4l2_sink = NULL,
        .on_event = on_session_ev,
        .event_user_data = &se,
        .scrcpy_exe = NULL,
        .scrcpy_server_path = NULL,
        .adb_exe = NULL,
        .shader_dir = shader_dir,
        .allow_vaapi = false,
        .prefer_dmabuf_preview = preview,
        .output_width = vstats.width,
        .output_height = vstats.height,
    };

    if (delay)
        atomic_store(&outputs->mic.mix.offset, -115);
    TdcMediaSession *sess = tdc_media_session_start_fd(&plan, &comp, &deps, sv[0]);
    assert(sess != NULL);

    /* 3. Stream Export Protocol v4: OPEN(video) + OPEN(audio) + 16 bright H.264 frames + 440Hz PCM + HEARTBEAT. */
    uint32_t seq = 1u;
    TdcWireHeader open_v = {
        .magic = TDC_EXPORT_MAGIC, .version = TDC_EXPORT_VERSION,
        .type = TDC_WIRE_MSG_OPEN, .stream = TDC_WIRE_STREAM_VIDEO,
        .codec = TDC_WIRE_CODEC_H264, .width = 320u, .height = 180u,
        .sequence = seq++,
    };
    assert(tdc_export_write_packet(sv[1], &open_v, NULL) == TDC_OK);

    TdcWireHeader open_a = {
        .magic = TDC_EXPORT_MAGIC, .version = TDC_EXPORT_VERSION,
        .type = TDC_WIRE_MSG_OPEN, .stream = TDC_WIRE_STREAM_AUDIO,
        .codec = TDC_WIRE_CODEC_PCM_S16LE, .sample_rate = 48000u, .channels = 2u,
        .sequence = seq++,
    };
    assert(tdc_export_write_packet(sv[1], &open_a, NULL) == TDC_OK);

    AVCodecContext *ectx = avcodec_alloc_context3(enc);
    ectx->width = 320;
    ectx->height = 180;
    ectx->time_base = (AVRational){1, 30};
    ectx->framerate = (AVRational){30, 1};
    ectx->pix_fmt = AV_PIX_FMT_YUV420P;
    ectx->gop_size = 10;
    ectx->max_b_frames = 0;
    (void)av_opt_set(ectx->priv_data, "tune", "zerolatency", 0);
    assert(avcodec_open2(ectx, enc, NULL) == 0);

    AVFrame *f = av_frame_alloc();
    f->format = AV_PIX_FMT_YUV420P;
    f->width = 320;
    f->height = 180;
    assert(av_frame_get_buffer(f, 0) == 0);
    AVPacket *pkt = av_packet_alloc();

    int16_t pcm[960 * 2];
    for (int i = 0; i < 960; ++i) {
        int16_t v = (int16_t)(sin(6.2831853 * 440.0 * (double)i / 48000.0) * 20000.0);
        pcm[2 * i] = v;
        pcm[2 * i + 1] = v;
    }

    /* Reports come at most every 50 ms, so send many more frames than are checked. */
    for (int i = 0; i < 16; ++i) {
        /* Bright white/light-grey source frame (Y=220) to contrast sharply against Stopped slate (Y~40). */
        memset(f->data[0], 220, (size_t)f->linesize[0] * 180u);
        memset(f->data[1], 128, (size_t)f->linesize[1] * 90u);
        memset(f->data[2], 128, (size_t)f->linesize[2] * 90u);
        f->pts = (int64_t)i * 33333LL;
        assert(avcodec_send_frame(ectx, f) == 0);
        while (avcodec_receive_packet(ectx, pkt) == 0) {
            TdcWireHeader vh = {
                .magic = TDC_EXPORT_MAGIC, .version = TDC_EXPORT_VERSION,
                .type = TDC_WIRE_MSG_PACKET, .stream = TDC_WIRE_STREAM_VIDEO,
                .codec = TDC_WIRE_CODEC_H264, .width = 320u, .height = 180u,
                .flags = ((pkt->flags & AV_PKT_FLAG_KEY) != 0) ? TDC_WIRE_FLAG_KEYFRAME : 0u,
                .size = (uint32_t)pkt->size, .sequence = seq++, .pts_us = pkt->pts,
            };
            assert(tdc_export_write_packet(sv[1], &vh, pkt->data) == TDC_OK);
            av_packet_unref(pkt);
        }

        TdcWireHeader ah = {
            .magic = TDC_EXPORT_MAGIC, .version = TDC_EXPORT_VERSION,
            .type = TDC_WIRE_MSG_PACKET, .stream = TDC_WIRE_STREAM_AUDIO,
            .codec = TDC_WIRE_CODEC_PCM_S16LE, .sample_rate = 48000u, .channels = 2u,
            .size = (uint32_t)sizeof(pcm), .sequence = seq++, .pts_us = (int64_t)i * 20000LL,
        };
        assert(tdc_export_write_packet(sv[1], &ah, (const uint8_t *)pcm) == TDC_OK);
        usleep(25000);
    }

    TdcWireHeader hb = {
        .magic = TDC_EXPORT_MAGIC, .version = TDC_EXPORT_VERSION,
        .type = TDC_WIRE_MSG_HEARTBEAT, .stream = TDC_WIRE_STREAM_VIDEO,
        .codec = TDC_WIRE_CODEC_NONE, .sequence = seq++,
    };
    assert(tdc_export_write_packet(sv[1], &hb, NULL) == TDC_OK);

    /* Wait for decoded bright video & live 440 Hz audio to arrive at independent PipeWire receivers! */
    TdcPwAudioRxStats astats;
    memset(&astats, 0, sizeof(astats));
    for (int i = 0; i < 60; ++i) {
        tdc_pw_receiver_video_stats(vrx, &vstats);
        tdc_pw_receiver_audio_stats(arx, &astats);
        if (vstats.last_luma_mean > 170.0
            && astats.nonzero_buffers > 0u
            && atomic_load(&se.heartbeats) >= 1u) {
            break;
        }
        usleep(40000);
    }

    printf("E2E Session: started=%u vframes=%u pcm=%u hb=%u | PW video luma=%.1f | PW audio nonzero=%llu max=%d\n",
           atomic_load(&se.started), atomic_load(&se.video_frames),
           atomic_load(&se.pcm_packets), atomic_load(&se.heartbeats),
           vstats.last_luma_mean,
           (unsigned long long)astats.nonzero_buffers,
           (int)astats.last_buffer_max_abs);

    assert(atomic_load(&se.started) == 1u);
    assert(atomic_load(&se.video_frames) >= 4u);
    assert(atomic_load(&se.pcm_packets) >= 4u);
    assert(atomic_load(&se.heartbeats) == 1u);
    assert(vstats.last_luma_mean > 170.0);
    assert(astats.nonzero_buffers > 0u);

    /* Verify GTK4 preview mailbox ALSO received a valid generation-fenced BGRA frame! */
    TdcPreviewToken ptok = { .session_gen = 1u, .video_epoch = 1u, .preview_vis_gen = 1u };
    TdcPreviewFrame *pf = tdc_preview_mailbox_acquire(mailbox, ptok);
    assert(pf != NULL);
    const TdcPreviewFrameDesc *pdesc = tdc_preview_frame_desc(pf);
    assert(pdesc->size.width == vstats.width && pdesc->size.height == vstats.height);
    if (pdesc->kind == TDC_PREVIEW_KIND_CPU_BGRA)
        assert(pdesc->payload.cpu.pixels[1] > 180u); /* Bright preview pixel */
    if (preview)
        printf("Previews shared with the GPU: %u, unfinished: %u\n",
               atomic_load(&check.shared), atomic_load(&check.unfinished));
    assert(atomic_load(&check.unfinished) == 0u);
    tdc_preview_frame_unref(pf);

    /* 4. Synchronous Stop invalidation: gates preview mailbox + PipeWire outputs immediately! */
    tdc_media_session_revoke_video(sess);
    tdc_preview_mailbox_invalidate(mailbox, 2u, 2u, 2u);
    tdc_outputs_set_video_gate(outputs, 2u, 2u, TDC_VIDEO_CONTENT_STOPPED_SLATE);
    tdc_outputs_set_audio_gate(outputs, false, false);

    assert(tdc_preview_mailbox_acquire(mailbox, ptok) == NULL); /* Old token fenced immediately */

    if (delay) {
        /* An already scheduled frame must not restore the old live gate. */
        usleep(160000);
        assert(atomic_load(&outputs->camera.gate_session_gen) == 2u);
        assert(atomic_load(&outputs->camera.gate_content_state) == TDC_VIDEO_CONTENT_STOPPED_SLATE);
    }
    TdcWireHeader close_msg = {
        .magic = TDC_EXPORT_MAGIC, .version = TDC_EXPORT_VERSION,
        .type = TDC_WIRE_MSG_CLOSE, .stream = TDC_WIRE_STREAM_VIDEO,
        .codec = TDC_WIRE_CODEC_NONE, .sequence = seq++,
    };
    (void)tdc_export_write_packet(sv[1], &close_msg, NULL);
    close(sv[1]);

    tdc_media_session_stop_and_destroy(sess);
    assert(atomic_load(&se.stopped) == 1u);

    av_packet_free(&pkt);
    av_frame_free(&f);
    avcodec_free_context(&ectx);
    tdc_preview_mailbox_destroy(mailbox);
    tdc_pw_receiver_stop(vrx);
    tdc_pw_receiver_stop(arx);
    tdc_outputs_destroy(outputs);

    puts("test_session_e2e: PASS");
    return 0;
}
