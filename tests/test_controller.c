#include "fake_backend.h"
#include "tdc/commands.h"
#include "tdc/config.h"
#include "tdc/device.h"
#include "tdc/events.h"
#include "tdc/preview.h"
#include "tdc/state.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static TdcError noop_qr_consumer(const char *payload, size_t len, void *user_data)
{
    (void)user_data;
    assert(payload != NULL && len > 0u);
    assert(strncmp(payload, "WIFI:T:ADB;S:studio-", 20u) == 0);
    return TDC_OK;
}

static void run_adb_check(TdcController *ctrl, TdcFakeBackend *fb, uint64_t t_us)
{
    TdcCommand cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = TDC_CMD_CHECK_ADB;
    cmd.issued_at_us = t_us;
    assert(tdc_controller_dispatch(ctrl, &cmd) == TDC_OK);

    const TdcFakeSubmittedRequest *req = tdc_fake_backend_last_request(fb);
    assert(req != NULL && req->kind == TDC_REQ_CHECK_ADB);

    TdcEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = TDC_EVENT_ADB_CHECKED;
    ev.origin = TDC_ORIGIN_ADB_GUARD;
    ev.token = req->token;
    ev.sequence = 1u;
    ev.observed_at_us = t_us + 1000ULL;
    ev.error = TDC_OK;
    ev.data.adb.state = TDC_ADB_GUARD_COMPATIBLE;
    ev.data.adb.client_protocol_version = 41u;
    ev.data.adb.server_protocol_version = 41u;
    ev.data.adb.server_version_known = true;
    tdc_fake_backend_emit(fb, &ev);
}

static void run_refresh_single_usb(TdcController *ctrl, TdcFakeBackend *fb, uint64_t t_us)
{
    TdcCommand cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = TDC_CMD_REFRESH_DEVICES;
    cmd.issued_at_us = t_us;
    assert(tdc_controller_dispatch(ctrl, &cmd) == TDC_OK);

    const TdcFakeSubmittedRequest *req = tdc_fake_backend_last_request(fb);
    assert(req != NULL && req->kind == TDC_REQ_REFRESH_DEVICES);

    TdcEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = TDC_EVENT_DEVICE_INVENTORY;
    ev.origin = TDC_ORIGIN_ADB_TRACKER;
    ev.token = req->token;
    ev.sequence = 1u;
    ev.observed_at_us = t_us + 1000ULL;
    ev.error = TDC_OK;
    ev.data.inventory.count = 1u;
    TdcDevice *d = &ev.data.inventory.devices[0];
    d->transport.kind = TDC_TRANSPORT_USB;
    d->transport.has_adb_transport_id = true;
    d->transport.adb_transport_id = 4u;
    strcpy(d->transport.serial, "R5CX123456");
    d->state = TDC_DEV_AUTHORIZED;
    strcpy(d->identity.value, "usb:R5CX123456");
    d->identity_verified = true;
    strcpy(d->model, "SM_S911U1");
    tdc_fake_backend_emit(fb, &ev);
}

static void emit_probe_capabilities(TdcFakeBackend *fb,
                                    const TdcStateSnapshot *snap,
                                    uint64_t t_us)
{
    TdcEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = TDC_EVENT_PROBE_COMPLETED;
    ev.origin = TDC_ORIGIN_CAPABILITY_PROBE;
    ev.token = snap->operations[TDC_OP_PROBE].token;
    ev.sequence = 1u;
    ev.observed_at_us = t_us;
    ev.error = TDC_OK;

    TdcCapabilities *c = &ev.data.capabilities;
    c->token = tdc_state_probe_token(snap);
    c->camera_supported = true;
    c->screen_supported = true;
    c->phone_mic_supported = true;
    c->camera_count = 1u;
    c->cameras[0].camera.kind = TDC_CAMERA_LOGICAL;
    strcpy(c->cameras[0].camera.camera_id, "0");
    c->cameras[0].facing = TDC_CAMERA_FACING_BACK;
    c->cameras[0].size_count = 1u;
    c->cameras[0].sizes[0] = (TdcCaptureSize){ .size = {1280u, 720u}, .max_fps = 30u, .max_fps_known = true };
    c->display_count = 1u;
    c->displays[0].display_id = 0u;
    strcpy(c->displays[0].name, "Built-in");
    c->displays[0].native_size = (TdcSize){1080u, 2400u};
    tdc_fake_backend_emit(fb, &ev);
}

static void load_config(TdcController *ctrl, TdcFakeBackend *fb,
                        const TdcConfig *config)
{
    TdcCommand cmd = { .kind = TDC_CMD_RELOAD_CONFIG, .issued_at_us = 1000u };
    TdcEvent ev;

    assert(tdc_controller_dispatch(ctrl, &cmd) == TDC_OK);
    memset(&ev, 0, sizeof(ev));
    ev.kind = TDC_EVENT_CONFIG_LOADED;
    ev.origin = TDC_ORIGIN_CONFIG_STORE;
    ev.token = tdc_fake_backend_last_request(fb)->token;
    ev.sequence = 1u;
    ev.observed_at_us = 2000u;
    ev.data.config_loaded.report.status = config != NULL ? TDC_CONFIG_LOADED
                                                         : TDC_CONFIG_MISSING;
    ev.data.config_loaded.report.source_schema_version = TDC_CONFIG_SCHEMA_VERSION;
    if (config != NULL) {
        ev.data.config_loaded.config = *config;
    } else {
        tdc_config_defaults(&ev.data.config_loaded.config);
    }
    tdc_fake_backend_emit(fb, &ev);
}

static TdcDevice phone(TdcTransportKind kind, const char *serial, uint64_t id)
{
    TdcDevice d;

    memset(&d, 0, sizeof(d));
    d.transport.kind = kind;
    strcpy(d.transport.serial, serial);
    d.transport.has_adb_transport_id = true;
    d.transport.adb_transport_id = id;
    d.state = TDC_DEV_AUTHORIZED;
    strcpy(d.identity.value, "R5CX123456");
    d.identity_verified = true;
    return d;
}

static void list_devices(TdcController *ctrl, TdcFakeBackend *fb,
                         const TdcDevice *devices, size_t count)
{
    TdcCommand cmd = { .kind = TDC_CMD_REFRESH_DEVICES, .issued_at_us = 3000u };
    TdcEvent ev;

    assert(tdc_controller_dispatch(ctrl, &cmd) == TDC_OK);
    memset(&ev, 0, sizeof(ev));
    ev.kind = TDC_EVENT_DEVICE_INVENTORY;
    ev.origin = TDC_ORIGIN_ADB_TRACKER;
    ev.token = tdc_fake_backend_last_request(fb)->token;
    ev.sequence = 1u;
    ev.observed_at_us = 4000u;
    ev.data.inventory.count = count;
    memcpy(ev.data.inventory.devices, devices, count * sizeof(*devices));
    tdc_fake_backend_emit(fb, &ev);
}

/* Source settings of a wireless phone return in the next session, even though
 * its address and port have changed. */
static void test_settings_survive_restart(void)
{
    static TdcFakeBackend fb;
    static TdcConfig saved;
    const TdcStateSnapshot *snap;
    const TdcFakeSubmittedRequest *req;
    TdcController *ctrl;
    TdcDevice wifi = phone(TDC_TRANSPORT_WIFI, "192.168.1.50:41235", 7u);

    tdc_fake_backend_init(&fb);
    ctrl = tdc_controller_create(&fb.base);
    load_config(ctrl, &fb, NULL);
    list_devices(ctrl, &fb, &wifi, 1u);
    snap = tdc_controller_snapshot(ctrl);
    assert(snap->has_selection);
    assert(!snap->config_state.dirty); /* Nothing was edited yet. */

    TdcCommand cmd = { .kind = TDC_CMD_PATCH_SETTING, .issued_at_us = 5000u };
    cmd.data.patch.setting = TDC_SETTING_AUDIO_SOURCE;
    cmd.data.patch.value.audio_source = TDC_AUDIO_PHONE_MIC;
    assert(tdc_controller_dispatch(ctrl, &cmd) == TDC_OK);
    cmd.data.patch.setting = TDC_SETTING_OUTPUT_ROTATION;
    cmd.data.patch.value.rotation = TDC_ROTATION_90;
    assert(tdc_controller_dispatch(ctrl, &cmd) == TDC_OK);
    assert(snap->config_state.dirty);

    TdcCommand save = { .kind = TDC_CMD_SAVE_CONFIG, .issued_at_us = 6000u };
    assert(tdc_controller_dispatch(ctrl, &save) == TDC_OK);
    req = tdc_fake_backend_last_request(&fb);
    assert(req->kind == TDC_REQ_SAVE_CONFIG);
    assert(req->data.config_save.config.device_count == 1u);
    saved = req->data.config_save.config;
    tdc_controller_destroy(ctrl);
    tdc_fake_backend_destroy(&fb);

    tdc_fake_backend_init(&fb);
    ctrl = tdc_controller_create(&fb.base);
    load_config(ctrl, &fb, &saved);
    wifi = phone(TDC_TRANSPORT_WIFI, "192.168.1.63:37999", 1u);
    list_devices(ctrl, &fb, &wifi, 1u);
    snap = tdc_controller_snapshot(ctrl);
    assert(snap->has_selection && !snap->config_state.dirty);
    assert(snap->profiles.draft.value.audio_source == TDC_AUDIO_PHONE_MIC);
    assert(snap->composition.transform.rotation == TDC_ROTATION_90);
    tdc_controller_destroy(ctrl);
    tdc_fake_backend_destroy(&fb);

    /* The same phone on both transports stays unambiguous. */
    TdcDevice both[2] = { wifi, phone(TDC_TRANSPORT_USB, "R5CX123456", 2u) };
    tdc_fake_backend_init(&fb);
    ctrl = tdc_controller_create(&fb.base);
    load_config(ctrl, &fb, &saved);
    list_devices(ctrl, &fb, both, 2u);
    snap = tdc_controller_snapshot(ctrl);
    size_t index;
    assert(tdc_state_selected_device(snap, &index) == TDC_OK);
    assert(snap->devices.devices[index].transport.kind == TDC_TRANSPORT_USB);
    tdc_controller_destroy(ctrl);
    tdc_fake_backend_destroy(&fb);
}

int main(void)
{
    test_settings_survive_restart();

    TdcFakeBackend fb;
    tdc_fake_backend_init(&fb);

    TdcController *ctrl = tdc_controller_create(&fb.base);
    assert(ctrl != NULL);

    /* 1. Initial state: stopped, visible preview, unmuted, never auto-starting. */
    const TdcStateSnapshot *snap = tdc_controller_snapshot(ctrl);
    TdcPresentation pres = tdc_controller_presentation(ctrl);
    assert(snap->session == TDC_SESSION_STOPPED);
    assert(!snap->explicit_start_active);
    assert(!snap->publication.muted);
    assert(!snap->preview.hidden);
    assert(pres.capture == TDC_CAPTURE_STATUS_STOPPED);
    assert(!pres.can_start);

    /* 2. ADB check + USB device inventory -> auto-select + probe -> READY (still NOT live!). */
    run_adb_check(ctrl, &fb, 100000ULL);
    run_refresh_single_usb(ctrl, &fb, 200000ULL);
    snap = tdc_controller_snapshot(ctrl);
    assert(snap->has_selection);
    assert(!snap->explicit_start_active);

    if (!snap->operations[TDC_OP_PROBE].active) {
        TdcCommand pcmd;
        memset(&pcmd, 0, sizeof(pcmd));
        pcmd.kind = TDC_CMD_PROBE_DEVICE;
        pcmd.issued_at_us = 250000ULL;
        pcmd.data.probe = snap->selected;
        assert(tdc_controller_dispatch(ctrl, &pcmd) == TDC_OK);
        snap = tdc_controller_snapshot(ctrl);
    }
    assert(snap->operations[TDC_OP_PROBE].active);
    emit_probe_capabilities(&fb, snap, 300000ULL);

    snap = tdc_controller_snapshot(ctrl);
    pres = tdc_controller_presentation(ctrl);
    assert(snap->has_capabilities);
    assert(snap->session == TDC_SESSION_READY);
    assert(!snap->explicit_start_active); /* Discovery NEVER auto-starts capture! */
    assert(pres.can_start);

    /* Enable phone microphone before starting capture so audio & mute gates are exercised. */
    TdcCommand mic_cmd;
    memset(&mic_cmd, 0, sizeof(mic_cmd));
    mic_cmd.kind = TDC_CMD_PATCH_SETTING;
    mic_cmd.issued_at_us = 350000ULL;
    mic_cmd.data.patch.setting = TDC_SETTING_AUDIO_SOURCE;
    mic_cmd.data.patch.value.audio_source = TDC_AUDIO_PHONE_MIC;
    assert(tdc_controller_dispatch(ctrl, &mic_cmd) == TDC_OK);

    /* 3. Explicit Start Capture -> Starting -> Live. */
    tdc_fake_backend_reset_log(&fb);
    TdcCommand start_cmd;
    memset(&start_cmd, 0, sizeof(start_cmd));
    start_cmd.kind = TDC_CMD_START_CAPTURE;
    start_cmd.issued_at_us = 400000ULL;
    assert(tdc_controller_dispatch(ctrl, &start_cmd) == TDC_OK);

    snap = tdc_controller_snapshot(ctrl);
    assert(snap->explicit_start_active);
    assert(snap->session == TDC_SESSION_STARTING);
    assert(!snap->publication.muted);
    bool found_start_req = false;
    for (size_t i = 0u; i < fb.request_count; ++i) {
        if (fb.requests[i].kind == TDC_REQ_START_SESSION) {
            found_start_req = true;
            break;
        }
    }
    assert(found_start_req);

    TdcSessionToken live_tok = tdc_state_session_token(snap);
    TdcOperationToken op_tok = snap->operations[TDC_OP_SESSION].token;

    TdcEvent started_ev;
    memset(&started_ev, 0, sizeof(started_ev));
    started_ev.kind = TDC_EVENT_SESSION_STARTED;
    started_ev.origin = TDC_ORIGIN_SESSION;
    started_ev.token = op_tok;
    started_ev.sequence = 1u;
    started_ev.observed_at_us = 450000ULL;
    started_ev.data.session_started.effective.valid = true;
    started_ev.data.session_started.effective.token = live_tok;
    started_ev.data.session_started.effective.applied_draft_rev = snap->active_plan.profile.draft_rev;
    started_ev.data.session_started.effective.applied_validated_rev = snap->active_plan.profile.validated_rev;
    started_ev.data.session_started.effective.actual = snap->active_plan.profile.requested;
    started_ev.data.session_started.effective.start_options = snap->active_plan.start_options;
    started_ev.data.session_started.video_epoch = snap->revisions.video_epoch;
    started_ev.data.session_started.initial_size = (TdcSize){1280u, 720u};
    started_ev.data.session_started.video_enabled = true;
    started_ev.data.session_started.audio_enabled = true;
    tdc_fake_backend_emit(&fb, &started_ev);

    snap = tdc_controller_snapshot(ctrl);
    TdcEvent vframe_ev;
    memset(&vframe_ev, 0, sizeof(vframe_ev));
    vframe_ev.kind = TDC_EVENT_VIDEO_FRAME_READY;
    vframe_ev.origin = TDC_ORIGIN_VIDEO_PIPELINE;
    vframe_ev.token = op_tok;
    vframe_ev.sequence = 2u;
    vframe_ev.observed_at_us = 480000ULL;
    vframe_ev.data.video_frame.video_epoch = snap->revisions.video_epoch;
    vframe_ev.data.video_frame.frame_sequence = 1u;
    vframe_ev.data.video_frame.source_size = (TdcSize){1280u, 720u};
    vframe_ev.data.video_frame.keyframe = true;
    tdc_fake_backend_emit(&fb, &vframe_ev);

    snap = tdc_controller_snapshot(ctrl);
    assert(snap->session == TDC_SESSION_LIVE);
    assert(snap->video_content == TDC_VIDEO_CONTENT_LIVE_FRAME);

    /* 4. Live controls (Mirror, Mute) apply immediately without restarting capture! */
    size_t reqs_before_live = fb.request_count;
    TdcCommand mir_cmd;
    memset(&mir_cmd, 0, sizeof(mir_cmd));
    mir_cmd.kind = TDC_CMD_PATCH_SETTING;
    mir_cmd.issued_at_us = 500000ULL;
    mir_cmd.data.patch.setting = TDC_SETTING_MIRROR;
    mir_cmd.data.patch.value.bool_value = true;
    assert(tdc_controller_dispatch(ctrl, &mir_cmd) == TDC_OK);
    assert(fb.composition_count >= 1u && fb.last_composition.transform.mirror);
    assert(fb.request_count == reqs_before_live); /* Zero session restart! */

    TdcCommand mute_cmd;
    memset(&mute_cmd, 0, sizeof(mute_cmd));
    mute_cmd.kind = TDC_CMD_PATCH_SETTING;
    mute_cmd.issued_at_us = 510000ULL;
    mute_cmd.data.patch.setting = TDC_SETTING_MUTE_OUTPUT;
    mute_cmd.data.patch.value.bool_value = true;
    assert(tdc_controller_dispatch(ctrl, &mute_cmd) == TDC_OK);
    assert(fb.muted);
    assert(tdc_controller_snapshot(ctrl)->publication.muted);
    assert(!tdc_state_audio_eligible(tdc_controller_snapshot(ctrl)));

    /* Next-start setting (Presentation Pacing) sets next_start_changes without restarting! */
    TdcCommand pace_cmd;
    memset(&pace_cmd, 0, sizeof(pace_cmd));
    pace_cmd.kind = TDC_CMD_PATCH_SETTING;
    pace_cmd.issued_at_us = 520000ULL;
    pace_cmd.data.patch.setting = TDC_SETTING_PRESENTATION_PACING;
    pace_cmd.data.patch.value.pacing = TDC_PACING_MINIMUM;
    assert(tdc_controller_dispatch(ctrl, &pace_cmd) == TDC_OK);
    pres = tdc_controller_presentation(ctrl);
    assert(pres.next_start_changes);
    assert(tdc_controller_snapshot(ctrl)->session == TDC_SESSION_LIVE);

    /* Stop-required setting (Video Source) MUST be rejected while live! */
    TdcCommand src_cmd;
    memset(&src_cmd, 0, sizeof(src_cmd));
    src_cmd.kind = TDC_CMD_PATCH_SETTING;
    src_cmd.issued_at_us = 530000ULL;
    src_cmd.data.patch.setting = TDC_SETTING_VIDEO_SOURCE;
    src_cmd.data.patch.value.video_source = TDC_SOURCE_SCREEN;
    assert(tdc_controller_dispatch(ctrl, &src_cmd) != TDC_OK);

    /* 5. Synchronous Stop invalidation (INV-06): bumps session_gen/preview_vis_gen
     * and calls invalidate_session_sync() BEFORE asynchronous backend teardown! */
    TdcGeneration pre_stop_gen = tdc_controller_snapshot(ctrl)->revisions.session_gen;
    TdcPreviewToken pre_stop_ptok = tdc_state_preview_token(tdc_controller_snapshot(ctrl));
    uint32_t inv_before = fb.invalidate_count;

    TdcCommand stop_cmd;
    memset(&stop_cmd, 0, sizeof(stop_cmd));
    stop_cmd.kind = TDC_CMD_STOP_CAPTURE;
    stop_cmd.issued_at_us = 600000ULL;
    assert(tdc_controller_dispatch(ctrl, &stop_cmd) == TDC_OK);

    snap = tdc_controller_snapshot(ctrl);
    assert(fb.invalidate_count > inv_before);
    assert(snap->revisions.session_gen > pre_stop_gen);
    assert(!snap->explicit_start_active);
    assert(!tdc_state_preview_eligible(snap, pre_stop_ptok));
    assert(snap->video_content == TDC_VIDEO_CONTENT_STOPPED_SLATE);

    /* 6. Stale frame event carrying old session_gen MUST be rejected! */
    TdcEvent stale_ev = vframe_ev;
    stale_ev.sequence = 3u;
    stale_ev.observed_at_us = 650000ULL;
    tdc_fake_backend_emit(&fb, &stale_ev);
    snap = tdc_controller_snapshot(ctrl);
    assert(snap->video_content == TDC_VIDEO_CONTENT_STOPPED_SLATE);

    /* Complete stop -> READY, then verify explicit new Start resets mute! */
    TdcEvent stopped_ev;
    memset(&stopped_ev, 0, sizeof(stopped_ev));
    stopped_ev.kind = TDC_EVENT_SESSION_STOPPED;
    stopped_ev.origin = TDC_ORIGIN_SESSION;
    stopped_ev.token = snap->operations[TDC_OP_TEARDOWN].token;
    stopped_ev.sequence = 1u;
    stopped_ev.observed_at_us = 700000ULL;
    tdc_fake_backend_emit(&fb, &stopped_ev);

    start_cmd.issued_at_us = 800000ULL;
    assert(tdc_controller_dispatch(ctrl, &start_cmd) == TDC_OK);
    assert(!tdc_controller_snapshot(ctrl)->publication.muted);
    assert(!fb.muted); /* Explicit new Start MUST start unmuted! */

    /* 7. Single-use pairing secret move & scrub even on invalid/rejected pair command! */
    char code[TDC_PAIR_CODE_MAX] = "123456";
    TdcPairingSecret *sec = NULL;
    assert(tdc_pairing_secret_from_code(code, &sec) == TDC_OK);
    assert(sec != NULL);
    TdcCommand pair_cmd;
    memset(&pair_cmd, 0, sizeof(pair_cmd));
    pair_cmd.kind = TDC_CMD_PAIR_AND_CONNECT;
    pair_cmd.issued_at_us = 850000ULL;
    pair_cmd.data.pair.method = TDC_PAIR_CODE;
    pair_cmd.data.pair.pairing.kind = TDC_TARGET_NONE; /* Invalid target -> rejected */
    pair_cmd.data.pair.secret = &sec;
    assert(tdc_controller_dispatch(ctrl, &pair_cmd) != TDC_OK);
    assert(sec == NULL); /* Secret MUST have been consumed & scrubbed on rejection! */

    /* 8. Stop capture before config reload, then test future-schema write-protection (INV-19). */
    stop_cmd.issued_at_us = 860000ULL;
    assert(tdc_controller_dispatch(ctrl, &stop_cmd) == TDC_OK);
    stopped_ev.token = tdc_controller_snapshot(ctrl)->operations[TDC_OP_TEARDOWN].token;
    stopped_ev.observed_at_us = 870000ULL;
    tdc_fake_backend_emit(&fb, &stopped_ev);

    TdcCommand reload_cmd;
    memset(&reload_cmd, 0, sizeof(reload_cmd));
    reload_cmd.kind = TDC_CMD_RELOAD_CONFIG;
    reload_cmd.issued_at_us = 890000ULL;
    assert(tdc_controller_dispatch(ctrl, &reload_cmd) == TDC_OK);

    const TdcFakeSubmittedRequest *load_req = tdc_fake_backend_last_request(&fb);
    assert(load_req != NULL && load_req->kind == TDC_REQ_LOAD_CONFIG);

    TdcEvent cfg_ev;
    memset(&cfg_ev, 0, sizeof(cfg_ev));
    cfg_ev.kind = TDC_EVENT_CONFIG_LOADED;
    cfg_ev.origin = TDC_ORIGIN_CONFIG_STORE;
    cfg_ev.token = load_req->token;
    cfg_ev.sequence = 1u;
    cfg_ev.observed_at_us = 900000ULL;
    cfg_ev.error = TDC_ERR_CONFIG_FUTURE;
    cfg_ev.data.config_loaded.report.status = TDC_CONFIG_FUTURE_VERSION;
    cfg_ev.data.config_loaded.report.source_schema_version = 99u;
    cfg_ev.data.config_loaded.report.write_protected = true;
    tdc_config_defaults(&cfg_ev.data.config_loaded.config);
    tdc_fake_backend_emit(&fb, &cfg_ev);

    assert(tdc_controller_presentation(ctrl).config_write_protected);
    TdcCommand save_cmd;
    memset(&save_cmd, 0, sizeof(save_cmd));
    save_cmd.kind = TDC_CMD_SAVE_CONFIG;
    save_cmd.issued_at_us = 950000ULL;
    assert(tdc_controller_dispatch(ctrl, &save_cmd) == TDC_ERR_CONFIG_READ_ONLY);

    /* 9. QR pairing end-to-end: studio-* pairing -> [guid=adb-*] -> GUID-based
     * post-pair auto-connect -> mDNS TLS device authorization match. */
    {
        TdcFakeBackend qfb;
        tdc_fake_backend_init(&qfb);
        TdcController *qctrl = tdc_controller_create(&qfb.base);
        assert(qctrl != NULL);

        run_adb_check(qctrl, &qfb, 100000ULL);

        /* Start discovery subscription and advertise phone's _adb-tls-connect._tcp. */
        TdcCommand disc_cmd;
        memset(&disc_cmd, 0, sizeof(disc_cmd));
        disc_cmd.kind = TDC_CMD_REFRESH_DISCOVERY;
        disc_cmd.issued_at_us = 200000ULL;
        assert(tdc_controller_dispatch(qctrl, &disc_cmd) == TDC_OK);
        const TdcStateSnapshot *qsnap = tdc_controller_snapshot(qctrl);
        assert(qsnap->operations[TDC_OP_DISCOVERY].active);
        TdcOperationToken disc_tok = qsnap->operations[TDC_OP_DISCOVERY].token;

        TdcEvent connect_svc_ev;
        memset(&connect_svc_ev, 0, sizeof(connect_svc_ev));
        connect_svc_ev.kind = TDC_EVENT_DISCOVERY_BATCH;
        connect_svc_ev.origin = TDC_ORIGIN_AVAHI;
        connect_svc_ev.token = disc_tok;
        connect_svc_ev.sequence = 1u;
        connect_svc_ev.observed_at_us = 210000ULL;
        connect_svc_ev.data.discovery.provider = TDC_MDNS_PROVIDER_AVAHI;
        connect_svc_ev.data.discovery.count = 1u;
        TdcMdnsService *csvc = &connect_svc_ev.data.discovery.services[0];
        csvc->provider = TDC_MDNS_PROVIDER_AVAHI;
        csvc->type = TDC_MDNS_SERVICE_CONNECT;
        csvc->change = TDC_MDNS_UPSERT;
        strcpy(csvc->instance, "adb-pixel10-guid");
        csvc->endpoint.family = TDC_ADDRESS_IPV4;
        strcpy(csvc->endpoint.host, "192.168.0.50");
        csvc->endpoint.port = 41235u;
        csvc->seen_at_us = 210000ULL;
        csvc->expires_at_us = 60210000ULL;
        tdc_fake_backend_emit(&qfb, &connect_svc_ev);

        /* Start QR pairing with studio-* instance (different from adb-* connect instance). */
        char qr_inst[TDC_QR_INSTANCE_MAX] = {0};
        TdcPairingSecret *qr_sec = NULL;
        assert(tdc_pairing_secret_create_qr(qr_inst, noop_qr_consumer, NULL, &qr_sec) == TDC_OK);
        assert(qr_sec != NULL);

        TdcCommand qr_cmd;
        memset(&qr_cmd, 0, sizeof(qr_cmd));
        qr_cmd.kind = TDC_CMD_PAIR_AND_CONNECT;
        qr_cmd.issued_at_us = 250000ULL;
        qr_cmd.data.pair.method = TDC_PAIR_QR;
        strcpy(qr_cmd.data.pair.qr_instance, qr_inst);
        qr_cmd.data.pair.secret = &qr_sec;
        assert(tdc_controller_dispatch(qctrl, &qr_cmd) == TDC_OK);
        assert(qr_sec == NULL); /* Consumed by backend */

        qsnap = tdc_controller_snapshot(qctrl);
        assert(qsnap->pairing.stage == TDC_PAIR_WAITING_FOR_SERVICE);
        assert(qsnap->operations[TDC_OP_PAIR].active);
        TdcOperationToken pair_tok = qsnap->operations[TDC_OP_PAIR].token;
        const TdcFakeSubmittedRequest *qr_req = tdc_fake_backend_last_request(&qfb);
        assert(qr_req != NULL && qr_req->kind == TDC_REQ_PAIR_QR_WAIT);

        /* Phone scans QR and advertises _adb-tls-pairing._tcp with matching studio-* instance. */
        TdcEvent pair_svc_ev;
        memset(&pair_svc_ev, 0, sizeof(pair_svc_ev));
        pair_svc_ev.kind = TDC_EVENT_DISCOVERY_BATCH;
        pair_svc_ev.origin = TDC_ORIGIN_AVAHI;
        pair_svc_ev.token = disc_tok;
        pair_svc_ev.sequence = 2u;
        pair_svc_ev.observed_at_us = 300000ULL;
        pair_svc_ev.data.discovery.provider = TDC_MDNS_PROVIDER_AVAHI;
        pair_svc_ev.data.discovery.count = 1u;
        TdcMdnsService *psvc = &pair_svc_ev.data.discovery.services[0];
        psvc->provider = TDC_MDNS_PROVIDER_AVAHI;
        psvc->type = TDC_MDNS_SERVICE_PAIRING;
        psvc->change = TDC_MDNS_UPSERT;
        strcpy(psvc->instance, qr_inst);
        psvc->endpoint.family = TDC_ADDRESS_IPV4;
        strcpy(psvc->endpoint.host, "192.168.0.50");
        psvc->endpoint.port = 37123u;
        psvc->seen_at_us = 300000ULL;
        psvc->expires_at_us = 60300000ULL;
        tdc_fake_backend_emit(&qfb, &pair_svc_ev);

        qsnap = tdc_controller_snapshot(qctrl);
        assert(qsnap->pairing.stage == TDC_PAIR_PAIRING);
        assert(qsnap->pairing.pairing_endpoint_id != TDC_ENDPOINT_ID_NONE);

        /* Pairing succeeds with [guid=adb-pixel10-guid]: MUST auto-connect via GUID match! */
        tdc_fake_backend_reset_log(&qfb);
        TdcEvent paired_ev;
        memset(&paired_ev, 0, sizeof(paired_ev));
        paired_ev.kind = TDC_EVENT_PAIR_COMPLETED;
        paired_ev.origin = TDC_ORIGIN_PAIR_EXECUTOR;
        paired_ev.token = pair_tok;
        paired_ev.sequence = 1u;
        paired_ev.observed_at_us = 350000ULL;
        paired_ev.data.pair_completed.pairing_endpoint_id = qsnap->pairing.pairing_endpoint_id;
        paired_ev.data.pair_completed.result.paired = true;
        paired_ev.data.pair_completed.result.has_guid = true;
        strcpy(paired_ev.data.pair_completed.result.guid, "adb-pixel10-guid");
        tdc_fake_backend_emit(&qfb, &paired_ev);

        qsnap = tdc_controller_snapshot(qctrl);
        assert(qsnap->pairing.stage == TDC_PAIR_CONNECTING);
        assert(qsnap->operations[TDC_OP_CONNECT].active);
        const TdcFakeSubmittedRequest *conn_req = tdc_fake_backend_last_request(&qfb);
        assert(conn_req != NULL && conn_req->kind == TDC_REQ_CONNECT);

        /* Connect succeeds -> wait for authorization -> mDNS TLS device appears! */
        TdcEvent conn_ev;
        memset(&conn_ev, 0, sizeof(conn_ev));
        conn_ev.kind = TDC_EVENT_CONNECT_COMPLETED;
        conn_ev.origin = TDC_ORIGIN_PAIR_EXECUTOR;
        conn_ev.token = qsnap->operations[TDC_OP_CONNECT].token;
        conn_ev.sequence = 1u;
        conn_ev.observed_at_us = 400000ULL;
        conn_ev.data.connect_completed.connect_endpoint_id = qsnap->pairing.connect_endpoint_id;
        conn_ev.data.connect_completed.result.connected = true;
        conn_ev.data.connect_completed.result.has_endpoint = true;
        conn_ev.data.connect_completed.result.endpoint.family = TDC_ADDRESS_IPV4;
        strcpy(conn_ev.data.connect_completed.result.endpoint.host, "192.168.0.50");
        conn_ev.data.connect_completed.result.endpoint.port = 41235u;
        tdc_fake_backend_emit(&qfb, &conn_ev);

        qsnap = tdc_controller_snapshot(qctrl);
        assert(qsnap->pairing.stage == TDC_PAIR_WAITING_FOR_AUTHORIZATION);
        assert(qsnap->operations[TDC_OP_TRACK_DEVICES].active);

        TdcEvent dev_ev;
        memset(&dev_ev, 0, sizeof(dev_ev));
        dev_ev.kind = TDC_EVENT_DEVICE_INVENTORY;
        dev_ev.origin = TDC_ORIGIN_ADB_TRACKER;
        dev_ev.token = qsnap->operations[TDC_OP_TRACK_DEVICES].token;
        dev_ev.sequence = 1u;
        dev_ev.observed_at_us = 450000ULL;
        dev_ev.data.inventory.count = 1u;
        TdcDevice *wd = &dev_ev.data.inventory.devices[0];
        wd->transport.kind = TDC_TRANSPORT_WIFI;
        strcpy(wd->transport.serial, "adb-pixel10-guid._adb-tls-connect._tcp");
        strcpy(wd->adb_guid, "adb-pixel10-guid");
        strcpy(wd->model, "Pixel_10_Pro_XL");
        wd->has_endpoint = false;
        wd->state = TDC_DEV_AUTHORIZED;
        tdc_fake_backend_emit(&qfb, &dev_ev);

        qsnap = tdc_controller_snapshot(qctrl);
        assert(qsnap->pairing.stage == TDC_PAIR_COMPLETED);
        assert(qsnap->has_selection);

        tdc_controller_destroy(qctrl);
        tdc_fake_backend_destroy(&qfb);
    }

    tdc_controller_destroy(ctrl);
    tdc_fake_backend_destroy(&fb);
    puts("test_controller: PASS");
    return 0;
}
