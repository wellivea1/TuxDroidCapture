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
            if (tdc_delay_frame(&q, now, 1, 1, -mgr->mic.mix.offset, image, 1280 * 720 * 3 / 2, NULL,
                                0))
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
    assert(!tdc_delay_frame(&q, 100000000, 1, 1, 50, &a, 1, &b, 1));
    a = 2;
    b = 25;
    assert(tdc_delay_frame(&q, 150000000, 1, 1, 50, &a, 1, &b, 1));
    assert(a == 1 && b == 12);
    assert(!tdc_delay_frame(&q, 180000000, 2, 1, 50, &a, 1, &b, 1));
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

int main(int argc, char **argv)
{
    test_dsp();
    if (argc == 1)
        return 0;
    assert(!strcmp(argv[1], "--private-graph"));
    gtk_init();
    TdcUiApp ui = {0};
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
