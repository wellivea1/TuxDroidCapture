#define _GNU_SOURCE
#include "pw_internal.h"
#include "platform_internal.h"
#include "ui_internal.h"
#include "linux_backend.h"
#include "video_delay.h"
#include <assert.h>
#include <math.h>
#include <unistd.h>
#include <string.h>

/* Link the production GTK/agent host against synthetic devices in a private graph. */
static TdcOutputManager *mgr;
static TdcStateSnapshot snap;
static _Atomic bool quit;
extern void tdc_agent_start(TdcUiApp *, TdcLinuxBackend *);
extern void tdc_agent_stop(void);
extern int PyGILState_Ensure(void);
extern int PyRun_SimpleStringFlags(const char *, void *);
extern void PyGILState_Release(int);

void tdc_ui_refresh_all(TdcUiApp *app) { (void)app; }

TdcOutputManager *tdc_linux_outputs(TdcLinuxBackend *b)
{
    (void)b;
    return mgr;
}
const TdcStateSnapshot *tdc_controller_snapshot(const TdcController *c)
{
    (void)c;
    return &snap;
}
TdcError tdc_ui_dispatch(TdcUiApp *app, const TdcCommand *cmd)
{
    (void)app;
    snap.publication.muted = cmd->data.patch.value.bool_value;
    tdc_outputs_set_muted(mgr, snap.publication.muted);
    return TDC_OK;
}

static TdcUiApp ui;

/* Hooks for agent_e2e.py. */
void tdc_test_live(int live)
{
    snap.explicit_start_active = snap.publication.session_live = live != 0;
    snap.session = live ? TDC_SESSION_LIVE : TDC_SESSION_STOPPED;
    tdc_outputs_set_audio_gate(mgr, live != 0, true);
}
int tdc_test_unsaved(void) { return ui.mixer_unsaved; }

static void *producer(void *unused)
{
    (void)unused;
    int16_t tone[960];
    uint8_t *image = malloc(1280 * 720 * 3 / 2);
    assert(image);
    TdcVideoDelay q = {0};
    uint64_t start = tdc_clock_monotonic_ns(), sequence = 0;
    for (unsigned i = 0; !quit; ++i) {
        uint64_t now = tdc_clock_monotonic_ns();
        for (int j = 0; j < 480; j++)
            tone[2 * j] = tone[2 * j + 1] = (int16_t)(sin(j * 0.1309) * (i % 70 < 8 ? 10500 : 550));
        tdc_outputs_push_audio_pcm(mgr, tone, 960, now);
        if (i % 3 == 0) {
            memset(image, (i % 70 < 9) ? 220 : 38, 1280 * 720);
            memset(image + 1280 * 720, 128, 1280 * 720 / 2);
            TdcDelayStamp stamp = {(int64_t)(now / 1000), now / 1000, i + 1};
            if (tdc_delay_frame(&q, stamp, 1, 1, -mgr->mic.mix.offset, image,
                                1280 * 720 * 3 / 2, NULL, 0))
                tdc_outputs_publish_video_frame(mgr, image, 1280 * 720 * 3 / 2, 1280, 720,
                                                TDC_SLATE_FMT_NV12, 1, 1, ++sequence);
        }
        uint64_t next = start + 10000000ULL * (i + 1);
        struct timespec ts = {.tv_sec = (time_t)(next / 1000000000),
                              .tv_nsec = (long)(next % 1000000000)};
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
    }
    free(q.bytes);
    free(image);
    return NULL;
}

static void test_dsp(void)
{
    TdcVideoDelay q = {0};
    uint8_t a = 1, b = 12;
    assert(!tdc_delay_frame(&q, (TdcDelayStamp){100000, 100000, 1}, 1, 1, 50, &a, 1, &b, 1));
    a = 2;
    b = 25;
    assert(tdc_delay_frame(&q, (TdcDelayStamp){150000, 150000, 2}, 1, 1, 50, &a, 1, &b, 1));
    assert(a == 1 && b == 12);
    assert(!tdc_delay_frame(&q, (TdcDelayStamp){180000, 180000, 3}, 2, 1, 50, &a, 1, &b, 1));
    /* Three frames at 60 Hz. Alternating host jitter straddles the
     * boundary, while the source clock advances by exactly three frames. */
    for (unsigned i = 0; i < 200; ++i) {
        int64_t pts = (int64_t)i * 1000000 / 60;
        TdcDelayStamp stamp = {pts, 1000000 + (uint64_t)pts + (i % 2) * 5000, i + 1};
        a = i;
        b = 255 - i;
        bool ready = tdc_delay_frame(&q, stamp, 3, 1, 50, &a, 1, &b, 1);
        assert(ready == (i >= 3));
        if (ready) {
            assert(a == i - 3 && b == 255 - (i - 3));
            assert(q.ready_frame == i - 2);
        }
    }
    /* Rewinding within an epoch empties the queue. A missing source
     * timestamp then advances by host time. */
    a = 80;
    assert(!tdc_delay_frame(&q, (TdcDelayStamp){0, 9000000, 201}, 3, 1, 50, &a, 1, &b, 1));
    a = 81;
    assert(tdc_delay_frame(&q, (TdcDelayStamp){0, 9050000, 202}, 3, 1, 50, &a, 1, &b, 1));
    assert(a == 80 && q.ready_frame == 201);
    assert(tdc_delay_frame(&q, (TdcDelayStamp){0, 9060000, 203}, 3, 1, 0, &a, 1, &b, 1));
    assert(q.ready_frame == 203 && q.bytes == NULL);
    free(q.bytes);
    TdcOutputManager *out = calloc(1, sizeof(*out));
    assert(out);
    tdc_audio_ring_init(&out->mic.ring);
    tdc_mix_init(&out->mic.mix);
    tdc_outputs_set_audio_gate(out, true, true);
    int config[13] = {1, 0, 1, 1, 0, 0, 0, 0, 0, 0, 1, 0, 0};
    tdc_mix_config(out, config);
    int16_t in[192] = {0}, res[192];
    in[0] = in[1] = 24000;
    tdc_audio_ring_push(&out->mic.ring, in, 192, 100);
    tdc_audio_ring_push(&out->mic.mix.external[0], in, 192, 100);
    assert(tdc_mix_process(out, res, 192, 100));
    assert(res[0] > 0 && res[96] == 24000);
    for (int i = 0; i < 192; i++)
        in[i] = 24000;
    tdc_audio_ring_push(&out->mic.ring, in, 192, 200);
    tdc_audio_ring_push(&out->mic.mix.external[0], in, 192, 200);
    assert(tdc_mix_process(out, res, 192, 200));
    assert(res[190] >= 29203 && res[190] <= 29204);
    tdc_outputs_set_muted(out, true);
    assert(!tdc_mix_process(out, res, 192, 300));
    tdc_outputs_set_muted(out, false);
    tdc_mix_process(out, res, 192, 400);
    for (int i = 0; i < 192; i++)
        assert(!res[i]);
    free(out);
}

/* Meters run without a consumer, and through every gate. */
static void test_meters(void)
{
    TdcOutputManager *out = calloc(1, sizeof(*out));
    TdcMixer *m;
    int16_t in[960], res[960];
    unsigned level[6], peak[8];
    uint64_t now = tdc_clock_monotonic_ns();
    assert(out);
    m = &out->mic.mix;
    tdc_audio_ring_init(&out->mic.ring);
    tdc_mix_init(m);
    tdc_outputs_set_audio_gate(out, true, true);
    int config[13] = {1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    tdc_mix_config(out, config);
    for (int i = 0; i < 960; i++)
        in[i] = i & 1 ? -2000 : 8000;

    tdc_audio_ring_push(&out->mic.ring, in, 960, now);
    tdc_input_levels(out, level);
    assert(level[0] == 8000 && level[1] == 2000 && !level[2] && !level[3]);
    tdc_mix_levels(out, peak);
    tdc_mix_levels(out, peak);
    tdc_audio_ring_push(&out->mic.ring, in, 960, now);
    tdc_mix_levels(out, peak);
    assert(peak[0] == 8000 && peak[6] == 8000 && peak[7] == 2000);
    assert(!m->last_live_ns); /* Nobody listened, so the microphone was not live. */
    assert(!tdc_audio_ring_level(&out->mic.ring) && !out->mic.ring.underrun_samples);

    /* Muted and stopped inputs still show what arrives, but reach no mix. */
    tdc_outputs_set_muted(out, true);
    tdc_audio_ring_push(&out->mic.ring, in, 960, now);
    tdc_audio_ring_meter(&m->external[0], in, 960);
    tdc_input_levels(out, level);
    assert(level[0] == 8000 && level[2] == 8000 && level[3] == 2000);
    tdc_mix_levels(out, peak);
    assert(!peak[0] && !peak[2] && !peak[6] && !tdc_audio_ring_level(&m->external[0]));
    tdc_outputs_set_muted(out, false);

    /* A new consumer starts clean, and owns the mix while it runs. */
    tdc_audio_ring_push(&out->mic.ring, in, 960, now);
    tdc_mix_process(out, res, 192, tdc_clock_monotonic_ns());
    tdc_audio_ring_push(&out->mic.ring, in, 960, now);
    assert(tdc_mix_process(out, res, 192, tdc_clock_monotonic_ns()));
    unsigned queued = tdc_audio_ring_level(&out->mic.ring);
    assert(queued);
    tdc_mix_levels(out, peak);
    assert(tdc_audio_ring_level(&out->mic.ring) == queued);

    /* Clock drift on a local input is trimmed before it becomes latency. */
    for (int i = 0; i < 14; i++)
        tdc_audio_ring_push(&m->external[0], in, 960, now);
    tdc_mix_process(out, res, 192, tdc_clock_monotonic_ns());
    assert(tdc_audio_ring_level(&m->external[0]) == 480);
    free(out);
}

int main(int argc, char **argv)
{
    test_dsp();
    test_meters();
    if (argc == 1)
        return 0;
    assert(!strcmp(argv[1], "--private-graph"));
    gtk_init();
    ui.window = (GtkApplicationWindow *)gtk_window_new();
    ui.mixer_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    ui.action_band = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    mgr = tdc_outputs_create(NULL, NULL, NULL);
    assert(mgr);
    tdc_outputs_set_audio_gate(mgr, true, true);
    tdc_outputs_set_video_gate(mgr, 1, 1, TDC_VIDEO_CONTENT_LIVE_FRAME);
    snap.explicit_start_active = snap.publication.session_live = snap.publication.audio_enabled = true;
    snap.session = TDC_SESSION_LIVE;
    snap.revisions.session_gen = snap.revisions.video_epoch = 1;
    usleep(350000);
    tdc_outputs_get_camera_status(mgr, &snap.camera.node_id, NULL, NULL, NULL, NULL);
    tdc_outputs_get_mic_status(mgr, &snap.microphone.node_id, NULL, NULL, NULL, NULL);
    tdc_agent_start(&ui, NULL);
    pthread_t t;
    assert(pthread_create(&t, NULL, producer, NULL) == 0);
    int gil = PyGILState_Ensure();
    int result = PyRun_SimpleStringFlags("import runpy; runpy.run_path('" AGENT_TEST "')", NULL);
    PyGILState_Release(gil);
    quit = true;
    pthread_join(t, NULL);
    tdc_agent_stop();
    tdc_outputs_destroy(mgr);
    return result != 0;
}
