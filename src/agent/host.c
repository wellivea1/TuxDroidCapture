#define _GNU_SOURCE
#include "ui_internal.h"
#include "linux_backend.h"
#include "pw_internal.h"
#include "pw_receiver.h"
#include <unistd.h>
#include <string.h>

/* Small CPython embedding ABI. No Python object crosses a media thread. */
extern int Py_IsolatedFlag;
extern void Py_InitializeEx(int);
extern int PyRun_SimpleStringFlags(const char *, void *);
extern void *PyEval_SaveThread(void);
extern int PyGILState_Ensure(void);
extern void PyGILState_Release(int);
static TdcUiApp *ui;
static TdcOutputManager *outputs;
static TdcPwReceiver *inputs[2];
static bool started;

/* Worker-safe counters, sampled only inside a verified observation window. */
void tdc_agent_drops(uint64_t *out)
{
    for (int i = 0; i < 3; i++) {
        TdcAudioRing *r = i ? &outputs->mic.mix.external[i - 1] : &outputs->mic.ring;
        out[i] = r->underrun_samples + r->overrun_drops;
    }
}

void tdc_agent_state(uint64_t *out)
{
    const TdcStateSnapshot *s = tdc_controller_snapshot(ui->controller);
    uint64_t last = outputs->mic.mix.last_live_ns;
    bool flowing = last && (uint64_t)g_get_monotonic_time() * 1000 < last + 250000000;
    if (ui->mix_flowing != flowing) {
        ui->mix_flowing = flowing;
        tdc_ui_refresh_all(ui);
    }
    out[0] = s->session == TDC_SESSION_LIVE && s->publication.session_live &&
             s->explicit_start_active && !ui->closing;
    out[1] = s->publication.muted;
    out[2] = s->revisions.session_gen;
    out[3] = s->revisions.video_epoch;
    out[4] = s->microphone.node_id;
    out[5] = s->camera.node_id;
    out[6] = outputs->mic.mix.fence;
    out[7] = s->revisions.composition_rev;
    out[8] = s->publication.audio_enabled;
    out[9] = outputs->mic.ring.underrun_samples;
    out[10] = outputs->mic.mix.external[0].underrun_samples;
    out[11] = outputs->mic.mix.external[1].underrun_samples;
}

void tdc_agent_unsaved(int unsaved)
{
    ui->mixer_unsaved = unsaved != 0;
}

static bool save_scenes(void)
{
    int gil = PyGILState_Ensure();
    PyRun_SimpleStringFlags("mixer.save()", NULL);
    PyGILState_Release(gil);
    return !ui->mixer_unsaved;
}

void tdc_agent_mute(int muted)
{
    TdcCommand cmd = {.kind = TDC_CMD_PATCH_SETTING};
    cmd.data.patch.setting = TDC_SETTING_MUTE_OUTPUT;
    cmd.data.patch.value.bool_value = muted;
    tdc_ui_dispatch(ui, &cmd);
}

/* A connected input is always metered. Its audio is queued for the mix only
   during a live, unmuted session, and only while its own channel is open. */
static void push(void *target, const int16_t *pcm, uint32_t count, uint64_t now)
{
    TdcMixer *m = &outputs->mic.mix;
    unsigned channel = target == &m->external[0] ? 1 : 2;
    if (outputs->mic.ring.session_live && !outputs->mic.ring.muted &&
        (uint32_t)m->controls[channel])
        tdc_audio_ring_push(target, pcm, count, now);
    else
        tdc_audio_ring_meter(target, pcm, count);
}

void *tdc_agent_input(unsigned i, const char *serial)
{
    if (i >= 2)
        return NULL;
    TdcAudioRing *ring = &outputs->mic.mix.external[i];
    if (inputs[i]) {
        tdc_pw_receiver_stop(inputs[i]);
        inputs[i] = NULL;
        atomic_store(&ring->last_write_ns, 0);
        tdc_audio_ring_take_meter(ring, (uint32_t[2]){0});
        atomic_fetch_add(&outputs->mic.mix.fence, 1);
    }
    if (serial)
        inputs[i] = tdc_rx_open(false, serial, push, ring);
    return inputs[i];
}

void tdc_agent_tap(unsigned tap)
{
    TdcMixer *m = &outputs->mic.mix;
    m->tap = 0;
    if (tap)
        atomic_store(&m->isolated.read_idx, atomic_load(&m->isolated.write_idx));
    m->tap = tap;
}

unsigned tdc_agent_read_tap(int16_t *dst)
{
    TdcMixer *m = &outputs->mic.mix;
    if (!m->tap || outputs->mic.ring.muted || !outputs->mic.ring.session_live)
        return 0;
    unsigned n = tdc_audio_ring_level(&m->isolated);
    if (n && n <= TDC_AUDIO_RING_SAMPLES &&
        tdc_audio_ring_pull_rt(&m->isolated, dst, n, (uint64_t)g_get_monotonic_time() * 1000))
        return n;
    return 0;
}

void tdc_agent_start(TdcUiApp *app, TdcLinuxBackend *backend)
{
    ui = app;
    outputs = tdc_linux_outputs(backend);
    if (!outputs)
        return;
    Py_IsolatedFlag = 1;
    Py_InitializeEx(0);
    char *exe = g_file_read_link("/proc/self/exe", NULL);
    char *dir = g_path_get_dirname(exe ? exe : "/");
    char *path = g_build_filename(dir, "src", "agent", NULL);
    if (strcmp(path, TDC_BUILD_AGENT_DIR) != 0) {
        g_free(path);
        path = g_strdup(TDC_AGENT_DIR);
    }
    char *encoded = g_base64_encode((const guchar *)path, strlen(path));
    char *code = g_strdup_printf("import sys, base64\n"
                                 "sys.path.insert(0,base64.b64decode('%s').decode())\n"
                                 "import mixer\n"
                                 "mixer.start(%zu,%zu,%zu,%zu)\n",
                                 encoded, (size_t)app->window, (size_t)app->mixer_page,
                                 (size_t)app->action_band, (size_t)outputs);
    started = PyRun_SimpleStringFlags(code, NULL) == 0;
    if (started)
        app->save_mixer = save_scenes;
    else
        g_warning("Mixer and agent integration unavailable");
    PyEval_SaveThread();
    g_free(encoded);
    g_free(code);
    g_free(exe);
    g_free(dir);
    g_free(path);
}

void tdc_agent_stop(void)
{
    if (started) {
        int gil = PyGILState_Ensure();
        PyRun_SimpleStringFlags("mixer.stop()", NULL);
        PyGILState_Release(gil);
        ui->save_mixer = NULL;
        started = false;
    }
    if (outputs)
        for (unsigned i = 0; i < 2; i++)
            tdc_agent_input(i, NULL);
}
