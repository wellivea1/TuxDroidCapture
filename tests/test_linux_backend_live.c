#define _GNU_SOURCE

#include "linux_backend.h"
#include "platform_internal.h"
#include "tdc/commands.h"
#include "tdc/state.h"

#include <glib.h>

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct LiveCtx {
    GMainLoop     *loop;
    TdcController *ctrl;
    int            stage;
    bool           passed;
    bool           timed_out;
} LiveCtx;

static TdcError noop_qr_consumer(const char *payload, size_t len, void *user_data)
{
    (void)user_data;
    assert(payload != NULL && len > 0u);
    return TDC_OK;
}

static uint64_t now_us(void)
{
    return tdc_clock_monotonic_ns() / 1000ULL;
}

static void advance_stage(LiveCtx *ctx)
{
    const TdcStateSnapshot *snap = tdc_controller_snapshot(ctx->ctrl);
    TdcPresentation pres = tdc_controller_presentation(ctx->ctrl);

    if (ctx->stage == 0) {
        /* Wait for real PipeWire registration + ADB check + initial config load. */
        if (snap->camera.registration == TDC_PW_REG_REGISTERED
            && snap->microphone.registration == TDC_PW_REG_REGISTERED
            && (snap->adb.state == TDC_ADB_GUARD_COMPATIBLE
                || snap->adb.state == TDC_ADB_GUARD_NO_SERVER)
            && snap->config_state.report.status == TDC_CONFIG_MISSING) {
            printf("Live Backend Stage 0 OK: cam_node=%u mic_node=%u adb_proto=%u\n",
                   snap->camera.node_id, snap->microphone.node_id,
                   snap->adb.client_protocol_version);
            assert(pres.can_test_camera && pres.can_test_microphone);

            /* Stage 1: Patch preference and atomically save config to temp file! */
            TdcCommand pcmd;
            memset(&pcmd, 0, sizeof(pcmd));
            pcmd.kind = TDC_CMD_PATCH_SETTING;
            pcmd.issued_at_us = now_us();
            pcmd.data.patch.setting = TDC_SETTING_APPEARANCE;
            pcmd.data.patch.value.color_scheme = TDC_COLOR_DARK;
            assert(tdc_controller_dispatch(ctx->ctrl, &pcmd) == TDC_OK);

            TdcCommand scmd;
            memset(&scmd, 0, sizeof(scmd));
            scmd.kind = TDC_CMD_SAVE_CONFIG;
            scmd.issued_at_us = now_us();
            assert(tdc_controller_dispatch(ctx->ctrl, &scmd) == TDC_OK);
            ctx->stage = 1;
        }
    } else if (ctx->stage == 1) {
        if (!snap->config_state.save_in_progress && !snap->config_state.dirty) {
            printf("Live Backend Stage 1 OK: atomic TOML config saved\n");
            /* Stage 2: Run real independent PipeWire Camera receiver test via controller! */
            TdcCommand tcmd;
            memset(&tcmd, 0, sizeof(tcmd));
            tcmd.kind = TDC_CMD_START_RECEIVER_TEST;
            tcmd.issued_at_us = now_us();
            tcmd.data.receiver_test.output = TDC_OUTPUT_CAMERA;
            assert(tdc_controller_dispatch(ctx->ctrl, &tcmd) == TDC_OK);
            ctx->stage = 2;
        }
    } else if (ctx->stage == 2) {
        if (snap->receiver_test == TDC_TEST_PASSED) {
            printf("Live Backend Stage 2 OK: camera receiver test PASSED (bufs=%llu)\n",
                   (unsigned long long)snap->diagnostics.camera_test.evidence.buffers_received_count.value);
            assert(snap->diagnostics.camera_test.evidence_tier == TDC_EVIDENCE_LOCAL_RECEIVER);
            assert(snap->diagnostics.camera_test.evidence.stopped_slate_verified.value);

            /* Stage 3: Run real independent PipeWire Microphone receiver test via controller! */
            TdcCommand tcmd;
            memset(&tcmd, 0, sizeof(tcmd));
            tcmd.kind = TDC_CMD_START_RECEIVER_TEST;
            tcmd.issued_at_us = now_us();
            tcmd.data.receiver_test.output = TDC_OUTPUT_MICROPHONE;
            assert(tdc_controller_dispatch(ctx->ctrl, &tcmd) == TDC_OK);
            ctx->stage = 3;
        }
    } else if (ctx->stage == 3) {
        if (snap->receiver_test == TDC_TEST_PASSED) {
            printf("Live Backend Stage 3 OK: mic receiver test PASSED (bufs=%llu)\n",
                   (unsigned long long)snap->diagnostics.mic_test.evidence.buffers_received_count.value);
            assert(snap->diagnostics.mic_test.evidence_tier == TDC_EVIDENCE_LOCAL_RECEIVER);
            assert(snap->diagnostics.mic_test.evidence.stopped_silence_verified.value);

            /* Stage 4: Exercise live QR wait subscription + clean cancel & secret scrub. */
            char qr_inst[TDC_QR_INSTANCE_MAX] = {0};
            TdcPairingSecret *qr_sec = NULL;
            assert(tdc_pairing_secret_create_qr(qr_inst, noop_qr_consumer, NULL, &qr_sec) == TDC_OK);
            assert(qr_sec != NULL);

            TdcCommand qcmd;
            memset(&qcmd, 0, sizeof(qcmd));
            qcmd.kind = TDC_CMD_PAIR_AND_CONNECT;
            qcmd.issued_at_us = now_us();
            qcmd.data.pair.method = TDC_PAIR_QR;
            snprintf(qcmd.data.pair.qr_instance, sizeof(qcmd.data.pair.qr_instance), "%s", qr_inst);
            qcmd.data.pair.secret = &qr_sec;
            assert(tdc_controller_dispatch(ctx->ctrl, &qcmd) == TDC_OK);
            assert(qr_sec == NULL);

            const TdcStateSnapshot *qsnap = tdc_controller_snapshot(ctx->ctrl);
            assert(qsnap->pairing.stage == TDC_PAIR_WAITING_FOR_SERVICE);

            TdcCommand ccmd;
            memset(&ccmd, 0, sizeof(ccmd));
            ccmd.kind = TDC_CMD_CANCEL_PAIRING;
            ccmd.issued_at_us = now_us();
            ccmd.data.cancel_pair = qsnap->pairing.token;
            assert(tdc_controller_dispatch(ctx->ctrl, &ccmd) == TDC_OK);
            assert(tdc_controller_snapshot(ctx->ctrl)->pairing.stage == TDC_PAIR_CANCELED);
            printf("Live Backend Stage 4 OK: QR wait start + cancel + secret scrub\n");

            /* Stage 5: Verify executable-relative scrcpy-tdc & server resolution from /tmp CWD. */
            TdcCommand dep_patch;
            memset(&dep_patch, 0, sizeof(dep_patch));
            dep_patch.kind = TDC_CMD_PATCH_SETTING;
            dep_patch.issued_at_us = now_us();
            dep_patch.data.patch.setting = TDC_SETTING_ADB_OVERRIDE;
            dep_patch.data.patch.value.dependency.mode = TDC_DEPENDENCY_CUSTOM;
            snprintf(dep_patch.data.patch.value.dependency.path,
                     sizeof(dep_patch.data.patch.value.dependency.path),
                     "/usr/bin/adb");
            assert(tdc_controller_dispatch(ctx->ctrl, &dep_patch) == TDC_OK);

            TdcCommand dcmd;
            memset(&dcmd, 0, sizeof(dcmd));
            dcmd.kind = TDC_CMD_APPLY_DEPENDENCIES;
            dcmd.issued_at_us = now_us();
            assert(tdc_controller_dispatch(ctx->ctrl, &dcmd) == TDC_OK);
            ctx->stage = 4;
        }
    } else if (ctx->stage == 4) {
        if (!snap->dependencies.applying && snap->dependencies.adb_verified) {
            printf("Live Backend Stage 5 OK: deps from /tmp CWD client=%d server=%d\n",
                   snap->dependencies.managed_client_verified ? 1 : 0,
                   snap->dependencies.server_verified ? 1 : 0);
            assert(snap->dependencies.managed_client_verified);
            assert(snap->dependencies.server_verified);
            ctx->passed = true;
            g_main_loop_quit(ctx->loop);
        }
    }
}

static void on_backend_wake(void *user_data)
{
    advance_stage((LiveCtx *)user_data);
}

static gboolean on_timeout(gpointer user_data)
{
    LiveCtx *ctx = (LiveCtx *)user_data;
    ctx->timed_out = true;
    const TdcStateSnapshot *snap = tdc_controller_snapshot(ctx->ctrl);
    fprintf(stderr, "TIMEOUT at stage=%d cam_reg=%d mic_reg=%d adb=%d cfg=%d rx=%d\n",
            ctx->stage, (int)snap->camera.registration, (int)snap->microphone.registration,
            (int)snap->adb.state, (int)snap->config_state.report.status,
            (int)snap->receiver_test);
    g_main_loop_quit(ctx->loop);
    return G_SOURCE_REMOVE;
}

int main(void)
{
    /* Run from /tmp to prove /proc/self/exe resolution works from any working directory. */
    assert(chdir("/tmp") == 0);

    char dir[] = "/tmp/tdc_live_cfg_XXXXXX";
    assert(mkdtemp(dir) != NULL);
    char cfg_path[512];
    snprintf(cfg_path, sizeof(cfg_path), "%s/config.toml", dir);

    GMainContext *gctx = g_main_context_default();
    GMainLoop *loop = g_main_loop_new(gctx, FALSE);

    LiveCtx lctx;
    memset(&lctx, 0, sizeof(lctx));
    lctx.loop = loop;

    TdcLinuxBackendOpts opts = {
        .main_context = gctx,
        .enable_pipewire = true,
        .enable_avahi = true,
        .config_path = cfg_path,
        .on_state_event = on_backend_wake,
        .on_preview_ready = NULL,
        .hook_user_data = &lctx,
    };

    TdcLinuxBackend *backend = tdc_linux_backend_create(&opts);
    assert(backend != NULL);

    lctx.ctrl = tdc_controller_create(tdc_linux_backend_as_backend(backend));
    assert(lctx.ctrl != NULL);
    tdc_linux_backend_bind_controller(backend, lctx.ctrl);

    /* Kick off real startup commands: check ADB + reload config + refresh discovery. */
    TdcCommand c1 = { .kind = TDC_CMD_CHECK_ADB, .issued_at_us = now_us() };
    TdcCommand c2 = { .kind = TDC_CMD_RELOAD_CONFIG, .issued_at_us = now_us() };
    TdcCommand c3 = { .kind = TDC_CMD_REFRESH_DISCOVERY, .issued_at_us = now_us() };
    assert(tdc_controller_dispatch(lctx.ctrl, &c1) == TDC_OK);
    assert(tdc_controller_dispatch(lctx.ctrl, &c2) == TDC_OK);
    assert(tdc_controller_dispatch(lctx.ctrl, &c3) == TDC_OK);

    guint tid = g_timeout_add_seconds(12, on_timeout, &lctx);
    g_main_loop_run(loop);
    if (!lctx.timed_out) {
        g_source_remove(tid);
    }

    bool ok = lctx.passed;

    TdcCommand shut = { .kind = TDC_CMD_SHUTDOWN, .issued_at_us = now_us() };
    (void)tdc_controller_dispatch(lctx.ctrl, &shut);
    tdc_controller_destroy(lctx.ctrl);
    tdc_linux_backend_destroy(backend);
    g_main_loop_unref(loop);

    unlink(cfg_path);
    rmdir(dir);

    assert(ok);
    puts("test_linux_backend_live: PASS");
    return 0;
}
