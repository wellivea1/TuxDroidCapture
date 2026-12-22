#define _GNU_SOURCE

#include "audio_pipe.h"
#include "audio_ring.h"
#include "av_clock.h"
#include "decoder.h"
#include "platform_internal.h"
#include "timing_csv.h"

#include <libavcodec/avcodec.h>
#include <libavutil/opt.h>

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Returns the longest interval between publications, in ms, over the last 20 s.
 * slow_every: every n-th frame takes 12 ms longer. stall_at: one 60 ms stall. */
static double simulate_pacing(TdcAvClock *clk, unsigned frames, unsigned slow_every,
                              unsigned stall_at, unsigned *late, uint64_t *latency_us)
{
    static uint64_t frame;
    const double dt = 16815.8;
    uint64_t previous = 0u;
    double longest = 0.0;
    *late = 0u;
    for (unsigned i = 0u; i < frames; ++i, ++frame) {
        int64_t pts = 1000000 + (int64_t)((double)frame * dt);
        uint64_t arrival = 5000000000ULL + (uint64_t)((double)frame * dt) + (frame * 7919u) % 900u;
        if (stall_at != 0u && i == stall_at) {
            arrival += 60000u;
        }
        uint64_t decoded = arrival + 3000u
            + ((slow_every != 0u && i % slow_every == 0u) ? 12000u : 0u);
        bool ignored = false;
        (void)tdc_av_clock_schedule_video(clk, pts, arrival, &ignored);
        uint64_t published = tdc_av_clock_frame_ready(clk, pts, decoded, 6000u);
        if (i + 1200u >= frames && previous != 0u) {
            *late += published <= decoded + 6000u;
            longest = fmax(longest, (double)(published - previous) / 1000.0);
        }
        previous = published;
        *latency_us = published - arrival;
    }
    return longest;
}

static void test_smooth_pacing_covers_processing(void)
{
    TdcAvClock clk;
    unsigned late;
    uint64_t latency;
    tdc_av_clock_init(&clk, TDC_PACING_SMOOTH);

    /* Decode and render time count. 9 ms of it used to miss an 8 ms cushion. */
    assert(simulate_pacing(&clk, 2400u, 0u, 0u, &late, &latency) < 17.5);
    assert(late == 0u && latency < 14000u);

    /* One frame a second needs 12 ms longer: covered, at a bounded cost. */
    assert(simulate_pacing(&clk, 2400u, 60u, 0u, &late, &latency) < 17.5);
    assert(late == 0u && latency < 26000u);

    /* A lone stall is caught up with. It does not delay everything after it. */
    (void)simulate_pacing(&clk, 3000u, 0u, 0u, &late, &latency);
    assert(latency < 14000u);
    (void)simulate_pacing(&clk, 60u, 0u, 30u, &late, &latency);
    assert(latency < 16000u);

    /* Minimum latency never waits. */
    tdc_av_clock_init(&clk, TDC_PACING_MINIMUM);
    (void)simulate_pacing(&clk, 100u, 0u, 0u, &late, &latency);
    assert(latency == 9000u);
}

/* Holds everything back for hold_us once every period frames, then delivers it
 * together. Returns how many of the last 3000 frames were late. */
static unsigned late_after_bursts(TdcAvClock *clk, unsigned period, double hold_us,
                                  double *longest_delay_us)
{
    unsigned late = 0u;
    *longest_delay_us = 0.0;
    tdc_av_clock_init(clk, TDC_PACING_SMOOTH);
    for (unsigned i = 0u; i < 6000u; ++i) {
        double t = i * 16815.8;
        double held = i >= period ? fmax(0.0, hold_us - (i % period) * 16815.8) : 0.0;
        int64_t pts = 1000000 + (int64_t)t;
        uint64_t arrival = 5000000000ULL + (uint64_t)(t + held) + (i * 7919u) % 900u;
        (void)tdc_av_clock_schedule_video(clk, pts, arrival, NULL);
        uint64_t published = tdc_av_clock_frame_ready(clk, pts, arrival + 3000u, 4000u);
        if (i >= 3000u) {
            late += published <= arrival + 7000u;
            *longest_delay_us = fmax(*longest_delay_us, clk->target_playout_delay_us);
        }
    }
    return late;
}

static void test_smooth_remembers_bursts(void)
{
    TdcAvClock clk;
    double delay;
    /* A stall every 3.5 s must not surprise it each time. */
    assert(late_after_bursts(&clk, 210u, 40000.0, &delay) == 0u);
    assert(delay < 52000.0);
    /* Wi-Fi power save, once a second. Quiet moments in between do not count. */
    assert(late_after_bursts(&clk, 61u, 110000.0, &delay) == 0u);
    assert(delay < 122000.0);
    /* Never wait longer than the decoded queue can hold. */
    (void)late_after_bursts(&clk, 61u, 300000.0, &delay);
    assert(delay <= TDC_PACING_MAX_FRAMES * 16816.0);
}

static void test_balanced_pacing(void)
{
    TdcAvClock clk;
    unsigned late;
    uint64_t latency;
    tdc_av_clock_init(&clk, TDC_PACING_BALANCED);

    /* Ordinary frames are evened out, with less delay than Smooth. */
    assert(simulate_pacing(&clk, 2400u, 0u, 0u, &late, &latency) < 17.5);
    assert(late <= 24u && latency > 9000u && latency < 11000u);

    /* One slow frame a second is late. It does not delay the others. */
    assert(simulate_pacing(&clk, 2400u, 60u, 0u, &late, &latency) > 25.0);
    assert(late >= 20u && latency < 11000u);

    /* Every tenth frame is ordinary, but the wait is still limited to half a
     * period beyond the 9 ms that a typical frame needs. */
    (void)simulate_pacing(&clk, 2400u, 10u, 0u, &late, &latency);
    assert(clk.target_playout_delay_us > 15000.0 && clk.target_playout_delay_us < 18500.0);

    /* It comes back down, and a lone stall leaves no trace. */
    (void)simulate_pacing(&clk, 2400u, 0u, 0u, &late, &latency);
    assert(latency < 11000u);
    (void)simulate_pacing(&clk, 60u, 0u, 30u, &late, &latency);
    assert(latency < 11000u);
}

static void test_pacing_startup(void)
{
    TdcAvClock clk;
    tdc_av_clock_init(&clk, TDC_PACING_SMOOTH);
    /* A cold GPU and a burst behind the first keyframe must not set the
     * catch-up interval to 30 fps or poison the long-term jitter budget. */
    for (int i = 0; i < 120; ++i) {
        int64_t pts = 1000000 + i * 16815;
        uint64_t arrival = 5000000 + i * 16815 + (i == 0 ? 30000 : i == 1 ? 15000 : 0);
        (void)tdc_av_clock_schedule_video(&clk, pts, arrival, NULL);
        uint64_t target = tdc_av_clock_frame_ready(&clk, pts, arrival + 3000,
                                                  i == 0 ? 42000 : 6000);
        if (i > 0)
            assert(clk.frame_interval_us == 16815.0);
        if (i > 10)
            assert(target <= arrival + 19000);
    }
    for (int i = 0; i < 2; ++i) {
        (void)tdc_av_clock_schedule_video(&clk, clk.last_video_pts_us + 33630,
                                         clk.last_video_arrival_us + 33630, NULL);
        assert(clk.frame_interval_us == (i == 0 ? 16815.0 : 33630.0));
    }
    (void)tdc_av_clock_schedule_video(&clk, 0, 10000000, NULL);
    assert(clk.lag_buckets == 0 && clk.target_playout_delay_us == TDC_PACING_SMOOTH_INIT_US);
    (void)tdc_av_clock_schedule_video(&clk, 16667, 10016667, NULL);
    assert(clk.frame_interval_us == 16667.0);
}

/* Four minutes of phone audio in 1024-frame blocks, read by an application in
 * blocks of read_frames. Video and audio arrive together, so lining them up
 * exactly would leave nothing in the buffer. ppm: speed of the phone's clock.
 * AUDIO_FREEZE: the application stops reading for 150 ms, 100 s in.
 * AUDIO_BURSTS: Wi-Fi holds the audio back for up to 110 ms once a second. */
typedef enum { AUDIO_STEADY, AUDIO_FREEZE, AUDIO_BURSTS } AudioCase;

static void run_audio(TdcPacing pacing, uint32_t read_frames, double ppm, AudioCase what)
{
    static TdcAudioRing ring;
    static int16_t block[2048], out[2048];
    const double block_us = 1024e6 / 48000.0 / (1.0 + ppm * 1e-6);
    const double read_us = read_frames * 1e6 / 48000.0;
    TdcAudioPipeConfig cfg = {
        .codec = TDC_AUDIO_IN_PCM_S16LE, .in_sample_rate = 48000u, .in_channels = 2u,
    };
    TdcAudioPipe *pipe = tdc_audio_pipe_create(&cfg);
    TdcAvClock clk;
    assert(pipe != NULL);
    tdc_audio_ring_init(&ring);
    tdc_audio_ring_set_gate(&ring, true, true);
    tdc_av_clock_init(&clk, pacing);

    double video = 1e9, audio = 1e9 + block_us, reads = 1e9 + 30000.0;
    uint64_t missing = 0u, frame = 0u, blocks = 0u;
    uint32_t skips = 0u, before = 0u, after = UINT32_MAX;
    bool freeze = what == AUDIO_FREEZE;
    bool started = false, frozen = false;
    while (audio < 1e9 + 240e6) {
        if (video <= audio && video <= reads) {
            int64_t pts = 1000000 + (int64_t)(frame * 16666.7);
            (void)tdc_av_clock_schedule_video(&clk, pts, (uint64_t)video, NULL);
            (void)tdc_av_clock_frame_ready(&clk, pts, (uint64_t)video + 3000u, 3000u);
            video = 1e9 + (double)++frame * 16666.7;
        } else if (audio <= reads) {
            /* Every block is up to 2 ms late. */
            uint64_t now = (uint64_t)audio;
            int64_t pts = 1000000 + (int64_t)((double)blocks * block_us);
            assert(tdc_audio_pipe_ingest(pipe, (const uint8_t *)block, sizeof(block), pts,
                                         now * 1000u, &ring) > 0);
            int32_t spare = tdc_audio_ring_take_spare(&ring);
            double comp = tdc_av_clock_update_audio(
                &clk, pts, now + tdc_audio_ring_level(&ring) / 2u * 1000u / 48u,
                spare == INT32_MAX ? TDC_AV_AUDIO_SPARE_UNKNOWN : (int64_t)spare * 1000 / 96);
            assert(fabs(comp) <= TDC_AV_MAX_COMP_PPM);
            assert(tdc_audio_pipe_set_compensation_ppm(pipe, comp));
            int64_t skip = tdc_av_clock_audio_skip(
                &clk, (int64_t)tdc_audio_ring_take_frozen(&ring) * 1000 / 96);
            if (skip > 0) {
                tdc_audio_ring_skip(&ring, (uint32_t)(skip * 48 / 1000) * 2u);
                ++skips;
            }
            ++blocks;
            audio = 1e9 + (double)(blocks + 1u) * block_us + (double)(blocks * 7919u % 2000u);
            if (what == AUDIO_BURSTS) {
                audio = fmax(audio, 1e9 + floor((audio - 1e9) / 1024e3) * 1024e3 + 110e3);
            }
        } else {
            if (freeze && !frozen && reads > 1e9 + 100e6) {
                before = tdc_audio_ring_level(&ring);
                frozen = true;
                reads += ceil(150e3 / read_us) * read_us;
                continue;
            }
            if (frozen && reads < 1e9 + 103e6) {
                after = tdc_audio_ring_level(&ring);
            }
            started = started || tdc_audio_ring_level(&ring) >= read_frames * 2u + 480u;
            if (started) {
                tdc_audio_ring_note_read(&ring, read_frames * 2u, (uint64_t)reads * 1000u);
                (void)tdc_audio_ring_pull_rt(&ring, out, read_frames * 2u, (uint64_t)reads * 1000u);
            }
            reads += read_us;
            if (reads < 1e9 + 60e6) {
                missing = atomic_load(&ring.underrun_samples);
            }
        }
    }
    /* Settled within a minute, and never ran dry again. */
    assert(atomic_load(&ring.underrun_samples) == missing);
    assert(what == AUDIO_BURSTS || tdc_audio_ring_level(&ring) / 96u < 70u);
    /* Caught up within three seconds of a freeze, in one step. Never otherwise:
     * the next burst needs what the last one left behind. */
    assert(skips == (freeze ? 1u : 0u));
    assert(!freeze || after / 96u <= before / 96u + 25u);
    tdc_audio_pipe_destroy(pipe);
}

static void test_audio_skip_fades(void)
{
    static TdcAudioRing ring;
    static int16_t in[4096], out[960];
    tdc_audio_ring_init(&ring);
    tdc_audio_ring_set_gate(&ring, true, true);
    for (int i = 0; i < 4096; ++i) {
        in[i] = (int16_t)(i / 2 < 1000 ? 10000 : -10000);
    }
    assert(tdc_audio_ring_push(&ring, in, 4096u, 1000u) == 4096u);
    tdc_audio_ring_skip(&ring, 2400u);
    assert(tdc_audio_ring_pull_rt(&ring, out, 960u, 1000u));
    assert(tdc_audio_ring_level(&ring) == 4096u - 2400u - 960u);
    /* From the old sound to the new one without a jump. */
    assert(out[0] == 10000 && out[1] == 10000 && out[959] == -10000);
    for (int i = 2; i < 960; ++i) {
        assert(out[i] <= out[i - 2] && out[i - 2] - out[i] < 100);
    }

    /* Too little queued: play it all instead. */
    tdc_audio_ring_skip(&ring, 480u);
    assert(tdc_audio_ring_pull_rt(&ring, out, 736u, 1000u));
    assert(tdc_audio_ring_level(&ring) == 0u);
}

static void test_audio_never_runs_dry(void)
{
    const TdcPacing modes[] = {TDC_PACING_SMOOTH, TDC_PACING_BALANCED, TDC_PACING_MINIMUM};
    for (unsigned i = 0u; i < 3u; ++i) {
        run_audio(modes[i], 1024u, 0.0, AUDIO_STEADY);
        run_audio(modes[i], 256u, 0.0, AUDIO_STEADY);
        run_audio(modes[i], 1024u, 0.0, AUDIO_FREEZE);
        run_audio(modes[i], 256u, 0.0, AUDIO_FREEZE);
        /* A phone clock that runs slow starves the buffer all the time. */
        run_audio(modes[i], 1024u, 0.0, AUDIO_BURSTS);
        run_audio(modes[i], 1024u, -100.0, AUDIO_STEADY);
        run_audio(modes[i], 256u, 100.0, AUDIO_STEADY);
    }
}

static void test_av_clock_and_timerfd(void)
{
    TdcAvClock clk;
    tdc_av_clock_init(&clk, TDC_PACING_SMOOTH);

    bool late = false;
    uint64_t t0 = tdc_av_clock_schedule_video(&clk, 1000000LL, 5000000ULL, &late);
    assert(!late);
    assert(t0 > 5000000ULL); /* Smooth cushion added */

    /* Early burst packet must NOT snap anchor backward aggressively. */
    uint64_t t1 = tdc_av_clock_schedule_video(&clk, 1033333LL, 5025000ULL, &late);
    assert(!late);
    assert(t1 > t0);

    /* Minimum pacing targets arrival time immediately. */
    TdcAvClock min_clk;
    tdc_av_clock_init(&min_clk, TDC_PACING_MINIMUM);
    uint64_t m0 = tdc_av_clock_schedule_video(&min_clk, 1000000LL, 5000000ULL, &late);
    assert(m0 == 5000000ULL);

    /* A/V drift tracking bounds compensation to [-500, +500] ppm. */
    double c0 = tdc_av_clock_update_audio(&clk, 1000000LL, t0, TDC_AV_AUDIO_SPARE_UNKNOWN);
    assert(c0 == 0.0);
    double c1 = tdc_av_clock_update_audio(&clk, 1500000LL, t0 + 520000ULL, TDC_AV_AUDIO_SPARE_UNKNOWN);
    assert(c1 < 0.0 && c1 >= -TDC_AV_MAX_COMP_PPM);

    /* Real CLOCK_MONOTONIC timerfd absolute wait (~5 ms). */
    int tfd = tdc_timerfd_create_monotonic();
    assert(tfd >= 0);
    uint64_t now_us = tdc_clock_monotonic_ns() / 1000ULL;
    assert(tdc_timerfd_wait_until_us(tfd, now_us + 5000ULL));
    uint64_t after_us = tdc_clock_monotonic_ns() / 1000ULL;
    assert(after_us >= now_us + 4000ULL);
    close(tfd);
}

static void test_audio_pipe_equal_rate_swr_compensation(void)
{
    TdcAudioRing ring;
    tdc_audio_ring_init(&ring);
    tdc_audio_ring_set_gate(&ring, true, true);
    tdc_audio_ring_set_muted(&ring, false);

    TdcAudioPipeConfig cfg = {
        .codec = TDC_AUDIO_IN_PCM_S16LE,
        .in_sample_rate = 48000u,
        .in_channels = 2u,
        .extradata = NULL,
        .extradata_size = 0u,
    };
    TdcAudioPipe *pipe = tdc_audio_pipe_create(&cfg);
    assert(pipe != NULL);

    /* Equal-rate (48 kHz -> 48 kHz) MUST succeed on swr_set_compensation! */
    assert(tdc_audio_pipe_set_compensation_ppm(pipe, 150.0));
    assert(tdc_audio_pipe_set_compensation_ppm(pipe, -150.0));

    int16_t pcm[480 * 2];
    for (int i = 0; i < 480; ++i) {
        int16_t v = (int16_t)(sin(6.2831853 * 440.0 * (double)i / 48000.0) * 18000.0);
        pcm[2 * i] = v;
        pcm[2 * i + 1] = v;
    }

    uint64_t now_ns = tdc_clock_monotonic_ns();
    int pushed = tdc_audio_pipe_ingest(pipe, (const uint8_t *)pcm, sizeof(pcm), 0, now_ns, &ring);
    assert(pushed > 0);

    int16_t out[480 * 2];
    bool live = tdc_audio_ring_pull_rt(&ring, out, 480u * 2u, now_ns + 1000000ULL);
    assert(live);

    int32_t peak = 0;
    for (int i = 0; i < 480 * 2; ++i) {
        int32_t a = abs((int)out[i]);
        if (a > peak) peak = a;
    }
    assert(peak > 10000);

    tdc_audio_pipe_destroy(pipe);
}

typedef struct DecCapture {
    int      frames;
    uint32_t w;
    uint32_t h;
    int64_t  last_pts;
} DecCapture;

static void on_decoded_frame(const TdcDecodedFrame *frame, void *user_data)
{
    DecCapture *cap = (DecCapture *)user_data;
    cap->frames++;
    cap->w = frame->width;
    cap->h = frame->height;
    cap->last_pts = frame->pts_us;
}

static void test_h264_decode_and_keyframe_gate(void)
{
    /* Encode 3 synthetic 160x120 H.264 frames using FFmpeg if libx264/openh264 is present,
     * otherwise validate decoder init + keyframe gate + clean teardown. */
    TdcDecoderConfig dcfg = {
        .codec = TDC_WIRE_CODEC_H264,
        .allow_vaapi = false,
        .vaapi_device = NULL,
    };
    TdcVideoDecoder *dec = tdc_video_decoder_create(&dcfg);
    assert(dec != NULL);
    assert(tdc_video_decoder_path(dec) == TDC_DIAG_DECODE_CPU);
    assert(tdc_video_decoder_awaiting_keyframe(dec));

    /* Non-keyframe packet MUST be dropped cleanly while awaiting_keyframe == true. */
    uint8_t dummy[8] = {0, 0, 0, 1, 0x41, 0x9a, 0x00, 0x00};
    DecCapture cap;
    memset(&cap, 0, sizeof(cap));
    assert(tdc_video_decoder_decode(dec, dummy, sizeof(dummy), 1000, false, on_decoded_frame, &cap) == 0);
    assert(cap.frames == 0);
    assert(tdc_video_decoder_awaiting_keyframe(dec));

    const AVCodec *enc = avcodec_find_encoder(AV_CODEC_ID_H264);
    if (enc != NULL) {
        AVCodecContext *ectx = avcodec_alloc_context3(enc);
        ectx->width = 160;
        ectx->height = 120;
        ectx->time_base = (AVRational){1, 30};
        ectx->framerate = (AVRational){30, 1};
        ectx->pix_fmt = AV_PIX_FMT_YUV420P;
        ectx->gop_size = 10;
        ectx->max_b_frames = 0;
        (void)av_opt_set(ectx->priv_data, "tune", "zerolatency", 0);
        if (avcodec_open2(ectx, enc, NULL) == 0) {
            AVFrame *f = av_frame_alloc();
            f->format = AV_PIX_FMT_YUV420P;
            f->width = 160;
            f->height = 120;
            assert(av_frame_get_buffer(f, 0) == 0);
            AVPacket *pkt = av_packet_alloc();

            for (int i = 0; i < 3; ++i) {
                memset(f->data[0], 60 + i * 40, (size_t)f->linesize[0] * 120u);
                memset(f->data[1], 128, (size_t)f->linesize[1] * 60u);
                memset(f->data[2], 128, (size_t)f->linesize[2] * 60u);
                f->pts = i * 33333;
                assert(avcodec_send_frame(ectx, f) == 0);
                while (avcodec_receive_packet(ectx, pkt) == 0) {
                    bool kf = ((pkt->flags & AV_PKT_FLAG_KEY) != 0);
                    int n = tdc_video_decoder_decode(dec, pkt->data, (size_t)pkt->size,
                                                     pkt->pts, kf, on_decoded_frame, &cap);
                    assert(n >= 0);
                    av_packet_unref(pkt);
                }
            }
            assert(cap.frames >= 1);
            assert(cap.w == 160u && cap.h == 120u);
            assert(!tdc_video_decoder_awaiting_keyframe(dec));

            /* Requesting keyframe re-engages the gate cleanly. */
            tdc_video_decoder_request_keyframe(dec);
            assert(tdc_video_decoder_awaiting_keyframe(dec));

            av_packet_free(&pkt);
            av_frame_free(&f);
        }
        avcodec_free_context(&ectx);
    }

    tdc_video_decoder_destroy(dec);
}

static void test_timing_csv_output(void)
{
    char dir[] = "/tmp/tdc_timing_XXXXXX";
    assert(mkdtemp(dir) != NULL);

    TdcTimingCsv *csv = tdc_timing_csv_open(dir);
    assert(csv != NULL);

    for (uint64_t f = 1u; f <= 5u; ++f) {
        double base = 1000.0 + (double)f * 33.333;
        TdcCaptureTimingRow crow = {
            .session = 1u,
            .frame = f,
            .packet_ms = base,
            .decode_start_ms = base + 0.5,
            .decode_end_ms = base + 2.0,
            .convert_end_ms = base + 3.0,
            .publish_ms = base + 4.0,
            .source_gap_ms = (f == 1u) ? NAN : 33.333,
            .queue_dropped = 0u,
            .queue_late = 0u,
        };
        assert(tdc_timing_csv_write_capture(csv, &crow));

        TdcPreviewTimingRow prow = {
            .session = 1u,
            .frame = f,
            .ok = true,
            .copy_start_ms = base + 4.5,
            .copy_end_ms = base + 5.0,
            .present_start_ms = base + 5.2,
            .present_end_ms = base + 6.0,
        };
        assert(tdc_timing_csv_write_preview(csv, &prow));
        assert(tdc_timing_csv_write_receiver(csv, base + 7.0));
    }
    assert(tdc_timing_csv_row_count(csv) == 15u);
    tdc_timing_csv_close(csv);

    char p[512];
    snprintf(p, sizeof(p), "%s/capture.csv", dir); unlink(p);
    snprintf(p, sizeof(p), "%s/preview.csv", dir); unlink(p);
    snprintf(p, sizeof(p), "%s/receiver.csv", dir); unlink(p);
    rmdir(dir);
}

int main(void)
{
    test_pacing_startup();
    test_smooth_pacing_covers_processing();
    test_audio_skip_fades();
    test_audio_never_runs_dry();
    test_smooth_remembers_bursts();
    test_balanced_pacing();
    test_av_clock_and_timerfd();
    test_audio_pipe_equal_rate_swr_compensation();
    test_h264_decode_and_keyframe_gate();
    test_timing_csv_output();
    puts("test_media_core: PASS");
    return 0;
}
