#define _GNU_SOURCE

#include "pw_internal.h"
#include "pw_receiver.h"
#include "platform_internal.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void sleep_ms(uint32_t ms)
{
    usleep(ms * 1000u);
}

static void make_bright_nv12_bars(uint8_t *dst, uint32_t w, uint32_t h)
{
    /* Distinct high-contrast color bars (bright Y=220/140/60) vs dark Stopped slate. */
    size_t y_size = (size_t)w * (size_t)h;
    for (uint32_t y = 0u; y < h; ++y) {
        for (uint32_t x = 0u; x < w; ++x) {
            uint8_t val = (x < w / 3u) ? 225u : ((x < (2u * w) / 3u) ? 160u : 210u);
            dst[(size_t)y * w + x] = val;
        }
    }
    memset(dst + y_size, 180, y_size / 2u);
}

static void push_sine_440hz(TdcOutputManager *mgr, uint32_t total_frames)
{
    int16_t buf[960 * 2]; /* 20 ms chunks @ 48 kHz stereo */
    uint32_t phase = 0u;
    const double two_pi = 6.28318530717958647692;
    while (total_frames > 0u) {
        uint32_t chunk = (total_frames > 960u) ? 960u : total_frames;
        for (uint32_t i = 0u; i < chunk; ++i) {
            double s = sin(two_pi * 440.0 * (double)(phase + i) / 48000.0);
            int16_t v = (int16_t)(s * 24000.0);
            buf[2u * i] = v;
            buf[2u * i + 1u] = v;
        }
        phase += chunk;
        total_frames -= chunk;
        tdc_outputs_push_audio_pcm(mgr, buf, chunk * 2u, tdc_clock_monotonic_ns());
        sleep_ms(12);
    }
}

static void on_pw_event(const TdcEvent *ev, void *user_data)
{
    uint32_t *count = (uint32_t *)user_data;
    if (ev != NULL && ev->kind == TDC_EVENT_PW_NODE_CHANGED && count != NULL) {
        (*count)++;
    }
}

int main(void)
{
    /* 1. Verify safe V4L2 sysfs probe (never touches physical webcams). */
    TdcV4l2Inventory v4l2_inv;
    assert(tdc_v4l2_probe_inventory(&v4l2_inv) == TDC_OK);
    assert(v4l2_inv.suggested_video_nr >= 10u);
    assert(strstr(v4l2_inv.suggested_modprobe, "exclusive_caps=1") != NULL);
    printf("V4L2 probe OK (module_available=%d, module_loaded=%d, loopback_count=%zu)\n",
           v4l2_inv.module_available ? 1 : 0,
           v4l2_inv.module_loaded ? 1 : 0,
           v4l2_inv.count);

    /* 2. Start PipeWire virtual outputs (tuxdroid.camera + tuxdroid.microphone). */
    TdcOutputConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.preferred_video.width = 1280u;
    cfg.preferred_video.height = 720u;
    cfg.preferred_video.fps = 30u;
    cfg.use_audio_source_virtual_class = false; /* Primary Audio/Source */

    uint32_t event_count = 0u;
    TdcOutputManager *mgr = tdc_outputs_create(&cfg, on_pw_event, &event_count);
    if (mgr == NULL) {
        printf("SKIP: No reachable PipeWire daemon (set XDG_RUNTIME_DIR)\n");
        return 77;
    }

    /* Wait up to 3s for both PipeWire nodes to obtain registered node IDs. */
    TdcNodeId cam_id = TDC_NODE_ID_INVALID, mic_id = TDC_NODE_ID_INVALID;
    TdcPwRegState cam_reg = TDC_PW_REG_UNAVAILABLE, mic_reg = TDC_PW_REG_UNAVAILABLE;
    for (int i = 0; i < 60; ++i) {
        tdc_outputs_get_camera_status(mgr, &cam_id, &cam_reg, NULL, NULL, NULL);
        tdc_outputs_get_mic_status(mgr, &mic_id, &mic_reg, NULL, NULL, NULL);
        if (cam_reg == TDC_PW_REG_REGISTERED && cam_id != TDC_NODE_ID_INVALID
            && mic_reg == TDC_PW_REG_REGISTERED && mic_id != TDC_NODE_ID_INVALID) {
            break;
        }
        sleep_ms(50);
    }
    printf("PipeWire registered: camera node_id=%u, mic node_id=%u (events=%u)\n",
           cam_id, mic_id, event_count);
    assert(cam_reg == TDC_PW_REG_REGISTERED && cam_id != TDC_NODE_ID_INVALID);
    assert(mic_reg == TDC_PW_REG_REGISTERED && mic_id != TDC_NODE_ID_INVALID);

    /* Saved settings arrive after node registration. */
    tdc_outputs_prefer_camera_format(mgr, (TdcPreferredOutputFormat){
        .width = 1920u, .height = 1080u, .fps = 60u,
    });

    pw_thread_loop_lock(mgr->loop);
    assert(!mgr->camera.preference_pending && mgr->cfg.preferred_video.fps == 60);
    pw_thread_loop_unlock(mgr->loop);
    /* 3. Connect independent PipeWire local video receiver to tuxdroid.camera (by node.name). */
    TdcPwReceiver *vrx = tdc_pw_receiver_start_video(TDC_PW_CAMERA_NODE_NAME);
    assert(vrx != NULL);

    /* Wait for Stopped slate frames to flow end-to-end across PipeWire. */
    TdcPwVideoRxStats vstats;
    memset(&vstats, 0, sizeof(vstats));
    for (int i = 0; i < 80; ++i) {
        tdc_pw_receiver_video_stats(vrx, &vstats);
        if (vstats.frames_received >= 4u) {
            break;
        }
        sleep_ms(50);
    }
    printf("Video RX (Stopped slate): frames=%llu fmt=%d %ux%u luma_mean=%.1f stddev=%.1f\n",
           (unsigned long long)vstats.frames_received,
           (int)vstats.format, vstats.width, vstats.height,
           vstats.last_luma_mean, vstats.last_luma_stddev);
    assert(vstats.has_format);
    assert(vstats.frames_received >= 4u);
    assert(vstats.last_luma_mean > 15.0 && vstats.last_luma_mean < 90.0);
    assert(vstats.last_luma_stddev > 1.0); /* Neutral slate text present, not solid black */
    uint64_t slate_hash = vstats.last_frame_hash;

    /* Verify wait-free negotiated format query matches the receiver's format. */
    uint32_t neg_w = 0u, neg_h = 0u, neg_fn = 0u, neg_fd = 0u;
    TdcSlateFormat neg_fmt = TDC_SLATE_FMT_BGRA;
    assert(tdc_outputs_get_camera_format(mgr, &neg_w, &neg_h, &neg_fmt, &neg_fn, &neg_fd));
    assert(neg_w == vstats.width && neg_h == vstats.height && neg_fmt == TDC_SLATE_FMT_NV12);
    /* Receiver preferences still take precedence. A subsequent change
     * must leave the live negotiation intact until the consumer stops. */
    assert(neg_fn == vstats.fps_num && neg_fd == vstats.fps_den);
    tdc_outputs_prefer_camera_format(mgr, cfg.preferred_video);
    pw_thread_loop_lock(mgr->loop);
    assert(mgr->camera.preference_pending);
    pw_thread_loop_unlock(mgr->loop);

    /* 4. Transition to Live synthetic frame with valid (session_gen=1, video_epoch=1). */
    size_t nv12_size = tdc_slate_buffer_size(vstats.width, vstats.height, TDC_SLATE_FMT_NV12);
    uint8_t *bars = (uint8_t *)malloc(nv12_size);
    assert(bars != NULL);
    make_bright_nv12_bars(bars, vstats.width, vstats.height);

    tdc_outputs_set_video_gate(mgr, 1u, 1u, TDC_VIDEO_CONTENT_LIVE_FRAME);
    assert(tdc_outputs_publish_video_frame(mgr, bars, nv12_size,
                                           vstats.width, vstats.height,
                                           TDC_SLATE_FMT_NV12, 1u, 1u, 1u));

    uint64_t before_live = vstats.frames_received;
    for (int i = 0; i < 60; ++i) {
        tdc_pw_receiver_video_stats(vrx, &vstats);
        if (vstats.frames_received >= before_live + 4u && vstats.last_luma_mean > 150.0) {
            break;
        }
        sleep_ms(50);
    }
    printf("Video RX (Live bars): frames=%llu luma_mean=%.1f\n",
           (unsigned long long)vstats.frames_received, vstats.last_luma_mean);
    assert(vstats.last_luma_mean > 150.0);
    assert(vstats.last_frame_hash != slate_hash);

    /* 5. Synchronous Stop invalidation: must immediately revert to neutral Stopped slate! */
    tdc_outputs_set_video_gate(mgr, 2u, 2u, TDC_VIDEO_CONTENT_STOPPED_SLATE);
    uint64_t before_stop = vstats.frames_received;
    for (int i = 0; i < 60; ++i) {
        tdc_pw_receiver_video_stats(vrx, &vstats);
        if (vstats.frames_received >= before_stop + 4u && vstats.last_luma_mean < 90.0) {
            break;
        }
        sleep_ms(50);
    }
    printf("Video RX (Post-Stop slate): frames=%llu luma_mean=%.1f\n",
           (unsigned long long)vstats.frames_received, vstats.last_luma_mean);
    assert(vstats.last_luma_mean < 90.0);
    assert(vstats.last_frame_hash == slate_hash);

    free(bars);
    tdc_pw_receiver_stop(vrx);

    /* 6. Connect independent PipeWire local audio receiver to tuxdroid.microphone (by node.name). */
    TdcPwReceiver *arx = tdc_pw_receiver_start_audio(TDC_PW_MIC_NODE_NAME);
    assert(arx != NULL);

    /* Stopped: must deliver pure digital silence (zero nonzero buffers). */
    TdcPwAudioRxStats astats;
    memset(&astats, 0, sizeof(astats));
    for (int i = 0; i < 60; ++i) {
        tdc_pw_receiver_audio_stats(arx, &astats);
        if (astats.buffers_received >= 5u) {
            break;
        }
        sleep_ms(30);
    }
    printf("Audio RX (Stopped silence): bufs=%llu silent=%llu nonzero=%llu max_abs=%d\n",
           (unsigned long long)astats.buffers_received,
           (unsigned long long)astats.silent_buffers,
           (unsigned long long)astats.nonzero_buffers,
           (int)astats.last_buffer_max_abs);
    assert(astats.has_format);
    assert(astats.sample_rate == 48000u && astats.channels == 2u);
    assert(astats.buffers_received >= 5u);
    assert(astats.nonzero_buffers == 0u);

    /* Live + unmuted: push 440 Hz tone -> receiver must observe live audio energy. */
    tdc_outputs_set_audio_gate(mgr, true, true);
    tdc_outputs_set_muted(mgr, false);
    push_sine_440hz(mgr, 48000u / 4u); /* 250 ms */
    tdc_pw_receiver_audio_stats(arx, &astats);
    printf("Audio RX (Live 440Hz): bufs=%llu nonzero=%llu max_abs=%d rms=%.3f\n",
           (unsigned long long)astats.buffers_received,
           (unsigned long long)astats.nonzero_buffers,
           (int)astats.last_buffer_max_abs,
           astats.last_buffer_rms);
    assert(astats.nonzero_buffers > 0u);
    assert(astats.last_buffer_max_abs > 10000);

    /* Immediate RT mute while tone is still queued/flowing -> MUST output exact digital silence! */
    tdc_outputs_set_muted(mgr, true);
    push_sine_440hz(mgr, 48000u / 5u); /* 200 ms of audio pushed while muted */
    uint64_t nonzero_after_settle = 0u;
    tdc_pw_receiver_audio_stats(arx, &astats);
    nonzero_after_settle = astats.nonzero_buffers;
    sleep_ms(120);
    tdc_pw_receiver_audio_stats(arx, &astats);
    printf("Audio RX (Muted silence): bufs=%llu silent=%llu nonzero=%llu last_max=%d\n",
           (unsigned long long)astats.buffers_received,
           (unsigned long long)astats.silent_buffers,
           (unsigned long long)astats.nonzero_buffers,
           (int)astats.last_buffer_max_abs);
    assert(astats.last_buffer_max_abs == 0);
    assert(astats.nonzero_buffers == nonzero_after_settle);

    tdc_pw_receiver_stop(arx);
    tdc_outputs_destroy(mgr);
    puts("test_pipewire_outputs: PASS");
    return 0;
}
