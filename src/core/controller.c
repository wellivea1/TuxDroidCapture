#include "core_internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define TDC_WATCHDOG_INTERVAL_US UINT64_C(500000)
#define TDC_CAMERA_FRESHNESS_US  UINT64_C(3000000)
#define TDC_PCM_FRESHNESS_US     UINT64_C(1500000)
#define TDC_HEARTBEAT_TIMEOUT_US UINT64_C(10000000)

static TdcError launch_capture(TdcController *controller);
static TdcError start_probe(TdcController *controller,
                            TdcTransportSelection selection);
static TdcError capture_failure(TdcController *controller,
                                TdcError error,
                                bool reconnect);
static TdcError stop_capture(TdcController *controller);
static void update_foreground(TdcController *controller);
static void cancel_test(TdcController *controller, bool notify);
static void update_media_operations(TdcController *controller);

bool tdc_core_text(const char *text, size_t capacity, bool allow_empty)
{
    const unsigned char *bytes = (const unsigned char *)text;
    size_t i = 0;

    if (text == NULL || capacity == 0) {
        return false;
    }

    while (i < capacity) {
        unsigned char first = bytes[i++];
        uint32_t value;
        uint32_t minimum;
        size_t remaining;

        if (first == 0) {
            return allow_empty || i > 1u;
        }
        if (first < 0x80u) {
            continue;
        }
        if (first >= 0xc2u && first <= 0xdfu) {
            value = first & 0x1fu;
            minimum = 0x80u;
            remaining = 1;
        } else if (first >= 0xe0u && first <= 0xefu) {
            value = first & 0x0fu;
            minimum = 0x800u;
            remaining = 2;
        } else if (first >= 0xf0u && first <= 0xf4u) {
            value = first & 0x07u;
            minimum = 0x10000u;
            remaining = 3;
        } else {
            return false;
        }
        if (remaining > capacity - i) {
            return false;
        }
        while (remaining != 0) {
            unsigned char next = bytes[i++];

            if ((next & 0xc0u) != 0x80u) {
                return false;
            }
            value = (value << 6) | (uint32_t)(next & 0x3fu);
            --remaining;
        }
        if (value < minimum || value > 0x10ffffu
            || (value >= 0xd800u && value <= 0xdfffu)) {
            return false;
        }
    }
    return false;
}

static bool selection_equal(TdcTransportSelection a,
                            TdcTransportSelection b)
{
    return a.transport_key == b.transport_key
        && a.transport_incarnation == b.transport_incarnation;
}

static TdcTransportSelection selection_of(const TdcDevice *device)
{
    TdcTransportSelection selection;

    selection.transport_key = device->transport.transport_key;
    selection.transport_incarnation = device->transport.transport_incarnation;
    return selection;
}

static bool session_busy(const TdcStateSnapshot *state)
{
    return state->explicit_start_active
        || state->session == TDC_SESSION_STARTING
        || state->session == TDC_SESSION_LIVE
        || state->session == TDC_SESSION_WAITING
        || state->session == TDC_SESSION_RECONFIGURING
        || state->session == TDC_SESSION_RECONNECTING
        || state->session == TDC_SESSION_STOPPING;
}

static bool start_options_equal(const TdcStartOptions *a,
                                const TdcStartOptions *b)
{
    return a->preferred_output.width == b->preferred_output.width
        && a->preferred_output.height == b->preferred_output.height
        && a->preferred_output.fps == b->preferred_output.fps
        && a->pacing == b->pacing
        && a->v4l2_enabled == b->v4l2_enabled
        && strncmp(a->v4l2_device, b->v4l2_device,
                   TDC_V4L2_DEVICE_MAX) == 0;
}

static bool dependency_equal(const TdcDependencyOverride *a,
                             const TdcDependencyOverride *b)
{
    return a->mode == b->mode
        && strncmp(a->path, b->path, TDC_PATH_MAX) == 0;
}

static bool dependencies_equal(const TdcDependenciesConfig *a,
                               const TdcDependenciesConfig *b)
{
    return dependency_equal(&a->adb, &b->adb)
        && dependency_equal(&a->scrcpy, &b->scrcpy);
}

static TdcError device_error(const TdcDevice *device)
{
    switch (device->state) {
    case TDC_DEV_AUTHORIZED:
        return TDC_OK;
    case TDC_DEV_UNAUTHORIZED:
        return TDC_ERR_DEVICE_UNAUTHORIZED;
    case TDC_DEV_NO_PERMISSIONS:
        return TDC_ERR_DEVICE_NO_PERMISSIONS;
    case TDC_DEV_OFFLINE:
        return TDC_ERR_DEVICE_OFFLINE;
    default:
        return TDC_ERR_DEVICE_DISCONNECTED;
    }
}

TdcProbeToken tdc_state_probe_token(const TdcStateSnapshot *snapshot)
{
    TdcProbeToken token = {0};

    if (snapshot != NULL && snapshot->has_selection) {
        token.transport_key = snapshot->selected.transport_key;
        token.transport_incarnation =
            snapshot->selected.transport_incarnation;
        token.probe_rev = snapshot->revisions.probe_rev;
    }
    return token;
}

TdcPairToken tdc_state_pair_token(const TdcStateSnapshot *snapshot)
{
    return snapshot == NULL ? (TdcPairToken){0} : snapshot->pairing.token;
}

TdcSessionToken tdc_state_session_token(const TdcStateSnapshot *snapshot)
{
    TdcSessionToken token = {0};

    if (snapshot != NULL) {
        token.session_gen = snapshot->revisions.session_gen;
        token.launch_plan_rev = snapshot->revisions.launch_plan_rev;
    }
    return token;
}

TdcPreviewToken tdc_state_preview_token(const TdcStateSnapshot *snapshot)
{
    TdcPreviewToken token = {0};

    if (snapshot != NULL) {
        token.session_gen = snapshot->revisions.session_gen;
        token.video_epoch = snapshot->revisions.video_epoch;
        token.composition_rev = snapshot->revisions.composition_rev;
        token.preview_vis_gen = snapshot->revisions.preview_vis_gen;
    }
    return token;
}

TdcOutputToken tdc_state_output_token(const TdcStateSnapshot *snapshot)
{
    TdcOutputToken token = {0};

    if (snapshot != NULL) {
        token.session_gen = snapshot->revisions.session_gen;
        token.video_epoch = snapshot->revisions.video_epoch;
        token.negotiated_format_gen =
            snapshot->revisions.negotiated_format_gen;
    }
    return token;
}

TdcTestToken tdc_state_test_token(const TdcStateSnapshot *snapshot)
{
    return snapshot == NULL ? (TdcTestToken){0} : snapshot->test_token;
}

TdcError tdc_state_selected_device(const TdcStateSnapshot *snapshot,
                                   size_t *out_index)
{
    if (snapshot == NULL || out_index == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    if (!snapshot->has_selection) {
        return TDC_ERR_DEVICE_NOT_SELECTED;
    }
    if (snapshot->devices.count > TDC_MAX_DEVICES) {
        return TDC_ERR_CAPACITY;
    }
    return tdc_device_find(&snapshot->devices, snapshot->selected, out_index);
}

bool tdc_state_preview_eligible(const TdcStateSnapshot *snapshot,
                                TdcPreviewToken token)
{
    return snapshot != NULL && !snapshot->shutting_down
        && snapshot->explicit_start_active
        && snapshot->publication.session_live
        && snapshot->publication.video_eligible
        && snapshot->preview.consumer_active
        && !snapshot->preview.hidden
        && token.session_gen != TDC_GENERATION_NONE
        && token.video_epoch != TDC_GENERATION_NONE
        && token.composition_rev != TDC_REVISION_NONE
        && token.preview_vis_gen != TDC_GENERATION_NONE
        && tdc_preview_token_equal(token, tdc_state_preview_token(snapshot));
}

bool tdc_state_output_eligible(const TdcStateSnapshot *snapshot,
                               TdcOutputToken token)
{
    return snapshot != NULL && !snapshot->shutting_down
        && snapshot->explicit_start_active
        && snapshot->publication.session_live
        && snapshot->publication.video_eligible
        && token.session_gen != TDC_GENERATION_NONE
        && token.video_epoch != TDC_GENERATION_NONE
        && token.negotiated_format_gen != TDC_GENERATION_NONE
        && tdc_output_token_equal(token, tdc_state_output_token(snapshot));
}

bool tdc_state_audio_eligible(const TdcStateSnapshot *snapshot)
{
    return snapshot != NULL && !snapshot->shutting_down
        && snapshot->explicit_start_active
        && snapshot->publication.session_live
        && snapshot->publication.audio_enabled
        && snapshot->publication.pcm_fresh
        && !snapshot->publication.muted;
}

static const TdcPwNodeReport *tested_node(const TdcStateSnapshot *state)
{
    if (state->tested_output == TDC_OUTPUT_CAMERA) {
        return &state->camera;
    }
    if (state->tested_output == TDC_OUTPUT_MICROPHONE) {
        return &state->microphone;
    }
    return NULL;
}

bool tdc_state_accepts_operation(const TdcStateSnapshot *snapshot,
                                 TdcOperationToken token)
{
    const TdcActiveOperation *operation;
    const TdcPwNodeReport *node;
    size_t index;

    if (snapshot == NULL || snapshot->shutting_down
        || (unsigned)token.kind >= (unsigned)TDC_OP_COUNT
        || token.kind == TDC_OP_NONE
        || token.operation_rev == TDC_REVISION_NONE) {
        return false;
    }
    operation = &snapshot->operations[token.kind];
    if (!operation->active
        || !tdc_operation_token_equal(operation->token, token)) {
        return false;
    }

    switch (token.kind) {
    case TDC_OP_PROBE:
        return snapshot->has_selection
            && token.deps.probe.probe_rev != TDC_REVISION_NONE
            && tdc_probe_token_equal(token.deps.probe,
                                     tdc_state_probe_token(snapshot))
            && tdc_state_selected_device(snapshot, &index) == TDC_OK
            && snapshot->devices.devices[index].state == TDC_DEV_AUTHORIZED;

    case TDC_OP_PAIR:
        return (snapshot->pairing.stage == TDC_PAIR_WAITING_FOR_SERVICE
                || snapshot->pairing.stage == TDC_PAIR_PAIRING)
            && token.deps.pair.pair_op_rev == snapshot->revisions.pair_op_rev
            && tdc_pair_token_equal(token.deps.pair,
                                    tdc_state_pair_token(snapshot));

    case TDC_OP_CONNECT:
        return snapshot->pairing.stage == TDC_PAIR_CONNECTING
            && token.deps.pair.pair_op_rev == snapshot->revisions.pair_op_rev
            && tdc_pair_token_equal(token.deps.pair,
                                    tdc_state_pair_token(snapshot));

    case TDC_OP_DISCONNECT:
        return token.deps.transport.transport_key != TDC_TRANSPORT_KEY_NONE
            && token.deps.transport.transport_incarnation
                   != TDC_GENERATION_NONE;

    case TDC_OP_SESSION:
        return snapshot->explicit_start_active && snapshot->has_active_plan
            && tdc_session_token_equal(token.deps.session,
                                       tdc_state_session_token(snapshot))
            && tdc_session_token_equal(token.deps.session,
                                       snapshot->active_plan.token);

    case TDC_OP_TEARDOWN:
        return (snapshot->session == TDC_SESSION_STOPPING
                || snapshot->session == TDC_SESSION_RECONFIGURING)
            && tdc_session_token_equal(token.deps.session,
                                       tdc_state_session_token(snapshot));

    case TDC_OP_RECONNECT:
        return snapshot->explicit_start_active && snapshot->reconnect.active
            && snapshot->session == TDC_SESSION_RECONNECTING
            && tdc_session_token_equal(token.deps.session,
                                       tdc_state_session_token(snapshot));

    case TDC_OP_RESTART_TIMER:
        return snapshot->explicit_start_active
            && snapshot->profiles.pending.phase == TDC_PENDING_DEBOUNCE
            && token.deps.draft_rev == snapshot->revisions.draft_rev
            && token.deps.draft_rev
                   == snapshot->profiles.pending.requested.draft_rev;

    case TDC_OP_WATCHDOG:
        return snapshot->explicit_start_active && snapshot->has_active_plan
            && tdc_session_token_equal(token.deps.session,
                                       tdc_state_session_token(snapshot));

    case TDC_OP_PREVIEW:
        return tdc_state_preview_eligible(snapshot, token.deps.preview);

    case TDC_OP_OUTPUT:
        return tdc_output_token_equal(token.deps.output,
                                      tdc_state_output_token(snapshot));

    case TDC_OP_RECEIVER_TEST:
        node = tested_node(snapshot);
        return node != NULL && snapshot->receiver_test == TDC_TEST_RUNNING
            && node->registration == TDC_PW_REG_REGISTERED
            && node->node_id != TDC_NODE_ID_INVALID
            && node->node_id == token.deps.test.tested_node_id
            && snapshot->revisions.session_gen
                   == token.deps.test.tested_session_gen
            && snapshot->revisions.test_rev == token.deps.test.test_rev
            && tdc_test_token_equal(token.deps.test,
                                    tdc_state_test_token(snapshot));

    case TDC_OP_CONFIG_SAVE:
        return snapshot->config_state.save_in_progress
            && token.deps.config_rev != TDC_REVISION_NONE;

    case TDC_OP_APPLY_DEPENDENCIES:
        return snapshot->dependencies.applying
            && token.deps.dependencies_rev
                   == snapshot->revisions.dependencies_rev;

    case TDC_OP_ADB_CHECK:
    case TDC_OP_TRACK_DEVICES:
    case TDC_OP_DISCOVERY:
    case TDC_OP_PW_CAMERA:
    case TDC_OP_PW_MIC:
    case TDC_OP_V4L2:
    case TDC_OP_CONFIG_LOAD:
    case TDC_OP_DIAGNOSTICS:
        return true;

    default:
        return false;
    }
}

static bool origin_matches(TdcOperationKind operation, TdcEventOrigin origin)
{
    if (origin == TDC_ORIGIN_SYNTHETIC) {
        return true;
    }
    switch (operation) {
    case TDC_OP_ADB_CHECK:
        return origin == TDC_ORIGIN_ADB_GUARD;
    case TDC_OP_TRACK_DEVICES:
        return origin == TDC_ORIGIN_ADB_TRACKER;
    case TDC_OP_DISCOVERY:
        return origin == TDC_ORIGIN_ADB_MDNS
            || origin == TDC_ORIGIN_AVAHI
            || origin == TDC_ORIGIN_TIMER;
    case TDC_OP_PROBE:
        return origin == TDC_ORIGIN_CAPABILITY_PROBE;
    case TDC_OP_PAIR:
    case TDC_OP_CONNECT:
    case TDC_OP_DISCONNECT:
        return origin == TDC_ORIGIN_PAIR_EXECUTOR;
    case TDC_OP_SESSION:
        return origin == TDC_ORIGIN_SESSION
            || origin == TDC_ORIGIN_EXPORT_READER
            || origin == TDC_ORIGIN_VIDEO_PIPELINE
            || origin == TDC_ORIGIN_AUDIO_PIPELINE;
    case TDC_OP_TEARDOWN:
        return origin == TDC_ORIGIN_SESSION;
    case TDC_OP_RECONNECT:
    case TDC_OP_RESTART_TIMER:
    case TDC_OP_WATCHDOG:
        return origin == TDC_ORIGIN_TIMER;
    case TDC_OP_PREVIEW:
        return origin == TDC_ORIGIN_PREVIEW;
    case TDC_OP_OUTPUT:
        return origin == TDC_ORIGIN_PW_CAMERA
            || origin == TDC_ORIGIN_PW_MIC
            || origin == TDC_ORIGIN_V4L2
            || origin == TDC_ORIGIN_VIDEO_PIPELINE
            || origin == TDC_ORIGIN_AUDIO_PIPELINE;
    case TDC_OP_PW_CAMERA:
        return origin == TDC_ORIGIN_PW_CAMERA;
    case TDC_OP_PW_MIC:
        return origin == TDC_ORIGIN_PW_MIC;
    case TDC_OP_V4L2:
        return origin == TDC_ORIGIN_V4L2;
    case TDC_OP_RECEIVER_TEST:
        return origin == TDC_ORIGIN_RECEIVER;
    case TDC_OP_CONFIG_LOAD:
    case TDC_OP_CONFIG_SAVE:
        return origin == TDC_ORIGIN_CONFIG_STORE;
    case TDC_OP_APPLY_DEPENDENCIES:
        return origin == TDC_ORIGIN_DEPENDENCIES;
    case TDC_OP_DIAGNOSTICS:
        return origin == TDC_ORIGIN_DIAGNOSTICS;
    default:
        return false;
    }
}

static bool session_origin(const TdcEvent *event, TdcEventOrigin pipeline)
{
    return event->origin == TDC_ORIGIN_SYNTHETIC
        || event->origin == TDC_ORIGIN_SESSION
        || event->origin == TDC_ORIGIN_EXPORT_READER
        || event->origin == pipeline;
}

static bool pair_progress_matches(const TdcStateSnapshot *state,
                                  const TdcEvent *event)
{
    const TdcPairProgress *progress = &event->data.pair_progress;

    if (!tdc_pair_token_equal(progress->token, event->token.deps.pair)
        || progress->method != state->pairing.method) {
        return false;
    }
    switch (progress->stage) {
    case TDC_PAIR_WAITING_FOR_SERVICE:
        return event->token.kind == TDC_OP_PAIR
            && state->pairing.stage == TDC_PAIR_WAITING_FOR_SERVICE;
    case TDC_PAIR_PAIRING:
        return event->token.kind == TDC_OP_PAIR
            && state->pairing.stage == TDC_PAIR_PAIRING
            && progress->pairing_endpoint_id
                   == state->pairing.pairing_endpoint_id;
    case TDC_PAIR_CONNECTING:
        return event->token.kind == TDC_OP_CONNECT
            && progress->connect_endpoint_id
                   == state->pairing.connect_endpoint_id;
    case TDC_PAIR_FAILED:
    case TDC_PAIR_CANCELED:
    case TDC_PAIR_EXPIRED:
        return true;
    default:
        return false;
    }
}

bool tdc_state_accepts_event(const TdcStateSnapshot *snapshot,
                             const TdcEvent *event)
{
    TdcOperationKind operation;

    if (snapshot == NULL || event == NULL
        || !tdc_state_accepts_operation(snapshot, event->token)) {
        return false;
    }
    operation = event->token.kind;
    if (!origin_matches(operation, event->origin)
        || event->sequence <= snapshot->operations[operation].last_sequence) {
        return false;
    }

    switch (event->kind) {
    case TDC_EVENT_ADB_CHECKED:
        return operation == TDC_OP_ADB_CHECK;

    case TDC_EVENT_DEVICE_INVENTORY:
        return operation == TDC_OP_TRACK_DEVICES;

    case TDC_EVENT_DISCOVERY_BATCH:
        return operation == TDC_OP_DISCOVERY
            && (event->origin == TDC_ORIGIN_SYNTHETIC
                || (event->origin == TDC_ORIGIN_AVAHI
                    && event->data.discovery.provider
                           == TDC_MDNS_PROVIDER_AVAHI)
                || (event->origin == TDC_ORIGIN_ADB_MDNS
                    && event->data.discovery.provider
                           == TDC_MDNS_PROVIDER_ADB));

    case TDC_EVENT_DISCOVERY_EXPIRED:
        return operation == TDC_OP_DISCOVERY;

    case TDC_EVENT_PROBE_COMPLETED:
        return operation == TDC_OP_PROBE
            && (event->error != TDC_OK
                || tdc_probe_token_equal(event->data.capabilities.token,
                                         event->token.deps.probe));

    case TDC_EVENT_PAIR_PROGRESS:
        return (operation == TDC_OP_PAIR || operation == TDC_OP_CONNECT)
            && pair_progress_matches(snapshot, event);

    case TDC_EVENT_PAIR_COMPLETED:
        return operation == TDC_OP_PAIR
            && (event->error != TDC_OK
                || (snapshot->pairing.stage == TDC_PAIR_PAIRING
                    && event->data.pair_completed.pairing_endpoint_id
                           == snapshot->pairing.pairing_endpoint_id
                    && (snapshot->pairing.method != TDC_PAIR_QR
                        || snapshot->pairing.pairing_endpoint_id
                               != TDC_ENDPOINT_ID_NONE)));

    case TDC_EVENT_CONNECT_COMPLETED:
        return operation == TDC_OP_CONNECT
            && (event->error != TDC_OK
                || event->data.connect_completed.connect_endpoint_id
                       == snapshot->pairing.connect_endpoint_id);

    case TDC_EVENT_DISCONNECT_COMPLETED:
        return operation == TDC_OP_DISCONNECT
            && (event->error != TDC_OK
                || selection_equal(event->data.disconnected,
                                   event->token.deps.transport));

    case TDC_EVENT_SESSION_STARTING:
        return operation == TDC_OP_SESSION
            && session_origin(event, TDC_ORIGIN_SESSION)
            && !snapshot->publication.session_live;

    case TDC_EVENT_SESSION_STARTED: {
        const TdcEffectiveProfile *effective =
            &event->data.session_started.effective;

        return operation == TDC_OP_SESSION
            && session_origin(event, TDC_ORIGIN_SESSION)
            && !snapshot->publication.session_live
            && (event->error != TDC_OK
                || (tdc_session_token_equal(effective->token,
                                            event->token.deps.session)
                    && effective->applied_draft_rev
                           == snapshot->active_plan.profile.draft_rev
                    && effective->applied_validated_rev
                           == snapshot->active_plan.profile.validated_rev));
    }

    case TDC_EVENT_SESSION_STOPPED:
        return (operation == TDC_OP_TEARDOWN || operation == TDC_OP_SESSION)
            && session_origin(event, TDC_ORIGIN_SESSION);

    case TDC_EVENT_SESSION_FAILED:
        return operation == TDC_OP_SESSION || operation == TDC_OP_TEARDOWN;

    case TDC_EVENT_SESSION_HEARTBEAT:
        return operation == TDC_OP_SESSION
            && session_origin(event, TDC_ORIGIN_SESSION);

    case TDC_EVENT_VIDEO_EPOCH_CHANGED:
        return operation == TDC_OP_SESSION
            && session_origin(event, TDC_ORIGIN_VIDEO_PIPELINE)
            && snapshot->publication.session_live
            && event->data.video_epoch.video_epoch
                   > snapshot->revisions.video_epoch;

    case TDC_EVENT_VIDEO_FRAME_READY:
        return operation == TDC_OP_SESSION
            && session_origin(event, TDC_ORIGIN_VIDEO_PIPELINE)
            && snapshot->publication.session_live
            && event->data.video_frame.video_epoch
                   == snapshot->revisions.video_epoch
            && (!snapshot->health.has_video_frame
                || event->data.video_frame.frame_sequence
                       > snapshot->health.last_video_sequence);

    case TDC_EVENT_VIDEO_RESYNC_REQUIRED:
        return operation == TDC_OP_SESSION
            && session_origin(event, TDC_ORIGIN_VIDEO_PIPELINE)
            && snapshot->publication.session_live;

    case TDC_EVENT_PCM_RECEIVED:
    case TDC_EVENT_PCM_DISABLED:
        return operation == TDC_OP_SESSION
            && session_origin(event, TDC_ORIGIN_AUDIO_PIPELINE)
            && snapshot->publication.session_live
            && snapshot->publication.audio_enabled;

    case TDC_EVENT_PREVIEW_PRESENTED:
        return operation == TDC_OP_PREVIEW
            && tdc_state_preview_eligible(snapshot, event->token.deps.preview)
            && event->data.preview.frame_sequence
                   <= snapshot->health.last_video_sequence;

    case TDC_EVENT_OUTPUT_PUBLISHED:
        if (operation != TDC_OP_OUTPUT) {
            return false;
        }
        switch (event->data.publication.output) {
        case TDC_OUTPUT_CAMERA:
        case TDC_OUTPUT_V4L2:
            return event->data.publication.slate
                || tdc_state_output_eligible(snapshot,
                                             event->token.deps.output);
        case TDC_OUTPUT_MICROPHONE:
            return event->data.publication.silence
                || tdc_state_audio_eligible(snapshot);
        default:
            return false;
        }

    case TDC_EVENT_PW_NODE_CHANGED:
        return (operation == TDC_OP_PW_CAMERA
                && event->data.pw_node.output == TDC_OUTPUT_CAMERA)
            || (operation == TDC_OP_PW_MIC
                && event->data.pw_node.output == TDC_OUTPUT_MICROPHONE);

    case TDC_EVENT_V4L2_CHANGED:
        return operation == TDC_OP_V4L2;

    case TDC_EVENT_RECEIVER_TEST_PROGRESS:
    case TDC_EVENT_RECEIVER_TEST_COMPLETED:
        return operation == TDC_OP_RECEIVER_TEST
            && event->data.receiver_test.output == snapshot->tested_output
            && tdc_test_token_equal(event->data.receiver_test.token,
                                    event->token.deps.test);

    case TDC_EVENT_RESTART_DUE:
        return operation == TDC_OP_RESTART_TIMER
            && event->observed_at_us >= snapshot->profiles.pending.apply_after_us;

    case TDC_EVENT_RECONNECT_DUE:
        return operation == TDC_OP_RECONNECT
            && event->observed_at_us >= snapshot->reconnect.next_attempt_us;

    case TDC_EVENT_WATCHDOG:
        return operation == TDC_OP_WATCHDOG;

    case TDC_EVENT_CONFIG_LOADED:
        return operation == TDC_OP_CONFIG_LOAD;

    case TDC_EVENT_CONFIG_SAVED:
        return operation == TDC_OP_CONFIG_SAVE
            && (event->error != TDC_OK
                || event->data.config_saved.saved_rev
                       == event->token.deps.config_rev);

    case TDC_EVENT_DEPENDENCIES_APPLIED:
        return operation == TDC_OP_APPLY_DEPENDENCIES
            && (event->error != TDC_OK
                || event->data.dependencies.dependencies_rev
                       == event->token.deps.dependencies_rev);

    case TDC_EVENT_DIAGNOSTIC_MEASUREMENTS:
        return operation == TDC_OP_DIAGNOSTICS
            || operation == TDC_OP_SESSION;

    case TDC_EVENT_DIAGNOSTIC_ENTRY:
        return operation == TDC_OP_DIAGNOSTICS
            || event->data.diagnostic_entry.operation == operation;

    case TDC_EVENT_TIMING_TRACE_CHANGED:
    case TDC_EVENT_DIAGNOSTICS_EXPORTED:
        return operation == TDC_OP_DIAGNOSTICS;

    case TDC_EVENT_OPERATION_CANCELED:
    case TDC_EVENT_OPERATION_FAILED:
        return true;

    default:
        return false;
    }
}

static TdcDiagnosticStage diagnostic_stage(TdcOperationKind operation)
{
    switch (operation) {
    case TDC_OP_ADB_CHECK:
    case TDC_OP_TRACK_DEVICES:
    case TDC_OP_PROBE:
    case TDC_OP_APPLY_DEPENDENCIES:
        return TDC_STAGE_ADB;
    case TDC_OP_DISCOVERY:
        return TDC_STAGE_DISCOVERY;
    case TDC_OP_PAIR:
    case TDC_OP_CONNECT:
    case TDC_OP_DISCONNECT:
        return TDC_STAGE_PAIRING;
    case TDC_OP_PREVIEW:
        return TDC_STAGE_PREVIEW;
    case TDC_OP_OUTPUT:
    case TDC_OP_PW_CAMERA:
        return TDC_STAGE_CAMERA_OUTPUT;
    case TDC_OP_PW_MIC:
        return TDC_STAGE_MIC_OUTPUT;
    case TDC_OP_V4L2:
        return TDC_STAGE_V4L2;
    case TDC_OP_RECEIVER_TEST:
        return TDC_STAGE_RECEIVER_TEST;
    case TDC_OP_CONFIG_LOAD:
    case TDC_OP_CONFIG_SAVE:
        return TDC_STAGE_CONFIG;
    default:
        return TDC_STAGE_EXPORT;
    }
}

static void log_event(TdcController *controller,
                      TdcOperationKind operation,
                      TdcDiagnosticCode code,
                      TdcError error,
                      uint64_t when)
{
    TdcDiagnostics *diagnostics = &controller->state.diagnostics;
    TdcDiagnosticEntry entry = {0};

    if ((unsigned)operation >= (unsigned)TDC_OP_COUNT) {
        operation = TDC_OP_NONE;
    }
    entry.monotonic_us = when;
    entry.operation = operation;
    entry.stage = diagnostic_stage(operation);
    entry.code = code;
    entry.error = error;
    entry.level = error == TDC_OK ? TDC_LOG_INFO : TDC_LOG_WARNING;
    if (code == TDC_DIAG_OPERATION_FAILED) {
        entry.level = TDC_LOG_ERROR;
    } else if (code == TDC_DIAG_STALE_COMPLETION) {
        entry.level = TDC_LOG_DEBUG;
    }
    if (tdc_diagnostics_append(&diagnostics->log, &entry) == TDC_OK) {
        diagnostics->revision = tdc_core_next(diagnostics->revision);
    }
}

static bool cancelable_operation(TdcOperationKind operation)
{
    switch (operation) {
    case TDC_OP_ADB_CHECK:
    case TDC_OP_TRACK_DEVICES:
    case TDC_OP_DISCOVERY:
    case TDC_OP_PROBE:
    case TDC_OP_PAIR:
    case TDC_OP_CONNECT:
    case TDC_OP_DISCONNECT:
    case TDC_OP_SESSION:
    case TDC_OP_RECONNECT:
    case TDC_OP_RESTART_TIMER:
    case TDC_OP_RECEIVER_TEST:
    case TDC_OP_CONFIG_LOAD:
    case TDC_OP_APPLY_DEPENDENCIES:
    case TDC_OP_DIAGNOSTICS:
        return true;
    default:
        return false;
    }
}

static TdcOperationToken make_token(TdcController *controller,
                                    TdcOperationKind operation,
                                    const TdcRequest *request)
{
    const TdcStateSnapshot *state = &controller->state;
    TdcOperationToken token = {0};

    controller->operation_serial = tdc_core_next(controller->operation_serial);
    token.kind = operation;
    token.operation_rev = controller->operation_serial;
    switch (operation) {
    case TDC_OP_PROBE:
        token.deps.probe = tdc_state_probe_token(state);
        break;
    case TDC_OP_PAIR:
    case TDC_OP_CONNECT:
        token.deps.pair = tdc_state_pair_token(state);
        break;
    case TDC_OP_DISCONNECT:
        if (request != NULL) {
            token.deps.transport.transport_key =
                request->data.disconnect_transport.transport_key;
            token.deps.transport.transport_incarnation =
                request->data.disconnect_transport.transport_incarnation;
        }
        break;
    case TDC_OP_SESSION:
    case TDC_OP_TEARDOWN:
    case TDC_OP_RECONNECT:
    case TDC_OP_WATCHDOG:
        token.deps.session = tdc_state_session_token(state);
        break;
    case TDC_OP_RESTART_TIMER:
        token.deps.draft_rev = state->revisions.draft_rev;
        break;
    case TDC_OP_PREVIEW:
        token.deps.preview = tdc_state_preview_token(state);
        break;
    case TDC_OP_OUTPUT:
        token.deps.output = tdc_state_output_token(state);
        break;
    case TDC_OP_RECEIVER_TEST:
        token.deps.test = state->test_token;
        break;
    case TDC_OP_CONFIG_SAVE:
        token.deps.config_rev = state->revisions.config_rev;
        break;
    case TDC_OP_APPLY_DEPENDENCIES:
        token.deps.dependencies_rev = state->revisions.dependencies_rev;
        break;
    default:
        break;
    }
    return token;
}

static void activate_operation(TdcController *controller,
                               TdcOperationToken token,
                               bool cancelable)
{
    TdcActiveOperation *operation = &controller->state.operations[token.kind];

    *operation = (TdcActiveOperation){0};
    operation->active = true;
    operation->cancelable = cancelable;
    operation->token = token;
    operation->started_at_us = controller->now_us;
}

static void subscribe(TdcController *controller, TdcOperationKind operation)
{
    TdcOperationToken token = make_token(controller, operation, NULL);

    activate_operation(controller, token, false);
}

void tdc_core_end(TdcController *controller,
                  TdcOperationKind operation,
                  bool cancel)
{
    TdcActiveOperation *active;
    TdcOperationToken token;

    if (operation == TDC_OP_NONE
        || (unsigned)operation >= (unsigned)TDC_OP_COUNT) {
        return;
    }
    active = &controller->state.operations[operation];
    if (!active->active) {
        return;
    }
    token = active->token;
    active->active = false;
    active->cancelable = false;
    if (cancel) {
        tdc_backend_cancel(controller->backend, token);
        log_event(controller, operation, TDC_DIAG_OPERATION_CANCELED,
                  TDC_ERR_CANCELED, controller->now_us);
    }
}

TdcError tdc_core_submit(TdcController *controller,
                         TdcOperationKind operation,
                         TdcRequest *request)
{
    TdcError error;

    if (controller == NULL || request == NULL
        || operation == TDC_OP_NONE
        || (unsigned)operation >= (unsigned)TDC_OP_COUNT) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    if (controller->state.shutting_down) {
        return TDC_ERR_INVALID_STATE;
    }

    tdc_core_end(controller, operation, true);
    request->token = make_token(controller, operation, request);
    activate_operation(controller, request->token,
                       cancelable_operation(operation));
    error = tdc_backend_submit(controller->backend, request);
    if (error != TDC_OK) {
        tdc_core_end(controller, operation, false);
        log_event(controller, operation, TDC_DIAG_OPERATION_FAILED,
                  error, controller->now_us);
        return error;
    }
    log_event(controller, operation, TDC_DIAG_OPERATION_STARTED,
              TDC_OK, controller->now_us);
    return TDC_OK;
}

static void update_media_operations(TdcController *controller)
{
    TdcStateSnapshot *state = &controller->state;
    TdcActiveOperation *preview = &state->operations[TDC_OP_PREVIEW];
    TdcActiveOperation *output = &state->operations[TDC_OP_OUTPUT];
    TdcPreviewToken preview_token = tdc_state_preview_token(state);
    TdcOutputToken output_token = tdc_state_output_token(state);

    if (state->shutting_down) {
        tdc_core_end(controller, TDC_OP_PREVIEW, false);
        tdc_core_end(controller, TDC_OP_OUTPUT, false);
        return;
    }
    if (!tdc_state_preview_eligible(state, preview_token)) {
        tdc_core_end(controller, TDC_OP_PREVIEW, false);
    } else if (!preview->active
               || !tdc_preview_token_equal(preview->token.deps.preview,
                                           preview_token)) {
        subscribe(controller, TDC_OP_PREVIEW);
    }

    if (!output->active
        || !tdc_output_token_equal(output->token.deps.output, output_token)) {
        subscribe(controller, TDC_OP_OUTPUT);
    }
}

static void update_foreground(TdcController *controller)
{
    static const TdcOperationKind priority[] = {
        TDC_OP_TEARDOWN,
        TDC_OP_PAIR,
        TDC_OP_CONNECT,
        TDC_OP_DISCONNECT,
        TDC_OP_APPLY_DEPENDENCIES,
        TDC_OP_RECONNECT,
        TDC_OP_PROBE,
        TDC_OP_SESSION,
        TDC_OP_RECEIVER_TEST,
        TDC_OP_ADB_CHECK,
        TDC_OP_CONFIG_LOAD,
        TDC_OP_CONFIG_SAVE,
        TDC_OP_DIAGNOSTICS
    };
    TdcStateSnapshot *state = &controller->state;
    size_t i;

    state->foreground_operation = (TdcOperationView){0};
    for (i = 0; i < sizeof priority / sizeof priority[0]; ++i) {
        TdcOperationKind kind = priority[i];
        const TdcActiveOperation *operation = &state->operations[kind];

        if (!operation->active) {
            continue;
        }
        if (kind == TDC_OP_SESSION
            && state->publication.session_live) {
            continue;
        }
        if (kind == TDC_OP_DIAGNOSTICS
            && controller->diagnostic_request == TDC_REQ_NONE) {
            continue;
        }

        state->foreground_operation.visible = true;
        state->foreground_operation.cancelable = operation->cancelable;
        state->foreground_operation.token = operation->token;
        state->foreground_operation.started_at_us = operation->started_at_us;
        break;
    }
}

static void changed(TdcController *controller)
{
    controller->state.revisions.state_rev =
        tdc_core_next(controller->state.revisions.state_rev);
    update_foreground(controller);
}

static void config_changed(TdcStateSnapshot *state)
{
    state->revisions.config_rev = tdc_core_next(state->revisions.config_rev);
    state->config_state.dirty = true;
}

static void clear_preview(TdcStateSnapshot *state)
{
    state->preview.black_placeholder = true;
    state->preview.has_presented_frame = false;
    state->preview.last_presented = (TdcPreviewToken){0};
    state->preview.last_presented_at_us = 0;
}

static void publish_visibility(TdcController *controller)
{
    TdcStateSnapshot *state = &controller->state;
    const TdcPreviewVisibility *visibility = &state->preview.visibility;
    TdcBackend *backend = controller->backend;

    state->preview.consumer_active =
        !state->preview.hidden && visibility->window_visible
        && visibility->capture_page_visible && !visibility->minimized
        && !state->shutting_down;
    state->revisions.preview_vis_gen =
        tdc_core_next(state->revisions.preview_vis_gen);
    clear_preview(state);
    if (!state->preview.consumer_active) {
        state->diagnostics.measurements.paths.preview =
            TDC_DIAG_PREVIEW_SUSPENDED;
    } else if (state->diagnostics.measurements.paths.preview
               == TDC_DIAG_PREVIEW_SUSPENDED) {
        state->diagnostics.measurements.paths.preview =
            TDC_DIAG_PREVIEW_UNKNOWN;
    }
    update_media_operations(controller);
    if (backend != NULL && backend->vtbl != NULL
        && backend->vtbl->set_preview_visibility != NULL) {
        backend->vtbl->set_preview_visibility(
            backend, state->preview.consumer_active,
            state->revisions.preview_vis_gen, visibility->canvas_size);
    }
}

static void update_mic_content(TdcStateSnapshot *state)
{
    if (!state->publication.audio_enabled
        || !state->publication.session_live) {
        state->mic_content = TDC_MIC_CONTENT_OFF;
    } else if (state->publication.muted) {
        state->mic_content = TDC_MIC_CONTENT_MUTED;
    } else if (state->publication.pcm_fresh) {
        state->mic_content = TDC_MIC_CONTENT_LIVE;
    } else if (state->health.has_pcm) {
        state->mic_content = TDC_MIC_CONTENT_STALE;
    } else {
        state->mic_content = TDC_MIC_CONTENT_WAITING_FOR_PCM;
    }
}

static void invalidate_capabilities(TdcController *controller)
{
    TdcStateSnapshot *state = &controller->state;

    tdc_core_end(controller, TDC_OP_PROBE, true);
    state->revisions.probe_rev = tdc_core_next(state->revisions.probe_rev);
    state->has_capabilities = false;
    state->capabilities = (TdcCapabilities){0};
    state->profiles.has_validated = false;
    state->profiles.validated = (TdcValidatedProfile){0};
    state->profiles.validation_issue = (TdcProfileIssue){0};
}

static TdcError validate_draft(TdcStateSnapshot *state)
{
    TdcProfileIssue issue = {0};
    TdcValidatedProfile validated = {0};
    TdcRevision revision;
    TdcError error;

    state->profiles.has_validated = false;
    state->profiles.validated = (TdcValidatedProfile){0};
    error = tdc_capture_profile_check(&state->profiles.draft.value, &issue);
    if (error == TDC_OK && state->has_capabilities) {
        revision = tdc_core_next(state->revisions.validated_rev);
        error = tdc_capture_profile_validate(
            &state->profiles.draft, &state->capabilities,
            tdc_state_probe_token(state), revision, &validated, &issue);
        if (error == TDC_OK) {
            state->revisions.validated_rev = revision;
            state->profiles.validated = validated;
            state->profiles.has_validated = true;
        }
    }
    if (error != TDC_OK && issue.error == TDC_OK) {
        issue.error = error;
        issue.setting = TDC_SETTING_PROFILE;
    }
    state->profiles.validation_issue = issue;
    return error;
}

static void set_draft(TdcStateSnapshot *state,
                      const TdcCaptureProfile *profile)
{
    state->revisions.draft_rev = tdc_core_next(state->revisions.draft_rev);
    state->profiles.draft.draft_rev = state->revisions.draft_rev;
    state->profiles.draft.value = *profile;
    state->video_source = profile->kind;
}

static const TdcSavedDevice *saved_device(const TdcStateSnapshot *state,
                                         const TdcDevice *device)
{
    size_t index;

    if (!device->identity_verified) {
        return NULL;
    }
    if (tdc_config_find_device(&state->config, &device->identity,
                               &index) != TDC_OK) {
        return NULL;
    }
    return &state->config.devices[index];
}

static TdcError persist_device(TdcStateSnapshot *state)
{
    const TdcSavedDevice *existing;
    const TdcDevice *device;
    TdcSavedDevice saved = {0};
    size_t index;
    TdcError error;

    if (tdc_state_selected_device(state, &index) != TDC_OK) {
        return TDC_OK;
    }
    device = &state->devices.devices[index];
    if (!device->identity_verified) {
        return TDC_OK;
    }

    existing = saved_device(state, device);
    if (existing != NULL) {
        saved = *existing;
    } else {
        tdc_config_saved_device_defaults(&device->identity, &saved);
    }

    saved.last_kind = state->video_source;
    if (state->video_source == TDC_SOURCE_CAMERA) {
        saved.camera = state->profiles.draft.value;
    } else {
        saved.screen = state->profiles.draft.value;
    }
    saved.transform = state->composition.transform;
    error = tdc_config_set_device(&state->config, &saved);
    if (error != TDC_OK) {
        return error;
    }
    state->config.last_selected_device = device->identity;
    state->config.has_last_selected_device = true;
    config_changed(state);
    return TDC_OK;
}

static void publish_composition(TdcController *controller,
                                const TdcComposition *composition)
{
    TdcStateSnapshot *state = &controller->state;

    state->revisions.composition_rev =
        tdc_core_next(state->revisions.composition_rev);
    state->composition = *composition;
    state->composition.composition_rev = state->revisions.composition_rev;
    clear_preview(state);
    update_media_operations(controller);
    tdc_backend_publish_composition(controller->backend, &state->composition);
}

static void restore_selection(TdcController *controller,
                              const TdcDevice *device)
{
    TdcStateSnapshot *state = &controller->state;
    const TdcSavedDevice *saved = saved_device(state, device);
    TdcCaptureProfile profile = {0};
    TdcComposition composition = {0};

    tdc_composition_defaults(&composition);
    composition.preview_scaler = state->config.video.preview_scaler;
    composition.output_scaler = state->config.video.output_scaler;
    if (saved != NULL) {
        profile = saved->last_kind == TDC_SOURCE_SCREEN
            ? saved->screen : saved->camera;
        composition.transform = saved->transform;
    } else {
        tdc_capture_profile_defaults(TDC_SOURCE_CAMERA, &profile);
    }
    set_draft(state, &profile);
    (void)validate_draft(state);
    publish_composition(controller, &composition);
}

static TdcError select_device(TdcController *controller, size_t index,
                              bool user_choice)
{
    TdcStateSnapshot *state = &controller->state;
    const TdcDevice *device;
    TdcTransportSelection selection;

    if (index >= state->devices.count) {
        return TDC_ERR_NOT_FOUND;
    }
    if (session_busy(state) || state->dependencies.applying) {
        return TDC_ERR_BUSY;
    }
    device = &state->devices.devices[index];
    selection = selection_of(device);
    if (state->has_selection && selection_equal(state->selected, selection)) {
        return TDC_OK;
    }

    invalidate_capabilities(controller);
    state->selected = selection;
    state->has_selection = true;
    state->session = TDC_SESSION_STOPPED;
    state->session_error = TDC_OK;
    state->profiles.pending = (TdcPendingProfile){0};
    state->profiles.effective = (TdcEffectiveProfile){0};
    restore_selection(controller, device);

    if (device->identity_verified
        && (!state->config.has_last_selected_device
            || !tdc_device_id_equal(&state->config.last_selected_device,
                                    &device->identity))) {
        state->config.has_last_selected_device = true;
        state->config.last_selected_device = device->identity;
        /* Automatic selection is not an edit the user has to save. The next
         * save still records it. */
        if (user_choice) {
            config_changed(state);
        }
    }
    return TDC_OK;
}

TdcError tdc_core_select(TdcController *controller, size_t index)
{
    return select_device(controller, index, true);
}

static void auto_select(TdcController *controller)
{
    TdcStateSnapshot *state = &controller->state;
    size_t authorized_count = 0;
    size_t authorized_index = 0;
    size_t preferred_count = 0;
    size_t preferred_index = 0;
    size_t usb_count = 0;
    size_t usb_index = 0;
    size_t i;

    if (state->has_selection || session_busy(state)
        || state->dependencies.applying
        || !state->config.session.auto_select) {
        return;
    }

    for (i = 0; i < state->devices.count; ++i) {
        const TdcDevice *device = &state->devices.devices[i];

        if (device->state != TDC_DEV_AUTHORIZED) {
            continue;
        }
        ++authorized_count;
        authorized_index = i;
        if (state->config.has_last_selected_device
            && device->identity_verified
            && tdc_device_id_equal(&state->config.last_selected_device,
                                   &device->identity)) {
            ++preferred_count;
            preferred_index = i;
            if (device->transport.kind == TDC_TRANSPORT_USB) {
                ++usb_count;
                usb_index = i;
            }
        }
    }

    if (preferred_count == 1) {
        (void)select_device(controller, preferred_index, false);
    } else if (usb_count == 1) {
        /* The same phone over USB and Wi-Fi. Prefer the cable. */
        (void)select_device(controller, usb_index, false);
    } else if (preferred_count == 0 && authorized_count == 1) {
        (void)select_device(controller, authorized_index, false);
    }
}

static bool device_strings_valid(const TdcDevice *device)
{
    return tdc_core_text(device->transport.serial,
                         sizeof device->transport.serial, false)
        && tdc_core_text(device->identity.value,
                         sizeof device->identity.value,
                         !device->identity_verified)
        && tdc_core_text(device->product, sizeof device->product, true)
        && tdc_core_text(device->model, sizeof device->model, true)
        && tdc_core_text(device->device_name,
                         sizeof device->device_name, true)
        && tdc_core_text(device->usb_path, sizeof device->usb_path, true)
        && tdc_core_text(device->adb_guid, sizeof device->adb_guid, true)
        && (!device->has_endpoint
            || (device->endpoint.port != 0
                && tdc_core_text(device->endpoint.host,
                                 sizeof device->endpoint.host, false)));
}

static bool same_transport(const TdcDevice *a, const TdcDevice *b)
{
    return a->transport.kind == b->transport.kind
        && strcmp(a->transport.serial, b->transport.serial) == 0
        && (!(a->transport.has_adb_transport_id
              && b->transport.has_adb_transport_id)
            || a->transport.adb_transport_id == b->transport.adb_transport_id)
        && (!(a->identity_verified && b->identity_verified)
            || tdc_device_id_equal(&a->identity, &b->identity));
}

static bool inventory_has_key(const TdcDeviceList *list,
                              size_t count,
                              TdcTransportKey key)
{
    size_t i;

    for (i = 0; i < count; ++i) {
        if (list->devices[i].transport.transport_key == key) {
            return true;
        }
    }
    return false;
}

static TdcError reduce_inventory(TdcController *controller,
                                 const TdcDeviceList *input,
                                 TdcDeviceList *result)
{
    const TdcDeviceList *previous = &controller->state.devices;
    TdcTransportKey serial = controller->transport_serial;
    size_t i;
    size_t j;

    if (input->count > TDC_MAX_DEVICES) {
        return TDC_ERR_CAPACITY;
    }

    *result = (TdcDeviceList){0};
    result->count = input->count;
    result->inventory_rev =
        tdc_core_next(controller->state.revisions.inventory_rev);

    for (i = 0; i < input->count; ++i) {
        const TdcDevice *source = &input->devices[i];
        TdcDevice *device = &result->devices[i];
        const TdcDevice *match = NULL;
        TdcTransportKey key = source->transport.transport_key;
        TdcGeneration incarnation = source->transport.transport_incarnation;

        if (!device_strings_valid(source)
            || (unsigned)source->state > (unsigned)TDC_DEV_SIDELOAD
            || (unsigned)source->transport.kind
                   > (unsigned)TDC_TRANSPORT_EMULATOR) {
            return TDC_ERR_MALFORMED;
        }
        *device = *source;
        for (j = 0; j < previous->count; ++j) {
            const TdcDevice *old = &previous->devices[j];

            if ((key != TDC_TRANSPORT_KEY_NONE
                 && key == old->transport.transport_key)
                || (key == TDC_TRANSPORT_KEY_NONE
                    && same_transport(source, old))) {
                if (match != NULL) {
                    return TDC_ERR_AMBIGUOUS;
                }
                match = old;
            }
        }

        if (match != NULL) {
            key = match->transport.transport_key;
            if (!same_transport(source, match)) {
                if (incarnation <= match->transport.transport_incarnation) {
                    incarnation =
                        tdc_core_next(match->transport.transport_incarnation);
                }
            } else if (incarnation == TDC_GENERATION_NONE) {
                incarnation = match->transport.transport_incarnation;
            } else if (incarnation < match->transport.transport_incarnation) {
                return TDC_ERR_STALE;
            }
        } else if (key == TDC_TRANSPORT_KEY_NONE) {
            do {
                serial = tdc_core_next(serial);
                key = serial;
            } while (inventory_has_key(result, i, key)
                     || inventory_has_key(previous, previous->count, key)
                     || inventory_has_key(input, input->count, key));
        }
        if (key > serial) {
            serial = key;
        }
        if (incarnation == TDC_GENERATION_NONE) {
            incarnation = UINT64_C(1);
        }
        if (inventory_has_key(result, i, key)) {
            return TDC_ERR_AMBIGUOUS;
        }
        for (j = 0; j < i; ++j) {
            if (same_transport(&result->devices[j], device)) {
                return TDC_ERR_AMBIGUOUS;
            }
        }
        device->transport.transport_key = key;
        device->transport.transport_incarnation = incarnation;
    }
    controller->transport_serial = serial;
    return TDC_OK;
}

static TdcError inventory_arrived(TdcController *controller,
                                  const TdcDeviceList *input)
{
    TdcStateSnapshot *state = &controller->state;
    TdcDeviceList devices = {0};
    TdcNearbyList nearby = {0};
    TdcDevice previous = {0};
    size_t index = 0;
    bool had_device = tdc_state_selected_device(state, &index) == TDC_OK;
    TdcError error;

    if (had_device) {
        previous = state->devices.devices[index];
    }

    error = reduce_inventory(controller, input, &devices);
    if (error != TDC_OK) {
        return error;
    }
    error = tdc_nearby_correlate(&state->discovery, &devices,
                                 controller->now_us, &nearby);
    if (error != TDC_OK) {
        return error;
    }
    state->devices = devices;
    state->revisions.inventory_rev = devices.inventory_rev;
    state->nearby = nearby;

    if (state->has_selection) {
        error = tdc_state_selected_device(state, &index);
        if (error != TDC_OK) {
            invalidate_capabilities(controller);
            state->has_selection = false;
            state->selected = (TdcTransportSelection){0};
            if (state->explicit_start_active) {
                if (had_device && !state->reconnect.active) {
                    controller->reconnect_device = previous;
                }
                if (!state->reconnect.active) {
                    (void)capture_failure(controller,
                                          TDC_ERR_DEVICE_DISCONNECTED, true);
                }
            } else if (!session_busy(state)) {
                state->session = TDC_SESSION_STOPPED;
                if (had_device && previous.identity_verified
                    && tdc_device_find_rebind(&previous, &state->devices,
                                              &index) == TDC_OK) {
                    TdcDevice *rebound = &state->devices.devices[index];

                    if (rebound->transport.transport_incarnation
                        <= previous.transport.transport_incarnation) {
                        rebound->transport.transport_incarnation =
                            tdc_core_next(previous.transport.transport_incarnation);
                    }
                    (void)select_device(controller, index, false);
                }
            }
        } else {
            const TdcDevice *selected = &state->devices.devices[index];

            error = device_error(selected);
            if (error != TDC_OK) {
                invalidate_capabilities(controller);
                if (state->explicit_start_active && !state->reconnect.active) {
                    (void)capture_failure(controller, error, true);
                } else if (!session_busy(state)) {
                    state->session = TDC_SESSION_STOPPED;
                }
            } else if (had_device && !previous.identity_verified
                       && selected->identity_verified
                       && !session_busy(state)) {
                restore_selection(controller, selected);
            }
        }
    }

    error = tdc_pair_refresh(controller);
    auto_select(controller);
    return error;
}

static TdcError discovery_arrived(TdcController *controller,
                                  const TdcEvent *event)
{
    TdcStateSnapshot *state = &controller->state;
    TdcDiscovery discovery = {0};
    TdcNearbyList nearby = {0};
    TdcMdnsBatch expiry = {0};
    const TdcMdnsBatch *batch;
    TdcError error;

    if (event->kind == TDC_EVENT_DISCOVERY_EXPIRED) {
        expiry.provider = TDC_MDNS_PROVIDER_AVAHI;
        batch = &expiry;
    } else {
        batch = &event->data.discovery;
    }
    if (batch->count > TDC_MAX_MDNS) {
        return TDC_ERR_CAPACITY;
    }
    error = tdc_discovery_apply(&state->discovery, batch,
                                controller->now_us, &discovery);
    if (error != TDC_OK) {
        return error;
    }
    error = tdc_nearby_correlate(&discovery, &state->devices,
                                 controller->now_us, &nearby);
    if (error != TDC_OK) {
        return error;
    }
    state->discovery = discovery;
    state->nearby = nearby;
    state->revisions.discovery_gen = discovery.discovery_gen;
    return tdc_pair_refresh(controller);
}

static TdcReceiverTestResult *test_result(TdcStateSnapshot *state,
                                         TdcOutputKind output)
{
    return output == TDC_OUTPUT_CAMERA
        ? &state->diagnostics.camera_test : &state->diagnostics.mic_test;
}

static void cancel_test(TdcController *controller, bool notify)
{
    TdcStateSnapshot *state = &controller->state;

    if (state->receiver_test == TDC_TEST_RUNNING) {
        TdcReceiverTestResult *result =
            test_result(state, state->tested_output);

        tdc_core_end(controller, TDC_OP_RECEIVER_TEST, notify);
        state->receiver_test = TDC_TEST_CANCELED;
        result->state = TDC_TEST_CANCELED;
        result->error = TDC_ERR_CANCELED;
        state->diagnostics.revision =
            tdc_core_next(state->diagnostics.revision);
    }
}

static void reset_evidence(TdcController *controller)
{
    TdcStateSnapshot *state = &controller->state;

    cancel_test(controller, true);
    state->receiver_test = TDC_TEST_NOT_REQUESTED;
    state->test_token = (TdcTestToken){0};
    state->test_token.tested_node_id = TDC_NODE_ID_INVALID;
    state->diagnostics.camera_test = (TdcReceiverTestResult){0};
    state->diagnostics.camera_test.output = TDC_OUTPUT_CAMERA;
    state->diagnostics.mic_test = (TdcReceiverTestResult){0};
    state->diagnostics.mic_test.output = TDC_OUTPUT_MICROPHONE;
}

static void invalidate_session(TdcController *controller,
                               TdcVideoContentState slate)
{
    TdcStateSnapshot *state = &controller->state;
    bool muted = state->publication.muted;

    state->revisions.session_gen =
        tdc_core_next(state->revisions.session_gen);
    state->revisions.video_epoch =
        tdc_core_next(state->revisions.video_epoch);
    state->revisions.preview_vis_gen =
        tdc_core_next(state->revisions.preview_vis_gen);
    state->publication = (TdcPublicationState){0};
    state->publication.muted = muted;
    state->video_content = slate;
    state->mic_content = TDC_MIC_CONTENT_OFF;
    state->health = (TdcSessionHealth){0};
    state->mic_meter = (TdcMicMeter){0};
    state->profiles.effective = (TdcEffectiveProfile){0};
    clear_preview(state);

    /* Advance the privacy gates before cancellation or teardown submission. */
    tdc_backend_invalidate_session_sync(
        controller->backend, state->revisions.session_gen,
        state->revisions.video_epoch, state->revisions.preview_vis_gen, slate);

    tdc_core_end(controller, TDC_OP_SESSION, false);
    tdc_core_end(controller, TDC_OP_WATCHDOG, true);
    tdc_core_end(controller, TDC_OP_RESTART_TIMER, true);
    tdc_core_end(controller, TDC_OP_RECONNECT, true);
    tdc_core_end(controller, TDC_OP_PREVIEW, false);
    reset_evidence(controller);
    update_media_operations(controller);
    log_event(controller, TDC_OP_SESSION, TDC_DIAG_PRIVACY_GATE,
              TDC_OK, controller->now_us);
}

static TdcError submit_teardown(TdcController *controller)
{
    TdcRequest request = {0};

    request.kind = TDC_REQ_STOP_SESSION;
    return tdc_core_submit(controller, TDC_OP_TEARDOWN, &request);
}

static TdcError stop_capture(TdcController *controller)
{
    TdcStateSnapshot *state = &controller->state;
    TdcError error;

    state->explicit_start_active = false;
    state->session = TDC_SESSION_STOPPING;
    state->reconnect = (TdcReconnectState){0};
    state->profiles.pending = (TdcPendingProfile){0};
    state->session_error = TDC_OK;
    invalidate_session(controller, TDC_VIDEO_CONTENT_STOPPED_SLATE);
    state->has_active_plan = false;
    state->active_plan = (TdcLaunchPlan){0};
    controller->start_options = (TdcStartOptions){0};
    controller->reconnect_device = (TdcDevice){0};
    tdc_core_end(controller, TDC_OP_PROBE, true);
    tdc_core_end(controller, TDC_OP_TEARDOWN, true);
    error = submit_teardown(controller);
    if (error != TDC_OK) {
        state->session = TDC_SESSION_STOPPED;
        state->session_error = error;
    }
    return error;
}

static TdcError terminal_capture_failure(TdcController *controller,
                                         TdcError error)
{
    TdcStateSnapshot *state = &controller->state;

    state->explicit_start_active = false;
    state->has_active_plan = false;
    state->active_plan = (TdcLaunchPlan){0};
    state->profiles.pending = (TdcPendingProfile){0};
    state->reconnect.active = false;
    state->reconnect.next_attempt_us = 0;
    state->session = TDC_SESSION_FAILED;
    state->session_error = error;
    state->video_content = TDC_VIDEO_CONTENT_STOPPED_SLATE;
    state->mic_content = TDC_MIC_CONTENT_OFF;
    state->publication.session_live = false;
    state->publication.video_eligible = false;
    state->publication.audio_enabled = false;
    state->publication.pcm_fresh = false;
    clear_preview(state);
    tdc_core_end(controller, TDC_OP_RECONNECT, true);
    tdc_core_end(controller, TDC_OP_PROBE, true);
    tdc_core_end(controller, TDC_OP_RESTART_TIMER, true);
    tdc_core_end(controller, TDC_OP_WATCHDOG, true);
    tdc_core_end(controller, TDC_OP_SESSION, true);
    tdc_core_end(controller, TDC_OP_TEARDOWN, true);
    update_media_operations(controller);
    return error;
}

static bool transient_capture_error(TdcError error)
{
    switch (error) {
    case TDC_ERR_DEVICE_DISCONNECTED:
    case TDC_ERR_DEVICE_OFFLINE:
    case TDC_ERR_ADB_UNAVAILABLE:
    case TDC_ERR_IO:
    case TDC_ERR_TIMEOUT:
    case TDC_ERR_FIRST_FRAME_TIMEOUT:
    case TDC_ERR_CONTENT_STALE:
    case TDC_ERR_LAUNCH_FAILED:
    case TDC_ERR_PROBE_FAILED:
        return true;
    default:
        return false;
    }
}

static TdcError capture_failure(TdcController *controller,
                                TdcError error,
                                bool reconnect)
{
    TdcStateSnapshot *state = &controller->state;
    bool retry = reconnect && state->explicit_start_active
        && state->config.session.bounded_reconnect
        && controller->reconnect_device.identity_verified
        && transient_capture_error(error);
    TdcError scheduled;

    if (error == TDC_OK) {
        error = TDC_ERR_INTERNAL;
    }
    if (!retry) {
        state->explicit_start_active = false;
    }
    invalidate_session(controller, retry
                       ? TDC_VIDEO_CONTENT_RECONFIGURING_SLATE
                       : TDC_VIDEO_CONTENT_STOPPED_SLATE);
    tdc_core_end(controller, TDC_OP_TEARDOWN, true);
    state->profiles.pending = (TdcPendingProfile){0};
    state->session_error = error;

    if (retry) {
        invalidate_capabilities(controller);
        scheduled = tdc_reconnect_schedule(controller);
        if (scheduled == TDC_OK) {
            log_event(controller, TDC_OP_RECONNECT, TDC_DIAG_RECONNECT,
                      error, controller->now_us);
            return TDC_OK;
        }
        state->explicit_start_active = false;
        invalidate_session(controller, TDC_VIDEO_CONTENT_STOPPED_SLATE);
        return terminal_capture_failure(controller, scheduled);
    }
    return terminal_capture_failure(controller, error);
}

static TdcError retry_reconnect(TdcController *controller, TdcError reason)
{
    TdcError error;

    controller->state.session_error = reason;
    error = tdc_reconnect_schedule(controller);
    if (error != TDC_OK) {
        return capture_failure(controller, error, false);
    }
    return TDC_OK;
}

static TdcError reconnect_due(TdcController *controller)
{
    TdcStateSnapshot *state = &controller->state;
    TdcDevice *device;
    size_t index;
    TdcError error;

    tdc_core_end(controller, TDC_OP_RECONNECT, false);
    error = tdc_reconnect_target(controller, &index);
    if (error == TDC_ERR_TIMEOUT || error == TDC_ERR_INVALID_STATE
        || error == TDC_ERR_IDENTITY_MISMATCH) {
        return capture_failure(controller, error, false);
    }
    if (error != TDC_OK) {
        if (!state->operations[TDC_OP_TRACK_DEVICES].active) {
            TdcRequest request = {0};

            request.kind = TDC_REQ_REFRESH_DEVICES;
            (void)tdc_core_submit(controller, TDC_OP_TRACK_DEVICES, &request);
        }
        return retry_reconnect(controller, error);
    }

    device = &state->devices.devices[index];
    if (device->transport.transport_incarnation
        <= controller->reconnect_device.transport.transport_incarnation) {
        device->transport.transport_incarnation = tdc_core_next(
            controller->reconnect_device.transport.transport_incarnation);
    }
    state->selected = selection_of(device);
    state->has_selection = true;
    invalidate_capabilities(controller);
    controller->reconnect_device = *device;
    error = start_probe(controller, state->selected);
    if (error != TDC_OK) {
        return retry_reconnect(controller, error);
    }
    return TDC_OK;
}

static TdcError start_probe(TdcController *controller,
                            TdcTransportSelection selection)
{
    TdcStateSnapshot *state = &controller->state;
    TdcRequest request = {0};
    size_t index;
    TdcError error;

    if (state->dependencies.applying) {
        return TDC_ERR_BUSY;
    }
    error = tdc_device_find(&state->devices, selection, &index);
    if (error != TDC_OK) {
        return error;
    }
    error = device_error(&state->devices.devices[index]);
    if (error != TDC_OK) {
        return error;
    }
    if (!state->has_selection || !selection_equal(state->selected, selection)) {
        if (state->explicit_start_active) {
            return TDC_ERR_STALE;
        }
        error = tdc_core_select(controller, index);
        if (error != TDC_OK) {
            return error;
        }
    }

    invalidate_capabilities(controller);
    state->session = state->reconnect.active
        ? TDC_SESSION_RECONNECTING : TDC_SESSION_PROBING;
    request.kind = TDC_REQ_PROBE_DEVICE;
    request.data.probe_transport = state->devices.devices[index].transport;
    error = tdc_core_submit(controller, TDC_OP_PROBE, &request);
    if (error != TDC_OK) {
        state->session_error = error;
        if (!state->explicit_start_active) {
            state->session = TDC_SESSION_FAILED;
        }
    }
    return error;
}

static TdcError schedule_watchdog(TdcController *controller)
{
    TdcRequest request = {0};

    request.kind = TDC_REQ_SCHEDULE_TIMER;
    request.data.timer.delay_us = TDC_WATCHDOG_INTERVAL_US;
    return tdc_core_submit(controller, TDC_OP_WATCHDOG, &request);
}

static TdcError launch_capture(TdcController *controller)
{
    TdcStateSnapshot *state = &controller->state;
    TdcLaunchPlan plan = {0};
    TdcSessionToken token;
    TdcRequest request = {0};
    const TdcDevice *device;
    size_t index;
    TdcError error;

    if (!state->explicit_start_active || state->shutting_down) {
        return TDC_ERR_INVALID_STATE;
    }
    if (state->reconnect.active
        && controller->now_us >= state->reconnect.deadline_us) {
        return capture_failure(controller, TDC_ERR_TIMEOUT, false);
    }

    error = tdc_state_selected_device(state, &index);
    if (error != TDC_OK) {
        return capture_failure(controller, TDC_ERR_DEVICE_DISCONNECTED, true);
    }
    device = &state->devices.devices[index];
    error = device_error(device);
    if (error != TDC_OK) {
        return capture_failure(controller, error, true);
    }
    if (!state->has_capabilities
        || !tdc_probe_token_equal(state->capabilities.token,
                                  tdc_state_probe_token(state))) {
        return capture_failure(controller, TDC_ERR_PROBE_FAILED, true);
    }
    if (!state->profiles.has_validated
        || state->profiles.validated.draft_rev != state->revisions.draft_rev
        || !tdc_probe_token_equal(state->profiles.validated.probe,
                                  tdc_state_probe_token(state))) {
        error = validate_draft(state);
        if (error != TDC_OK || !state->profiles.has_validated) {
            return capture_failure(controller,
                                   error == TDC_OK
                                       ? TDC_ERR_INVALID_PROFILE : error,
                                   false);
        }
    }

    state->revisions.launch_plan_rev =
        tdc_core_next(state->revisions.launch_plan_rev);
    token = tdc_state_session_token(state);
    error = tdc_capture_profile_build_launch_plan(
        &state->profiles.validated, device, &controller->start_options,
        token, state->revisions.dependencies_rev, &plan);
    if (error != TDC_OK) {
        return capture_failure(controller, error, false);
    }

    tdc_core_end(controller, TDC_OP_RESTART_TIMER, true);
    state->active_plan = plan;
    state->has_active_plan = true;
    state->profiles.pending = (TdcPendingProfile){0};
    state->profiles.pending.phase = TDC_PENDING_APPLYING;
    state->profiles.pending.requested = plan.profile;
    state->profiles.pending.has_launch_plan = true;
    state->profiles.pending.launch_plan = plan;
    state->session = TDC_SESSION_STARTING;
    state->session_error = TDC_OK;
    state->health = (TdcSessionHealth){0};
    state->health.started_at_us = controller->now_us;
    state->health.first_frame_deadline_us =
        tdc_core_deadline(controller->now_us, TDC_FIRST_FRAME_TIMEOUT_US);
    state->health.awaiting_keyframe = true;
    controller->reconnect_device = *device;

    request.kind = TDC_REQ_START_SESSION;
    request.data.launch_plan = plan;
    error = tdc_core_submit(controller, TDC_OP_SESSION, &request);
    if (error != TDC_OK) {
        return capture_failure(controller, error, true);
    }

    error = schedule_watchdog(controller);
    if (error != TDC_OK) {
        tdc_core_end(controller, TDC_OP_SESSION, true);
        return capture_failure(controller, error, false);
    }
    return TDC_OK;
}

static TdcError start_reason(const TdcStateSnapshot *state)
{
    size_t index;
    TdcError error;

    if (state->shutting_down) {
        return TDC_ERR_INVALID_STATE;
    }
    if (session_busy(state) || state->dependencies.applying
        || state->operations[TDC_OP_CONFIG_LOAD].active) {
        return TDC_ERR_BUSY;
    }
    if (state->adb.state == TDC_ADB_GUARD_CONFLICT) {
        return TDC_ERR_ADB_CONFLICT;
    }
    if (state->adb.state == TDC_ADB_GUARD_MISSING) {
        return TDC_ERR_ADB_MISSING;
    }
    if (state->adb.state == TDC_ADB_GUARD_FAILED) {
        return state->adb.error == TDC_OK
            ? TDC_ERR_ADB_UNAVAILABLE : state->adb.error;
    }
    error = tdc_state_selected_device(state, &index);
    if (error != TDC_OK) {
        return error;
    }
    error = device_error(&state->devices.devices[index]);
    if (error != TDC_OK) {
        return error;
    }
    if (state->profiles.validation_issue.error != TDC_OK) {
        return state->profiles.validation_issue.error;
    }
    return TDC_OK;
}

static TdcError start_capture(TdcController *controller)
{
    TdcStateSnapshot *state = &controller->state;
    TdcStartOptions options = {0};
    size_t index;
    TdcError error = start_reason(state);

    if (error != TDC_OK) {
        return error;
    }
    error = tdc_config_start_options(&state->config, &options);
    if (error != TDC_OK) {
        return error;
    }
    error = tdc_state_selected_device(state, &index);
    if (error != TDC_OK) {
        return error;
    }

    controller->start_options = options;
    controller->reconnect_device = state->devices.devices[index];
    state->reconnect = (TdcReconnectState){0};
    state->explicit_start_active = true;
    state->session_error = TDC_OK;
    state->publication.muted = false;
    tdc_backend_set_mute(controller->backend, false);
    invalidate_session(controller, TDC_VIDEO_CONTENT_STOPPED_SLATE);
    state->has_active_plan = false;
    state->profiles.pending = (TdcPendingProfile){0};
    tdc_backend_publish_composition(controller->backend, &state->composition);

    if (state->operations[TDC_OP_PROBE].active
        && tdc_state_accepts_operation(
            state, state->operations[TDC_OP_PROBE].token)) {
        state->session = TDC_SESSION_PROBING;
        return TDC_OK;
    }
    if (!state->has_capabilities
        || !tdc_probe_token_equal(state->capabilities.token,
                                  tdc_state_probe_token(state))) {
        error = start_probe(controller, state->selected);
        if (error != TDC_OK) {
            return capture_failure(controller, error, false);
        }
        return TDC_OK;
    }
    return launch_capture(controller);
}

static TdcError probe_completed(TdcController *controller,
                                const TdcCapabilities *capabilities)
{
    TdcStateSnapshot *state = &controller->state;
    size_t i;
    TdcError error = TDC_OK;

    tdc_core_end(controller, TDC_OP_PROBE, false);
    if (capabilities->camera_count > TDC_MAX_CAMERAS
        || capabilities->display_count > TDC_MAX_DISPLAYS
        || capabilities->encoder_count > TDC_MAX_ENCODERS) {
        error = TDC_ERR_CAPACITY;
    }
    if (error == TDC_OK) {
        for (i = 0; i < capabilities->camera_count; ++i) {
            const TdcCameraInfo *camera = &capabilities->cameras[i];

            if (camera->size_count > TDC_MAX_SIZES) {
                error = TDC_ERR_CAPACITY;
                break;
            }
            if (!tdc_core_text(camera->camera.camera_id,
                               sizeof camera->camera.camera_id, true)
                || !tdc_core_text(camera->camera.physical_id,
                                  sizeof camera->camera.physical_id, true)) {
                error = TDC_ERR_INVALID_UTF8;
                break;
            }
        }
    }
    if (error == TDC_OK) {
        for (i = 0; i < capabilities->display_count; ++i) {
            if (!tdc_core_text(capabilities->displays[i].name,
                               sizeof capabilities->displays[i].name, true)) {
                error = TDC_ERR_INVALID_UTF8;
                break;
            }
        }
    }
    if (error == TDC_OK) {
        for (i = 0; i < capabilities->encoder_count; ++i) {
            if (!tdc_core_text(capabilities->encoders[i].name,
                               sizeof capabilities->encoders[i].name, false)) {
                error = TDC_ERR_INVALID_UTF8;
                break;
            }
        }
    }
    if (error != TDC_OK) {
        if (state->explicit_start_active) {
            return capture_failure(controller, error, false);
        }
        state->session = TDC_SESSION_FAILED;
        state->session_error = error;
        return error;
    }

    state->capabilities = *capabilities;
    state->has_capabilities = true;
    error = validate_draft(state);
    state->session = TDC_SESSION_READY;
    state->session_error = TDC_OK;
    if (state->explicit_start_active) {
        if (error != TDC_OK) {
            return capture_failure(controller, error, false);
        }
        return launch_capture(controller);
    }
    return error;
}

static TdcError schedule_restart(TdcController *controller)
{
    TdcStateSnapshot *state = &controller->state;
    TdcRequest request = {0};
    TdcError error;

    tdc_core_end(controller, TDC_OP_RESTART_TIMER, true);
    state->profiles.pending = (TdcPendingProfile){0};

    if (!state->explicit_start_active || !state->has_active_plan
        || !state->profiles.has_validated
        || state->reconnect.active
        || state->operations[TDC_OP_TEARDOWN].active) {
        return TDC_OK;
    }
    if (tdc_capture_profile_equal(&state->active_plan.profile.requested,
                                  &state->profiles.validated.requested)) {
        if (!state->publication.session_live) {
            state->profiles.pending.phase = TDC_PENDING_APPLYING;
            state->profiles.pending.requested = state->active_plan.profile;
            state->profiles.pending.has_launch_plan = true;
            state->profiles.pending.launch_plan = state->active_plan;
        }
        return TDC_OK;
    }

    state->profiles.pending.phase = TDC_PENDING_DEBOUNCE;
    state->profiles.pending.requested = state->profiles.validated;
    state->profiles.pending.apply_after_us =
        tdc_core_deadline(controller->now_us, TDC_PROFILE_RESTART_DELAY_US);
    request.kind = TDC_REQ_SCHEDULE_TIMER;
    request.data.timer.delay_us = TDC_PROFILE_RESTART_DELAY_US;
    error = tdc_core_submit(controller, TDC_OP_RESTART_TIMER, &request);
    if (error != TDC_OK) {
        state->profiles.pending = (TdcPendingProfile){0};
    }
    return error;
}

static TdcError restart_due(TdcController *controller)
{
    TdcStateSnapshot *state = &controller->state;
    TdcError error;

    tdc_core_end(controller, TDC_OP_RESTART_TIMER, false);
    if (!state->explicit_start_active || !state->profiles.has_validated
        || state->profiles.validated.draft_rev != state->revisions.draft_rev) {
        state->profiles.pending = (TdcPendingProfile){0};
        return TDC_ERR_INVALID_STATE;
    }

    state->session = TDC_SESSION_RECONFIGURING;
    state->profiles.pending.phase = TDC_PENDING_APPLYING;
    state->profiles.pending.apply_after_us = 0;
    invalidate_session(controller, TDC_VIDEO_CONTENT_RECONFIGURING_SLATE);
    error = submit_teardown(controller);
    if (error != TDC_OK) {
        return capture_failure(controller, error, false);
    }
    return TDC_OK;
}

static TdcError set_preset(TdcCaptureProfile *profile,
                           TdcProfilePreset preset)
{
    switch (preset) {
    case TDC_PROFILE_AUTO:
        profile->size = (TdcSize){0};
        profile->fps = 0;
        break;
    case TDC_PROFILE_720P30:
        profile->size = (TdcSize){1280u, 720u};
        profile->fps = 30;
        break;
    case TDC_PROFILE_1080P30:
        profile->size = (TdcSize){1920u, 1080u};
        profile->fps = 30;
        break;
    case TDC_PROFILE_1080P60:
        profile->size = (TdcSize){1920u, 1080u};
        profile->fps = 60;
        break;
    case TDC_PROFILE_4K30:
        profile->size = (TdcSize){3840u, 2160u};
        profile->fps = 30;
        break;
    case TDC_PROFILE_CUSTOM:
        break;
    default:
        return TDC_ERR_INVALID_ARGUMENT;
    }
    profile->preset = preset;
    return TDC_OK;
}

static TdcError patch_profile(TdcController *controller,
                              const TdcSettingPatch *patch)
{
    TdcStateSnapshot *state = &controller->state;
    TdcCaptureProfile profile = state->profiles.draft.value;
    const TdcSettingValue *value = &patch->value;
    TdcProfileIssue issue = {0};
    TdcError error;
    TdcError saved;

    switch (patch->setting) {
    case TDC_SETTING_CAMERA:
        if (profile.kind != TDC_SOURCE_CAMERA) {
            return TDC_ERR_INVALID_STATE;
        }
        if (!tdc_core_text(value->camera.camera_id,
                           sizeof value->camera.camera_id, true)
            || !tdc_core_text(value->camera.physical_id,
                              sizeof value->camera.physical_id, true)) {
            return TDC_ERR_INVALID_UTF8;
        }
        profile.source.camera.camera = value->camera;
        break;
    case TDC_SETTING_DISPLAY:
        if (profile.kind != TDC_SOURCE_SCREEN) {
            return TDC_ERR_INVALID_STATE;
        }
        profile.source.screen.display_id = value->display_id;
        break;
    case TDC_SETTING_PROFILE:
        error = set_preset(&profile, value->profile);
        if (error != TDC_OK) {
            return error;
        }
        break;
    case TDC_SETTING_SIZE:
        profile.size = value->size;
        profile.preset = TDC_PROFILE_CUSTOM;
        break;
    case TDC_SETTING_FPS:
        profile.fps = value->fps;
        profile.preset = TDC_PROFILE_CUSTOM;
        break;
    case TDC_SETTING_ORIENTATION:
        profile.orientation = value->orientation;
        break;
    case TDC_SETTING_CODEC:
        profile.codec = value->codec;
        break;
    case TDC_SETTING_BITRATE:
        profile.bitrate_bps = value->bitrate_bps;
        break;
    case TDC_SETTING_ENCODER:
        if (!tdc_core_text(value->encoder, sizeof value->encoder, true)) {
            return TDC_ERR_INVALID_UTF8;
        }
        memset(profile.encoder, 0, sizeof profile.encoder);
        memcpy(profile.encoder, value->encoder, strlen(value->encoder) + 1u);
        break;
    case TDC_SETTING_HARDWARE_ZOOM:
        if (profile.kind != TDC_SOURCE_CAMERA) {
            return TDC_ERR_INVALID_STATE;
        }
        profile.source.camera.hardware_zoom = value->hardware_zoom;
        break;
    case TDC_SETTING_AUDIO_SOURCE:
        profile.audio_source = value->audio_source;
        break;
    default:
        return TDC_ERR_INVALID_ARGUMENT;
    }

    error = tdc_capture_profile_check(&profile, &issue);
    if (error != TDC_OK) {
        return error;
    }
    if (tdc_capture_profile_equal(&profile, &state->profiles.draft.value)) {
        return TDC_OK;
    }

    set_draft(state, &profile);
    error = validate_draft(state);
    tdc_core_end(controller, TDC_OP_RESTART_TIMER, true);
    if (state->profiles.pending.phase == TDC_PENDING_DEBOUNCE) {
        state->profiles.pending = (TdcPendingProfile){0};
    }
    if (error != TDC_OK) {
        return error;
    }
    saved = persist_device(state);
    if (state->explicit_start_active && state->has_capabilities) {
        error = schedule_restart(controller);
        if (error != TDC_OK) {
            return error;
        }
    }
    return saved;
}

static TdcError patch_stopped(TdcController *controller,
                              const TdcSettingPatch *patch)
{
    TdcStateSnapshot *state = &controller->state;
    TdcCaptureProfile profile = {0};
    const TdcSavedDevice *saved = NULL;
    size_t index;
    TdcError error;

    if (session_busy(state) || state->dependencies.applying) {
        return TDC_ERR_BUSY;
    }
    if (patch->setting == TDC_SETTING_DEVICE) {
        if (patch->value.device.transport_key == TDC_TRANSPORT_KEY_NONE
            && patch->value.device.transport_incarnation
                   == TDC_GENERATION_NONE) {
            invalidate_capabilities(controller);
            state->has_selection = false;
            state->selected = (TdcTransportSelection){0};
            state->session = TDC_SESSION_STOPPED;
            return TDC_OK;
        }
        error = tdc_device_find(&state->devices, patch->value.device, &index);
        return error == TDC_OK ? tdc_core_select(controller, index) : error;
    }
    if (patch->setting != TDC_SETTING_VIDEO_SOURCE
        || (patch->value.video_source != TDC_SOURCE_CAMERA
            && patch->value.video_source != TDC_SOURCE_SCREEN)) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    if (state->video_source == patch->value.video_source) {
        return TDC_OK;
    }
    if (tdc_state_selected_device(state, &index) == TDC_OK) {
        saved = saved_device(state, &state->devices.devices[index]);
    }
    if (saved != NULL) {
        profile = patch->value.video_source == TDC_SOURCE_CAMERA
            ? saved->camera : saved->screen;
    } else {
        tdc_capture_profile_defaults(patch->value.video_source, &profile);
    }
    set_draft(state, &profile);
    state->profiles.pending = (TdcPendingProfile){0};
    error = validate_draft(state);
    if (error != TDC_OK) {
        return error;
    }
    return persist_device(state);
}

static TdcError patch_composition(TdcController *controller,
                                  const TdcSettingPatch *patch)
{
    TdcStateSnapshot *state = &controller->state;
    TdcComposition composition = state->composition;
    bool transform = false;
    TdcError error;

    switch (patch->setting) {
    case TDC_SETTING_OUTPUT_ROTATION:
        composition.transform.rotation = patch->value.rotation;
        transform = true;
        break;
    case TDC_SETTING_FRAMING:
        composition.transform.framing = patch->value.framing;
        transform = true;
        break;
    case TDC_SETTING_MIRROR:
        composition.transform.mirror = patch->value.bool_value;
        transform = true;
        break;
    case TDC_SETTING_DIGITAL_ZOOM:
        composition.digital_zoom = patch->value.digital_zoom;
        break;
    case TDC_SETTING_PAN:
        composition.pan = patch->value.pan;
        break;
    case TDC_SETTING_PREVIEW_SCALER:
        composition.preview_scaler = patch->value.scaler;
        break;
    case TDC_SETTING_OUTPUT_SCALER:
        composition.output_scaler = patch->value.scaler;
        break;
    default:
        return TDC_ERR_INVALID_ARGUMENT;
    }
    error = tdc_composition_validate(&composition);
    if (error != TDC_OK) {
        return error;
    }
    publish_composition(controller, &composition);

    if (transform) {
        return persist_device(state);
    }
    if (patch->setting == TDC_SETTING_PREVIEW_SCALER
        || patch->setting == TDC_SETTING_OUTPUT_SCALER) {
        state->config.video.preview_scaler = composition.preview_scaler;
        state->config.video.output_scaler = composition.output_scaler;
        config_changed(state);
    }
    return TDC_OK;
}

static TdcError patch_live(TdcController *controller,
                           const TdcSettingPatch *patch)
{
    TdcStateSnapshot *state = &controller->state;

    switch (patch->setting) {
    case TDC_SETTING_MUTE_OUTPUT:
        state->publication.muted = patch->value.bool_value;
        tdc_backend_set_mute(controller->backend, state->publication.muted);
        update_mic_content(state);
        return TDC_OK;

    case TDC_SETTING_HIDE_PREVIEW:
        if (state->preview.hidden != patch->value.bool_value) {
            state->preview.hidden = patch->value.bool_value;
            publish_visibility(controller);
        }
        return TDC_OK;

    case TDC_SETTING_APPEARANCE:
        if ((unsigned)patch->value.color_scheme > (unsigned)TDC_COLOR_DARK) {
            return TDC_ERR_INVALID_ARGUMENT;
        }
        state->config.appearance.color_scheme = patch->value.color_scheme;
        config_changed(state);
        return TDC_OK;

    case TDC_SETTING_AUTO_SELECT:
        state->config.session.auto_select = patch->value.bool_value;
        config_changed(state);
        auto_select(controller);
        return TDC_OK;

    case TDC_SETTING_SELECT_AFTER_CONNECT:
        state->config.session.select_after_connect = patch->value.bool_value;
        config_changed(state);
        return TDC_OK;

    case TDC_SETTING_BOUNDED_RECONNECT:
        state->config.session.bounded_reconnect = patch->value.bool_value;
        config_changed(state);
        if (!patch->value.bool_value && state->reconnect.active) {
            return stop_capture(controller);
        }
        return TDC_OK;

    default:
        return patch_composition(controller, patch);
    }
}

static TdcError patch_next_start(TdcController *controller,
                                 const TdcSettingPatch *patch)
{
    TdcStateSnapshot *state = &controller->state;
    TdcConfig candidate = state->config;
    TdcConfigIssue issue = {0};
    TdcStartOptions options = {0};
    TdcError error;

    switch (patch->setting) {
    case TDC_SETTING_PREFERRED_OUTPUT_FORMAT:
        candidate.video.preferred_width = patch->value.preferred_output.width;
        candidate.video.preferred_height =
            patch->value.preferred_output.height;
        candidate.video.preferred_fps = patch->value.preferred_output.fps;
        break;
    case TDC_SETTING_PRESENTATION_PACING:
        candidate.video.pacing = patch->value.pacing;
        break;
    case TDC_SETTING_V4L2_ENABLED:
        candidate.outputs.v4l2_enabled = patch->value.bool_value;
        break;
    case TDC_SETTING_V4L2_DEVICE:
        if (!tdc_core_text(patch->value.v4l2_device,
                           sizeof patch->value.v4l2_device, true)) {
            return TDC_ERR_INVALID_UTF8;
        }
        memset(candidate.outputs.v4l2_device, 0,
               sizeof candidate.outputs.v4l2_device);
        memcpy(candidate.outputs.v4l2_device, patch->value.v4l2_device,
               strlen(patch->value.v4l2_device) + 1u);
        break;
    default:
        return TDC_ERR_INVALID_ARGUMENT;
    }
    error = tdc_config_validate(&candidate, &issue);
    if (error == TDC_OK) {
        error = tdc_config_start_options(&candidate, &options);
    }
    if (error != TDC_OK) {
        return error;
    }
    state->config = candidate;
    config_changed(state);
    return TDC_OK;
}

static TdcError patch_dependency(TdcController *controller,
                                 const TdcSettingPatch *patch)
{
    TdcStateSnapshot *state = &controller->state;
    TdcDependenciesConfig draft = state->dependencies.draft;
    const TdcDependencyOverride *value = &patch->value.dependency;

    if (state->dependencies.applying) {
        return TDC_ERR_BUSY;
    }
    if ((value->mode != TDC_DEPENDENCY_DEFAULT
         && value->mode != TDC_DEPENDENCY_CUSTOM)
        || !tdc_core_text(value->path, sizeof value->path, true)) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    switch (patch->setting) {
    case TDC_SETTING_ADB_OVERRIDE:
        draft.adb = *value;
        break;
    case TDC_SETTING_SCRCPY_OVERRIDE:
        draft.scrcpy = *value;
        break;
    default:
        return TDC_ERR_INVALID_ARGUMENT;
    }

    state->dependencies.draft = draft;
    state->dependencies.draft_changed =
        !dependencies_equal(&draft, &state->config.dependencies);
    state->dependencies.error = TDC_OK;
    return TDC_OK;
}

static TdcError patch_setting(TdcController *controller,
                              const TdcSettingPatch *patch)
{
    if (patch->setting == TDC_SETTING_NONE
        || (unsigned)patch->setting >= (unsigned)TDC_SETTING_COUNT) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    switch (tdc_setting_timing(patch->setting)) {
    case TDC_TIMING_STOP_REQUIRED:
        return patch_stopped(controller, patch);
    case TDC_TIMING_RESTART:
        return patch_profile(controller, patch);
    case TDC_TIMING_LIVE:
        return patch_live(controller, patch);
    case TDC_TIMING_NEXT_START:
        return patch_next_start(controller, patch);
    case TDC_TIMING_APPLY_IDLE:
        return patch_dependency(controller, patch);
    default:
        return TDC_ERR_INVALID_ARGUMENT;
    }
}

static bool dependencies_idle(const TdcStateSnapshot *state)
{
    return !state->shutting_down && !session_busy(state)
        && !state->dependencies.applying && !tdc_pair_busy(state)
        && !state->operations[TDC_OP_PROBE].active
        && !state->operations[TDC_OP_ADB_CHECK].active
        && !state->operations[TDC_OP_DISCONNECT].active
        && !state->operations[TDC_OP_CONFIG_LOAD].active
        && !state->operations[TDC_OP_CONFIG_SAVE].active
        && state->receiver_test != TDC_TEST_RUNNING;
}

static TdcError apply_dependencies(TdcController *controller)
{
    TdcStateSnapshot *state = &controller->state;
    TdcConfigIssue issue = {0};
    TdcRequest request = {0};
    TdcError error;

    if (!dependencies_idle(state)) {
        return TDC_ERR_BUSY;
    }
    if (!state->dependencies.draft_changed) {
        return TDC_ERR_INVALID_STATE;
    }
    error = tdc_config_validate_dependencies(&state->dependencies.draft,
                                             &issue);
    if (error != TDC_OK) {
        state->dependencies.error = error;
        return error;
    }

    state->revisions.dependencies_rev =
        tdc_core_next(state->revisions.dependencies_rev);
    state->dependencies.applying = true;
    state->dependencies.error = TDC_OK;
    request.kind = TDC_REQ_APPLY_DEPENDENCIES;
    request.data.dependencies = state->dependencies.draft;
    error = tdc_core_submit(controller, TDC_OP_APPLY_DEPENDENCIES, &request);
    if (error != TDC_OK) {
        state->dependencies.applying = false;
        state->dependencies.error = error;
    }
    return error;
}

static TdcError dependencies_applied(TdcController *controller,
                                    const TdcDependenciesApplied *applied)
{
    TdcStateSnapshot *state = &controller->state;
    TdcConfigIssue issue = {0};
    TdcError error;

    tdc_core_end(controller, TDC_OP_APPLY_DEPENDENCIES, false);
    state->dependencies.applying = false;
    error = tdc_config_validate_dependencies(&applied->validated, &issue);
    if (error == TDC_OK
        && !dependencies_equal(&applied->validated,
                               &state->dependencies.draft)) {
        error = TDC_ERR_DEPENDENCY;
    }
    if (error == TDC_OK
        && (!applied->managed_client_verified || !applied->server_verified
            || (applied->adb_guard.state != TDC_ADB_GUARD_COMPATIBLE
                && applied->adb_guard.state != TDC_ADB_GUARD_NO_SERVER))) {
        error = applied->adb_guard.error == TDC_OK
            ? TDC_ERR_DEPENDENCY : applied->adb_guard.error;
    }
    state->dependencies.error = error;
    if (error != TDC_OK) {
        return error;
    }

    state->config.dependencies = applied->validated;
    state->dependencies.draft = applied->validated;
    state->dependencies.draft_changed = false;
    state->dependencies.adb_verified = true;
    state->dependencies.managed_client_verified =
        applied->managed_client_verified;
    state->dependencies.server_verified = applied->server_verified;
    state->adb = applied->adb_guard;
    config_changed(state);
    invalidate_capabilities(controller);
    state->session = TDC_SESSION_STOPPED;
    tdc_core_end(controller, TDC_OP_TRACK_DEVICES, true);
    tdc_core_end(controller, TDC_OP_DISCOVERY, true);
    state->has_selection = false;
    state->selected = (TdcTransportSelection){0};
    state->devices = (TdcDeviceList){0};
    state->revisions.inventory_rev =
        tdc_core_next(state->revisions.inventory_rev);
    state->devices.inventory_rev = state->revisions.inventory_rev;
    state->discovery = (TdcDiscovery){0};
    state->revisions.discovery_gen =
        tdc_core_next(state->revisions.discovery_gen);
    state->discovery.discovery_gen = state->revisions.discovery_gen;
    state->nearby = (TdcNearbyList){0};
    state->nearby.discovery_gen = state->revisions.discovery_gen;
    return TDC_OK;
}

static TdcError save_config(TdcController *controller)
{
    TdcStateSnapshot *state = &controller->state;
    TdcConfigIssue issue = {0};
    TdcRequest request = {0};
    TdcError error;

    if (!tdc_config_can_save(&state->config_state.report,
                             state->config_state.migration_backup_complete)) {
        state->config_state.save_error = TDC_ERR_CONFIG_READ_ONLY;
        log_event(controller, TDC_OP_CONFIG_SAVE,
                  TDC_DIAG_CONFIG_PROTECTED, TDC_ERR_CONFIG_READ_ONLY,
                  controller->now_us);
        return TDC_ERR_CONFIG_READ_ONLY;
    }
    if (state->config_state.save_in_progress
        || state->operations[TDC_OP_CONFIG_LOAD].active
        || state->dependencies.applying) {
        return TDC_ERR_BUSY;
    }
    error = tdc_config_validate(&state->config, &issue);
    if (error != TDC_OK) {
        state->config_state.save_error = error;
        return error;
    }
    request.kind = TDC_REQ_SAVE_CONFIG;
    request.data.config_save.config = state->config;
    request.data.config_save.backup_before_write =
        state->config_state.report.backup_required
        && !state->config_state.migration_backup_complete;
    request.data.config_save.backup_from_version =
        state->config_state.report.source_schema_version;
    state->config_state.save_in_progress = true;
    state->config_state.save_error = TDC_OK;
    error = tdc_core_submit(controller, TDC_OP_CONFIG_SAVE, &request);
    if (error != TDC_OK) {
        state->config_state.save_in_progress = false;
        state->config_state.save_error = error;
    }
    return error;
}

static TdcError config_loaded(TdcController *controller,
                              const TdcConfigLoaded *loaded,
                              TdcError event_error)
{
    TdcStateSnapshot *state = &controller->state;
    TdcConfig config = {0};
    TdcConfigIssue issue = {0};
    TdcComposition composition = state->composition;
    TdcError error = event_error;
    size_t index;

    tdc_core_end(controller, TDC_OP_CONFIG_LOAD, false);
    state->config_state.report = loaded->report;
    state->config_state.migration_backup_complete =
        loaded->migration_backup_complete;

    if (event_error != TDC_OK) {
        state->config_state.report.write_protected = true;
        if (state->config_state.report.status == TDC_CONFIG_NOT_LOADED) {
            state->config_state.report.status = TDC_CONFIG_READ_FAILED;
        }
        return event_error;
    }

    switch (loaded->report.status) {
    case TDC_CONFIG_MISSING:
        tdc_config_defaults(&config);
        break;
    case TDC_CONFIG_LOADED:
    case TDC_CONFIG_MIGRATED:
        config = loaded->config;
        error = tdc_config_validate(&config, &issue);
        break;
    case TDC_CONFIG_FUTURE_VERSION:
        error = TDC_ERR_CONFIG_FUTURE;
        break;
    case TDC_CONFIG_UNSUPPORTED_VERSION:
        error = TDC_ERR_CONFIG_MIGRATION;
        break;
    case TDC_CONFIG_READ_FAILED:
        error = TDC_ERR_IO;
        break;
    default:
        error = TDC_ERR_CONFIG_CORRUPT;
        break;
    }

    if (error != TDC_OK) {
        state->config_state.report.write_protected = true;
        if (issue.error != TDC_OK) {
            state->config_state.report.issue = issue;
            state->config_state.report.status = TDC_CONFIG_CORRUPT;
        }
        return error;
    }

    if (session_busy(state) || state->dependencies.applying) {
        return TDC_ERR_BUSY;
    }
    if (!dependencies_equal(&state->config.dependencies,
                            &config.dependencies)) {
        state->revisions.dependencies_rev =
            tdc_core_next(state->revisions.dependencies_rev);
        state->dependencies.adb_verified = false;
        state->dependencies.managed_client_verified = false;
        state->dependencies.server_verified = false;
        invalidate_capabilities(controller);
        state->session = TDC_SESSION_STOPPED;
    }

    state->config = config;
    state->revisions.config_rev = tdc_core_next(state->revisions.config_rev);
    state->config_state.last_saved_rev = state->revisions.config_rev;
    state->config_state.dirty = loaded->report.status == TDC_CONFIG_MIGRATED;
    state->config_state.save_error = TDC_OK;
    state->dependencies.draft = config.dependencies;
    state->dependencies.draft_changed = false;
    state->dependencies.error = TDC_OK;

    if (tdc_state_selected_device(state, &index) == TDC_OK) {
        restore_selection(controller, &state->devices.devices[index]);
    } else {
        composition.preview_scaler = config.video.preview_scaler;
        composition.output_scaler = config.video.output_scaler;
        publish_composition(controller, &composition);
        auto_select(controller);
    }
    return TDC_OK;
}

static TdcError start_test(TdcController *controller, TdcOutputKind output)
{
    TdcStateSnapshot *state = &controller->state;
    const TdcPwNodeReport *node;
    TdcReceiverTestResult *result;
    TdcRequest request = {0};
    TdcError error;

    if (output != TDC_OUTPUT_CAMERA && output != TDC_OUTPUT_MICROPHONE) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    if (state->receiver_test == TDC_TEST_RUNNING
        || state->dependencies.applying
        || state->session == TDC_SESSION_STOPPING) {
        return TDC_ERR_BUSY;
    }
    node = output == TDC_OUTPUT_CAMERA ? &state->camera : &state->microphone;
    if (node->registration != TDC_PW_REG_REGISTERED
        || node->node_id == TDC_NODE_ID_INVALID) {
        return TDC_ERR_INVALID_STATE;
    }

    state->revisions.test_rev = tdc_core_next(state->revisions.test_rev);
    state->test_token.test_rev = state->revisions.test_rev;
    state->test_token.tested_node_id = node->node_id;
    state->test_token.tested_session_gen = state->revisions.session_gen;
    state->tested_output = output;
    state->receiver_test = TDC_TEST_RUNNING;
    result = test_result(state, output);
    *result = (TdcReceiverTestResult){0};
    result->token = state->test_token;
    result->output = output;
    result->state = TDC_TEST_RUNNING;
    request.kind = TDC_REQ_START_RECEIVER_TEST;
    request.data.output_kind = output;
    error = tdc_core_submit(controller, TDC_OP_RECEIVER_TEST, &request);
    if (error != TDC_OK) {
        state->receiver_test = TDC_TEST_FAILED;
        result->state = TDC_TEST_FAILED;
        result->error = error;
    }
    return error;
}

static TdcError node_changed(TdcController *controller,
                             const TdcPwNodeReport *report)
{
    TdcStateSnapshot *state = &controller->state;
    TdcPwNodeReport *node = report->output == TDC_OUTPUT_CAMERA
        ? &state->camera : &state->microphone;
    TdcPwNodeReport next = *report;
    bool lost;
    bool format_changed;

    if ((unsigned)report->registration > (unsigned)TDC_PW_REG_FAILED
        || (unsigned)report->activity > (unsigned)TDC_PW_ACTIVITY_STREAMING) {
        return TDC_ERR_MALFORMED;
    }

    if (report->registration != TDC_PW_REG_REGISTERED) {
        next.node_id = TDC_NODE_ID_INVALID;
        next.activity = TDC_PW_ACTIVITY_IDLE;
        next.has_negotiated_format = false;
        next.negotiated_format_gen = TDC_GENERATION_NONE;
        next.format = (TdcNodeFormatReport){0};
    } else if (report->node_id == TDC_NODE_ID_INVALID) {
        return TDC_ERR_MALFORMED;
    } else if (!report->has_negotiated_format) {
        next.negotiated_format_gen = TDC_GENERATION_NONE;
        next.format = (TdcNodeFormatReport){0};
    } else if (report->negotiated_format_gen == TDC_GENERATION_NONE) {
        return TDC_ERR_MALFORMED;
    }

    lost = node->registration == TDC_PW_REG_REGISTERED
        && (next.registration != TDC_PW_REG_REGISTERED
            || node->node_id != next.node_id);
    format_changed = lost
        || node->has_negotiated_format != next.has_negotiated_format
        || node->negotiated_format_gen != next.negotiated_format_gen;

    if (!lost && node->has_negotiated_format
        && next.has_negotiated_format
        && next.negotiated_format_gen < node->negotiated_format_gen) {
        return TDC_ERR_STALE;
    }
    if (lost) {
        TdcReceiverTestResult *result = test_result(state, report->output);

        if (state->tested_output == report->output) {
            cancel_test(controller, true);
            state->receiver_test = TDC_TEST_NOT_REQUESTED;
            state->test_token = (TdcTestToken){0};
            state->test_token.tested_node_id = TDC_NODE_ID_INVALID;
        }
        *result = (TdcReceiverTestResult){0};
        result->output = report->output;
    }

    *node = next;
    if (report->output == TDC_OUTPUT_CAMERA && format_changed) {
        state->revisions.negotiated_format_gen =
            next.has_negotiated_format
                ? next.negotiated_format_gen : TDC_GENERATION_NONE;
        tdc_core_end(controller, TDC_OP_OUTPUT, false);
        update_media_operations(controller);
        log_event(controller, TDC_OP_PW_CAMERA, TDC_DIAG_FORMAT_CHANGED,
                  next.error, controller->now_us);
    }
    return TDC_OK;
}

static TdcError test_event(TdcController *controller, const TdcEvent *event)
{
    TdcStateSnapshot *state = &controller->state;
    TdcReceiverTestResult result = event->data.receiver_test;

    if ((unsigned)result.evidence_tier > (unsigned)TDC_EVIDENCE_EXTERNAL_APP
        || (unsigned)result.state > (unsigned)TDC_TEST_CANCELED) {
        return TDC_ERR_MALFORMED;
    }
    if (event->kind == TDC_EVENT_RECEIVER_TEST_PROGRESS) {
        if (result.state != TDC_TEST_RUNNING) {
            return TDC_ERR_INVALID_STATE;
        }
    } else {
        if (result.state != TDC_TEST_PASSED
            && result.state != TDC_TEST_FAILED
            && result.state != TDC_TEST_INCONCLUSIVE
            && result.state != TDC_TEST_CANCELED) {
            return TDC_ERR_INVALID_STATE;
        }
        tdc_core_end(controller, TDC_OP_RECEIVER_TEST, false);
    }
    state->receiver_test = result.state;
    *test_result(state, state->tested_output) = result;
    state->diagnostics.revision = tdc_core_next(state->diagnostics.revision);
    return result.error;
}

static TdcError confirm_physical(const TdcStateSnapshot *state,
                                 const TdcCameraRef *reported,
                                 bool present)
{
    const TdcCaptureProfile *requested = &state->active_plan.profile.requested;

    if (requested->kind != TDC_SOURCE_CAMERA
        || requested->source.camera.camera.kind != TDC_CAMERA_PHYSICAL) {
        return TDC_OK;
    }
    if (!tdc_core_text(reported->camera_id, sizeof reported->camera_id, true)
        || !tdc_core_text(reported->physical_id,
                          sizeof reported->physical_id, true)) {
        return TDC_ERR_PHYSICAL_CAMERA_UNCONFIRMED;
    }
    return tdc_device_profile_confirm_camera(
        &requested->source.camera.camera, reported, present);
}

static TdcError session_started(TdcController *controller,
                                const TdcSessionStarted *started)
{
    TdcStateSnapshot *state = &controller->state;
    TdcProfileState applying = state->profiles;
    TdcProfileState completed = {0};
    TdcPendingProfile newer = state->profiles.pending;
    TdcEffectiveProfile effective = started->effective;
    bool preserve_pending = newer.phase == TDC_PENDING_DEBOUNCE
        && newer.requested.draft_rev != state->active_plan.profile.draft_rev;
    TdcError error;

    if (!effective.valid || !started->video_enabled
        || started->video_epoch == TDC_GENERATION_NONE) {
        return capture_failure(controller, TDC_ERR_EXPORT_PROTOCOL, false);
    }
    if (effective.actual.kind != state->active_plan.profile.requested.kind) {
        return capture_failure(controller, TDC_ERR_INVALID_PROFILE, false);
    }
    error = confirm_physical(state, &effective.confirmed_camera,
                             effective.physical_member_confirmed);
    if (error != TDC_OK) {
        return capture_failure(controller, error, false);
    }

    /* A newer edit may already own the public debounce record. Complete
     * the frozen attempt independently, then restore that newer edit. */
    applying.pending = (TdcPendingProfile){0};
    applying.pending.phase = TDC_PENDING_APPLYING;
    applying.pending.requested = state->active_plan.profile;
    applying.pending.has_launch_plan = true;
    applying.pending.launch_plan = state->active_plan;
    effective.start_options = state->active_plan.start_options;
    error = tdc_capture_profile_complete(&applying, &effective, &completed);
    if (error != TDC_OK) {
        return capture_failure(controller, error, false);
    }
    if (preserve_pending) {
        completed.pending = newer;
    }
    state->profiles = completed;
    state->revisions.video_epoch = started->video_epoch;
    state->health.source_size = started->initial_size;
    state->health.process_alive = true;
    state->health.exporter_responsive = true;
    state->health.last_heartbeat_us = controller->now_us;
    state->health.awaiting_keyframe = true;
    state->publication.session_live = true;
    state->publication.video_eligible = false;
    state->publication.audio_enabled = started->audio_enabled
        && state->active_plan.profile.requested.audio_source
               == TDC_AUDIO_PHONE_MIC;
    state->publication.pcm_fresh = false;
    state->session = TDC_SESSION_WAITING;
    state->session_error = TDC_OK;
    state->video_content = TDC_VIDEO_CONTENT_RECONFIGURING_SLATE;
    update_mic_content(state);
    update_media_operations(controller);
    tdc_backend_set_mute(controller->backend, state->publication.muted);
    return TDC_OK;
}

static TdcError video_frame(TdcController *controller,
                            const TdcVideoFrameReport *frame)
{
    TdcStateSnapshot *state = &controller->state;
    TdcError error;

    if (frame->source_size.width == 0 || frame->source_size.height == 0) {
        return TDC_ERR_FORMAT;
    }
    if (state->health.awaiting_keyframe && !frame->keyframe) {
        return TDC_OK;
    }
    if (state->active_plan.profile.requested.kind == TDC_SOURCE_CAMERA
        && state->active_plan.profile.requested.source.camera.camera.kind
               == TDC_CAMERA_PHYSICAL
        && (frame->physical_member_confirmed
            || !state->profiles.effective.physical_member_confirmed)) {
        error = confirm_physical(state, &frame->confirmed_camera,
                                 frame->physical_member_confirmed);
        if (error != TDC_OK) {
            return capture_failure(controller, error, false);
        }
    }

    state->health.has_video_frame = true;
    state->health.awaiting_keyframe = false;
    state->health.last_video_sequence = frame->frame_sequence;
    state->health.last_video_content_us = frame->received_at_us != 0
        ? frame->received_at_us : controller->now_us;
    state->health.source_size = frame->source_size;
    state->health.camera_freshness_deadline_us =
        tdc_core_deadline(state->health.last_video_content_us,
                          TDC_CAMERA_FRESHNESS_US);
    state->health.exporter_responsive = true;
    state->health.process_alive = true;
    state->publication.video_eligible = true;
    state->video_content = TDC_VIDEO_CONTENT_LIVE_FRAME;
    state->session = TDC_SESSION_LIVE;
    state->session_error = TDC_OK;
    state->reconnect = (TdcReconnectState){0};
    state->diagnostics.measurements.video.source_size.state =
        TDC_MEASUREMENT_VALUE;
    state->diagnostics.measurements.video.source_size.value = frame->source_size;
    update_media_operations(controller);
    return TDC_OK;
}

static TdcError pcm_received(TdcController *controller,
                             const TdcPcmReport *pcm)
{
    TdcStateSnapshot *state = &controller->state;
    uint64_t received = pcm->received_at_us != 0
        ? pcm->received_at_us : controller->now_us;

    if (pcm->has_pcm && (!isfinite(pcm->pre_mute_peak_dbfs)
                         || pcm->sample_rate == 0 || pcm->channels == 0
                         || pcm->frames == 0)) {
        return TDC_ERR_FORMAT;
    }
    state->mic_meter.has_pcm = pcm->has_pcm;
    state->mic_meter.sampled_at_us = received;
    state->mic_meter.pre_mute_peak_dbfs =
        pcm->has_pcm ? pcm->pre_mute_peak_dbfs : 0.0;
    state->publication.pcm_fresh = pcm->has_pcm;
    if (pcm->has_pcm) {
        state->health.has_pcm = true;
        state->health.last_pcm_us = received;
        state->health.pcm_freshness_deadline_us =
            tdc_core_deadline(received, TDC_PCM_FRESHNESS_US);
    }
    state->diagnostics.measurements.audio.has_pcm.state =
        TDC_MEASUREMENT_VALUE;
    state->diagnostics.measurements.audio.has_pcm.value = pcm->has_pcm;
    state->diagnostics.measurements.audio.pre_mute_peak_dbfs.state =
        pcm->has_pcm ? TDC_MEASUREMENT_VALUE : TDC_MEASUREMENT_NOT_MEASURED;
    state->diagnostics.measurements.audio.pre_mute_peak_dbfs.value =
        state->mic_meter.pre_mute_peak_dbfs;
    update_mic_content(state);
    return TDC_OK;
}

static TdcError watchdog(TdcController *controller)
{
    TdcStateSnapshot *state = &controller->state;
    TdcSessionHealth *health = &state->health;
    uint64_t now = controller->now_us;
    TdcError error;

    tdc_core_end(controller, TDC_OP_WATCHDOG, false);
    if (state->reconnect.active && now >= state->reconnect.deadline_us) {
        return capture_failure(controller, TDC_ERR_TIMEOUT, false);
    }
    if (!health->has_video_frame
        && now >= health->first_frame_deadline_us) {
        return capture_failure(controller, TDC_ERR_FIRST_FRAME_TIMEOUT, true);
    }
    if (state->publication.session_live
        && now >= tdc_core_deadline(health->last_heartbeat_us,
                                    TDC_HEARTBEAT_TIMEOUT_US)
        && (!health->has_video_frame
            || now >= tdc_core_deadline(health->last_video_content_us,
                                        TDC_HEARTBEAT_TIMEOUT_US))) {
        health->exporter_responsive = false;
        return capture_failure(controller, TDC_ERR_TIMEOUT, true);
    }
    if (health->has_video_frame && state->video_source == TDC_SOURCE_CAMERA
        && now >= health->camera_freshness_deadline_us) {
        state->publication.video_eligible = false;
        state->video_content = TDC_VIDEO_CONTENT_STALE;
        state->session = TDC_SESSION_WAITING;
        clear_preview(state);
    }
    if (state->publication.audio_enabled && health->has_pcm
        && now >= health->pcm_freshness_deadline_us) {
        state->publication.pcm_fresh = false;
        state->mic_meter.has_pcm = false;
        update_mic_content(state);
    }
    update_media_operations(controller);
    error = schedule_watchdog(controller);
    if (error != TDC_OK) {
        return capture_failure(controller, error, false);
    }
    return TDC_OK;
}

static TdcError session_event(TdcController *controller,
                              const TdcEvent *event)
{
    TdcStateSnapshot *state = &controller->state;

    switch (event->kind) {
    case TDC_EVENT_SESSION_STARTING:
        state->session = TDC_SESSION_STARTING;
        state->health.process_alive = true;
        return TDC_OK;

    case TDC_EVENT_SESSION_STARTED:
        return session_started(controller, &event->data.session_started);

    case TDC_EVENT_SESSION_STOPPED:
        if (event->token.kind == TDC_OP_SESSION) {
            return capture_failure(controller, TDC_ERR_DEVICE_DISCONNECTED,
                                   true);
        }
        tdc_core_end(controller, TDC_OP_TEARDOWN, false);
        if (state->explicit_start_active
            && state->session == TDC_SESSION_RECONFIGURING) {
            return launch_capture(controller);
        }
        state->session = TDC_SESSION_STOPPED;
        state->session_error = TDC_OK;
        state->has_active_plan = false;
        state->active_plan = (TdcLaunchPlan){0};
        state->profiles.pending = (TdcPendingProfile){0};
        return TDC_OK;

    case TDC_EVENT_SESSION_FAILED:
        return capture_failure(controller,
                               event->error == TDC_OK
                                   ? TDC_ERR_LAUNCH_FAILED : event->error,
                               event->token.kind == TDC_OP_SESSION);

    case TDC_EVENT_SESSION_HEARTBEAT:
        state->health.last_heartbeat_us =
            event->data.heartbeat.received_at_us != 0
                ? event->data.heartbeat.received_at_us : controller->now_us;
        state->health.exporter_responsive = true;
        state->health.process_alive = true;
        return TDC_OK;

    case TDC_EVENT_VIDEO_EPOCH_CHANGED:
        state->revisions.video_epoch = event->data.video_epoch.video_epoch;
        state->health.source_size = event->data.video_epoch.source_size;
        state->health.has_video_frame = false;
        state->health.last_video_sequence = 0;
        state->health.awaiting_keyframe =
            event->data.video_epoch.awaiting_keyframe;
        state->health.first_frame_deadline_us =
            tdc_core_deadline(controller->now_us, TDC_FIRST_FRAME_TIMEOUT_US);
        state->publication.video_eligible = false;
        state->video_content = TDC_VIDEO_CONTENT_RECONFIGURING_SLATE;
        state->session = TDC_SESSION_WAITING;
        clear_preview(state);
        update_media_operations(controller);
        return TDC_OK;

    case TDC_EVENT_VIDEO_FRAME_READY:
        return video_frame(controller, &event->data.video_frame);

    case TDC_EVENT_VIDEO_RESYNC_REQUIRED:
        state->health.awaiting_keyframe = true;
        state->health.has_video_frame = false;
        state->health.first_frame_deadline_us =
            tdc_core_deadline(controller->now_us, TDC_FIRST_FRAME_TIMEOUT_US);
        state->publication.video_eligible = false;
        state->video_content = TDC_VIDEO_CONTENT_STALE;
        state->session = TDC_SESSION_WAITING;
        clear_preview(state);
        update_media_operations(controller);
        log_event(controller, TDC_OP_SESSION, TDC_DIAG_KEYFRAME_RESYNC,
                  TDC_OK, controller->now_us);
        return TDC_OK;

    case TDC_EVENT_PCM_RECEIVED:
        return pcm_received(controller, &event->data.pcm);

    case TDC_EVENT_PCM_DISABLED:
        state->publication.audio_enabled = false;
        state->publication.pcm_fresh = false;
        state->health.has_pcm = false;
        state->mic_meter = (TdcMicMeter){0};
        update_mic_content(state);
        return TDC_OK;

    case TDC_EVENT_RESTART_DUE:
        return restart_due(controller);
    case TDC_EVENT_RECONNECT_DUE:
        return reconnect_due(controller);
    case TDC_EVENT_WATCHDOG:
        return watchdog(controller);
    default:
        return TDC_ERR_INVALID_ARGUMENT;
    }
}

static TdcError retry_output(TdcController *controller, TdcOutputKind output)
{
    TdcRequest request = {0};
    TdcOperationKind operation;
    TdcError error;

    switch (output) {
    case TDC_OUTPUT_CAMERA:
        operation = TDC_OP_PW_CAMERA;
        break;
    case TDC_OUTPUT_MICROPHONE:
        operation = TDC_OP_PW_MIC;
        break;
    case TDC_OUTPUT_V4L2:
        operation = TDC_OP_V4L2;
        break;
    default:
        return TDC_ERR_INVALID_ARGUMENT;
    }
    request.kind = TDC_REQ_RETRY_OUTPUT;
    request.data.output_kind = output;
    tdc_core_end(controller, operation, false);
    error = tdc_core_submit(controller, operation, &request);
    if (error != TDC_OK) {
        subscribe(controller, operation);
    }
    return error;
}

static void diagnostic_subscription(TdcController *controller)
{
    controller->diagnostic_request = TDC_REQ_NONE;
    if (!controller->state.shutting_down) {
        subscribe(controller, TDC_OP_DIAGNOSTICS);
    }
}

static TdcError diagnostic_command(TdcController *controller,
                                   const TdcCommand *command)
{
    TdcStateSnapshot *state = &controller->state;
    TdcRequest request = {0};
    TdcError error;

    if (controller->diagnostic_request != TDC_REQ_NONE) {
        return TDC_ERR_BUSY;
    }

    if (command->kind == TDC_CMD_SET_TIMING_TRACE) {
        const TdcTimingTraceIntent *intent = &command->data.timing_trace;

        if (!tdc_core_text(intent->path, sizeof intent->path,
                           !intent->enabled)) {
            return TDC_ERR_INVALID_ARGUMENT;
        }
        request.kind = TDC_REQ_SET_TIMING_TRACE;
        request.data.timing_trace = *intent;
    } else {
        const TdcExportIntent *intent = &command->data.export_diagnostics;
        TdcRedactedDiagnostics redacted = {0};
        char *encoded;
        size_t length = 0;

        if (!tdc_core_text(intent->path, sizeof intent->path, false)) {
            return TDC_ERR_INVALID_ARGUMENT;
        }

        error = tdc_redaction_build(&state->diagnostics, &redacted);
        if (error != TDC_OK) {
            return error;
        }
        encoded = calloc(TDC_DIAGNOSTIC_EXPORT_MAX, sizeof *encoded);
        if (encoded == NULL) {
            return TDC_ERR_NO_MEMORY;
        }
        error = tdc_redaction_encode(&redacted, encoded,
                                     TDC_DIAGNOSTIC_EXPORT_MAX, &length);
        free(encoded);
        if (error != TDC_OK) {
            return error;
        }
        request.kind = TDC_REQ_EXPORT_DIAGNOSTICS;
        request.data.export_diagnostics = *intent;
    }

    tdc_core_end(controller, TDC_OP_DIAGNOSTICS, false);
    controller->diagnostic_request = request.kind;
    error = tdc_core_submit(controller, TDC_OP_DIAGNOSTICS, &request);
    if (error != TDC_OK) {
        diagnostic_subscription(controller);
    }
    return error;
}

static TdcError operation_failed(TdcController *controller,
                                 TdcOperationKind operation,
                                 TdcError error,
                                 bool canceled)
{
    TdcStateSnapshot *state = &controller->state;

    if (error == TDC_OK) {
        error = canceled ? TDC_ERR_CANCELED : TDC_ERR_INTERNAL;
    }
    tdc_core_end(controller, operation, false);
    log_event(controller, operation,
              canceled ? TDC_DIAG_OPERATION_CANCELED
                       : TDC_DIAG_OPERATION_FAILED,
              error, controller->now_us);

    switch (operation) {
    case TDC_OP_PAIR:
    case TDC_OP_CONNECT:
        tdc_pair_finish(controller,
                        canceled ? TDC_PAIR_CANCELED
                        : (error == TDC_ERR_TIMEOUT
                           || error == TDC_ERR_ENDPOINT_EXPIRED)
                            ? TDC_PAIR_EXPIRED : TDC_PAIR_FAILED,
                        error, false);
        break;

    case TDC_OP_ADB_CHECK:
        state->adb.state = canceled ? TDC_ADB_GUARD_UNCHECKED
                                    : TDC_ADB_GUARD_FAILED;
        state->adb.error = error;
        state->dependencies.adb_verified = false;
        break;

    case TDC_OP_PROBE:
        state->has_capabilities = false;
        state->profiles.has_validated = false;
        if (state->explicit_start_active) {
            if (state->reconnect.active && !canceled) {
                return retry_reconnect(controller, error);
            }
            return capture_failure(controller, error, !canceled);
        }
        state->session = canceled ? TDC_SESSION_STOPPED : TDC_SESSION_FAILED;
        state->session_error = error;
        break;

    case TDC_OP_SESSION:
    case TDC_OP_WATCHDOG:
    case TDC_OP_RECONNECT:
        return capture_failure(controller, error,
                               !canceled && operation == TDC_OP_SESSION);

    case TDC_OP_TEARDOWN:
        if (state->explicit_start_active) {
            return capture_failure(controller, error, false);
        }
        state->session = TDC_SESSION_STOPPED;
        state->session_error = error;
        break;

    case TDC_OP_RESTART_TIMER:
        state->profiles.pending = (TdcPendingProfile){0};
        break;

    case TDC_OP_RECEIVER_TEST: {
        TdcReceiverTestResult *result =
            test_result(state, state->tested_output);

        state->receiver_test = canceled ? TDC_TEST_CANCELED : TDC_TEST_FAILED;
        result->state = state->receiver_test;
        result->error = error;
        break;
    }

    case TDC_OP_CONFIG_LOAD:
        if (!canceled) {
            state->config_state.report.status = TDC_CONFIG_READ_FAILED;
            state->config_state.report.write_protected = true;
            state->config_state.report.issue.error = error;
        }
        break;

    case TDC_OP_CONFIG_SAVE:
        state->config_state.save_in_progress = false;
        state->config_state.save_error = error;
        break;

    case TDC_OP_APPLY_DEPENDENCIES:
        state->dependencies.applying = false;
        state->dependencies.error = error;
        break;

    case TDC_OP_PW_CAMERA:
    case TDC_OP_PW_MIC: {
        TdcPwNodeReport report = {0};

        report.output = operation == TDC_OP_PW_CAMERA
            ? TDC_OUTPUT_CAMERA : TDC_OUTPUT_MICROPHONE;
        report.registration = TDC_PW_REG_FAILED;
        report.node_id = TDC_NODE_ID_INVALID;
        report.error = error;
        (void)node_changed(controller, &report);
        subscribe(controller, operation);
        break;
    }

    case TDC_OP_V4L2:
        state->v4l2 = (TdcV4l2Report){0};
        state->v4l2.state = TDC_V4L2_FAILED;
        state->v4l2.error = error;
        subscribe(controller, operation);
        break;

    case TDC_OP_PREVIEW:
        clear_preview(state);
        update_media_operations(controller);
        break;

    case TDC_OP_OUTPUT:
        update_media_operations(controller);
        break;

    case TDC_OP_DIAGNOSTICS:
        diagnostic_subscription(controller);
        break;

    default:
        break;
    }
    return error;
}

static TdcError cancel_operation(TdcController *controller,
                                 TdcOperationToken token)
{
    TdcStateSnapshot *state = &controller->state;

    if (!tdc_state_accepts_operation(state, token)) {
        return TDC_ERR_STALE;
    }
    if (!state->operations[token.kind].cancelable) {
        return TDC_ERR_INVALID_STATE;
    }

    switch (token.kind) {
    case TDC_OP_SESSION:
    case TDC_OP_RECONNECT:
        return stop_capture(controller);

    case TDC_OP_PROBE:
        if (state->explicit_start_active) {
            return stop_capture(controller);
        }
        break;

    case TDC_OP_PAIR:
    case TDC_OP_CONNECT:
        tdc_pair_finish(controller, TDC_PAIR_CANCELED,
                        TDC_ERR_CANCELED, true);
        return TDC_OK;

    case TDC_OP_RECEIVER_TEST:
        cancel_test(controller, true);
        return TDC_OK;

    default:
        break;
    }
    tdc_core_end(controller, token.kind, true);
    (void)operation_failed(controller, token.kind, TDC_ERR_CANCELED, true);
    return TDC_OK;
}

static void shutdown_controller(TdcController *controller)
{
    TdcStateSnapshot *state = &controller->state;
    TdcBackend *backend = controller->backend;
    unsigned i;

    if (controller->shutdown_sent) {
        return;
    }
    controller->shutdown_sent = true;
    state->shutting_down = true;
    state->explicit_start_active = false;
    state->session = TDC_SESSION_STOPPED;
    state->reconnect = (TdcReconnectState){0};
    state->profiles.pending = (TdcPendingProfile){0};
    invalidate_session(controller, TDC_VIDEO_CONTENT_STOPPED_SLATE);
    state->has_active_plan = false;
    state->active_plan = (TdcLaunchPlan){0};
    state->preview.consumer_active = false;
    if (tdc_pair_busy(state)) {
        tdc_pair_finish(controller, TDC_PAIR_CANCELED,
                        TDC_ERR_CANCELED, true);
    }

    for (i = 1; i < (unsigned)TDC_OP_COUNT; ++i) {
        TdcOperationKind kind = (TdcOperationKind)i;
        bool cancel = state->operations[i].cancelable
            || kind == TDC_OP_TEARDOWN
            || kind == TDC_OP_CONFIG_SAVE;

        tdc_core_end(controller, kind, cancel);
    }
    state->dependencies.applying = false;
    state->config_state.save_in_progress = false;
    if (backend != NULL && backend->vtbl != NULL) {
        if (backend->vtbl->set_event_sink != NULL) {
            backend->vtbl->set_event_sink(backend, NULL, NULL);
        }
        if (backend->vtbl->shutdown != NULL) {
            backend->vtbl->shutdown(backend);
        }
    }
}

static TdcError dispatch_command(TdcController *controller,
                                 const TdcCommand *command,
                                 TdcPairingSecret **secret)
{
    TdcStateSnapshot *state = &controller->state;
    TdcRequest request = {0};
    TdcError error;

    switch (command->kind) {
    case TDC_CMD_REFRESH_DEVICES:
        if (state->dependencies.applying) {
            return TDC_ERR_BUSY;
        }
        request.kind = TDC_REQ_REFRESH_DEVICES;
        return tdc_core_submit(controller, TDC_OP_TRACK_DEVICES, &request);

    case TDC_CMD_REFRESH_DISCOVERY:
        if (state->dependencies.applying) {
            return TDC_ERR_BUSY;
        }
        request.kind = TDC_REQ_REFRESH_DISCOVERY;
        return tdc_core_submit(controller, TDC_OP_DISCOVERY, &request);

    case TDC_CMD_CHECK_ADB:
        if (state->dependencies.applying) {
            return TDC_ERR_BUSY;
        }
        state->adb.state = TDC_ADB_GUARD_CHECKING;
        state->adb.error = TDC_OK;
        request.kind = TDC_REQ_CHECK_ADB;
        error = tdc_core_submit(controller, TDC_OP_ADB_CHECK, &request);
        if (error != TDC_OK) {
            state->adb.state = TDC_ADB_GUARD_FAILED;
            state->adb.error = error;
        }
        return error;

    case TDC_CMD_PROBE_DEVICE:
        if (session_busy(state)) {
            return TDC_ERR_BUSY;
        }
        return start_probe(controller, command->data.probe);

    case TDC_CMD_PATCH_SETTING:
        return patch_setting(controller, &command->data.patch);

    case TDC_CMD_START_CAPTURE:
        return start_capture(controller);

    case TDC_CMD_STOP_CAPTURE:
        return stop_capture(controller);

    case TDC_CMD_CANCEL_OPERATION:
        return cancel_operation(controller, command->data.cancel);

    case TDC_CMD_CONNECT:
    case TDC_CMD_DISCONNECT:
    case TDC_CMD_PAIR_AND_CONNECT:
    case TDC_CMD_CHOOSE_CONNECT_ENDPOINT:
    case TDC_CMD_CANCEL_PAIRING:
        return tdc_pair_dispatch(controller, command, secret);

    case TDC_CMD_RESET_VIEW: {
        TdcComposition composition = {0};

        tdc_composition_reset_view(&state->composition, &composition);
        error = tdc_composition_validate(&composition);
        if (error == TDC_OK) {
            publish_composition(controller, &composition);
        }
        return error;
    }

    case TDC_CMD_SET_PREVIEW_VISIBILITY: {
        const TdcPreviewVisibility *visibility =
            &command->data.preview_visibility;
        const TdcPreviewVisibility *old = &state->preview.visibility;

        if (visibility->window_visible != old->window_visible
            || visibility->capture_page_visible != old->capture_page_visible
            || visibility->minimized != old->minimized
            || visibility->canvas_size.width != old->canvas_size.width
            || visibility->canvas_size.height != old->canvas_size.height) {
            state->preview.visibility = *visibility;
            publish_visibility(controller);
        }
        return TDC_OK;
    }

    case TDC_CMD_APPLY_DEPENDENCIES:
        return apply_dependencies(controller);

    case TDC_CMD_DISCARD_DEPENDENCY_EDITS:
        if (state->dependencies.applying) {
            return TDC_ERR_BUSY;
        }
        state->dependencies.draft = state->config.dependencies;
        state->dependencies.draft_changed = false;
        state->dependencies.error = TDC_OK;
        return TDC_OK;

    case TDC_CMD_START_RECEIVER_TEST:
        return start_test(controller, command->data.receiver_test.output);

    case TDC_CMD_CANCEL_RECEIVER_TEST:
        if (!tdc_test_token_equal(state->test_token,
                                  command->data.cancel_test)) {
            return TDC_ERR_STALE;
        }
        if (state->receiver_test != TDC_TEST_RUNNING) {
            return TDC_ERR_INVALID_STATE;
        }
        cancel_test(controller, true);
        return TDC_OK;

    case TDC_CMD_SET_TIMING_TRACE:
    case TDC_CMD_EXPORT_DIAGNOSTICS:
        return diagnostic_command(controller, command);

    case TDC_CMD_CLEAR_DIAGNOSTIC_LOG: {
        TdcDiagnostics defaults = {0};

        tdc_diagnostics_defaults(&defaults);
        state->diagnostics.log = defaults.log;
        state->diagnostics.revision =
            tdc_core_next(state->diagnostics.revision);
        return TDC_OK;
    }

    case TDC_CMD_RETRY_OUTPUT:
        return retry_output(controller, command->data.retry_output);

    case TDC_CMD_RELOAD_CONFIG:
        if (session_busy(state) || state->dependencies.applying
            || state->config_state.save_in_progress || tdc_pair_busy(state)
            || state->operations[TDC_OP_PROBE].active) {
            return TDC_ERR_BUSY;
        }
        request.kind = TDC_REQ_LOAD_CONFIG;
        return tdc_core_submit(controller, TDC_OP_CONFIG_LOAD, &request);

    case TDC_CMD_SAVE_CONFIG:
        return save_config(controller);

    case TDC_CMD_SHUTDOWN:
        shutdown_controller(controller);
        return TDC_OK;

    default:
        return TDC_ERR_INVALID_ARGUMENT;
    }
}

TdcError tdc_controller_dispatch(TdcController *controller,
                                 const TdcCommand *command)
{
    TdcPairingSecret *owned = NULL;
    TdcError error;

    if (command == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    /* Consume the caller's slot before every controller-state check. */
    if (command->kind == TDC_CMD_PAIR_AND_CONNECT
        && command->data.pair.secret != NULL) {
        owned = tdc_pairing_secret_take(command->data.pair.secret);
    }

    if (controller == NULL) {
        error = TDC_ERR_INVALID_ARGUMENT;
    } else if (controller->state.shutting_down) {
        error = command->kind == TDC_CMD_SHUTDOWN
            ? TDC_OK : TDC_ERR_INVALID_STATE;
    } else {
        if (command->issued_at_us > controller->now_us) {
            controller->now_us = command->issued_at_us;
        }
        if (tdc_pair_busy(&controller->state)
            && controller->state.pairing.expires_at_us != 0
            && controller->now_us
                   >= controller->state.pairing.expires_at_us) {
            tdc_pair_finish(controller, TDC_PAIR_EXPIRED,
                            TDC_ERR_TIMEOUT, true);
        }

        error = dispatch_command(controller, command, &owned);
        controller->state.last_error = error;
        changed(controller);
    }

    /* If submit did not move the credential, this stack frame still owns it. */
    if (owned != NULL) {
        tdc_pairing_secret_scrub(owned);
    }
    return error;
}

static TdcError receive_diagnostic(TdcController *controller,
                                   const TdcEvent *event)
{
    TdcDiagnostics *diagnostics = &controller->state.diagnostics;
    TdcError error = TDC_OK;

    switch (event->kind) {
    case TDC_EVENT_DIAGNOSTIC_MEASUREMENTS:
        error = tdc_diagnostics_measurements_validate(&event->data.measurements);
        if (error == TDC_OK) {
            diagnostics->measurements = event->data.measurements;
            diagnostics->sampled_at_us = event->observed_at_us;
            if (!controller->state.preview.consumer_active) {
                diagnostics->measurements.paths.preview =
                    TDC_DIAG_PREVIEW_SUSPENDED;
            }
        }
        break;

    case TDC_EVENT_DIAGNOSTIC_ENTRY:
        error = tdc_diagnostics_append(&diagnostics->log,
                                       &event->data.diagnostic_entry);
        break;

    case TDC_EVENT_TIMING_TRACE_CHANGED:
        diagnostics->timing_trace_enabled = event->data.timing_trace.enabled;
        diagnostics->timing_trace_rows = event->data.timing_trace.rows;
        if (controller->diagnostic_request == TDC_REQ_SET_TIMING_TRACE) {
            tdc_core_end(controller, TDC_OP_DIAGNOSTICS, false);
            diagnostic_subscription(controller);
        }
        break;

    case TDC_EVENT_DIAGNOSTICS_EXPORTED:
        tdc_core_end(controller, TDC_OP_DIAGNOSTICS, false);
        diagnostic_subscription(controller);
        break;

    default:
        return TDC_ERR_INVALID_ARGUMENT;
    }
    if (error == TDC_OK) {
        diagnostics->revision = tdc_core_next(diagnostics->revision);
    }
    return error;
}

static TdcError receive_event(TdcController *controller,
                              const TdcEvent *event)
{
    TdcStateSnapshot *state = &controller->state;
    TdcOperationKind operation = event->token.kind;

    if (event->kind == TDC_EVENT_OPERATION_FAILED
        || event->kind == TDC_EVENT_OPERATION_CANCELED) {
        return operation_failed(controller, operation, event->error,
                                event->kind == TDC_EVENT_OPERATION_CANCELED);
    }

    if (event->error != TDC_OK
        && event->kind != TDC_EVENT_CONFIG_LOADED
        && event->kind != TDC_EVENT_ADB_CHECKED
        && event->kind != TDC_EVENT_PAIR_PROGRESS
        && event->kind != TDC_EVENT_PAIR_COMPLETED
        && event->kind != TDC_EVENT_CONNECT_COMPLETED
        && event->kind != TDC_EVENT_DISCONNECT_COMPLETED
        && event->kind != TDC_EVENT_PW_NODE_CHANGED
        && event->kind != TDC_EVENT_V4L2_CHANGED
        && event->kind != TDC_EVENT_SESSION_FAILED) {
        return operation_failed(controller, operation, event->error,
                                event->error == TDC_ERR_CANCELED);
    }

    switch (event->kind) {
    case TDC_EVENT_ADB_CHECKED:
        tdc_core_end(controller, TDC_OP_ADB_CHECK, false);
        state->adb = event->data.adb;
        if (event->error != TDC_OK) {
            state->adb.error = event->error;
            if (state->adb.state == TDC_ADB_GUARD_UNCHECKED
                || state->adb.state == TDC_ADB_GUARD_CHECKING) {
                state->adb.state = TDC_ADB_GUARD_FAILED;
            }
        }
        state->dependencies.adb_verified =
            state->adb.error == TDC_OK
            && (state->adb.state == TDC_ADB_GUARD_COMPATIBLE
                || state->adb.state == TDC_ADB_GUARD_NO_SERVER);
        return state->adb.error;

    case TDC_EVENT_DEVICE_INVENTORY:
        return inventory_arrived(controller, &event->data.inventory);

    case TDC_EVENT_DISCOVERY_BATCH:
    case TDC_EVENT_DISCOVERY_EXPIRED:
        return discovery_arrived(controller, event);

    case TDC_EVENT_PROBE_COMPLETED:
        return probe_completed(controller, &event->data.capabilities);

    case TDC_EVENT_PAIR_PROGRESS:
    case TDC_EVENT_PAIR_COMPLETED:
    case TDC_EVENT_CONNECT_COMPLETED:
    case TDC_EVENT_DISCONNECT_COMPLETED:
        return tdc_pair_receive(controller, event);

    case TDC_EVENT_SESSION_STARTING:
    case TDC_EVENT_SESSION_STARTED:
    case TDC_EVENT_SESSION_STOPPED:
    case TDC_EVENT_SESSION_FAILED:
    case TDC_EVENT_SESSION_HEARTBEAT:
    case TDC_EVENT_VIDEO_EPOCH_CHANGED:
    case TDC_EVENT_VIDEO_FRAME_READY:
    case TDC_EVENT_VIDEO_RESYNC_REQUIRED:
    case TDC_EVENT_PCM_RECEIVED:
    case TDC_EVENT_PCM_DISABLED:
    case TDC_EVENT_RESTART_DUE:
    case TDC_EVENT_RECONNECT_DUE:
    case TDC_EVENT_WATCHDOG:
        return session_event(controller, event);

    case TDC_EVENT_PREVIEW_PRESENTED:
        if ((unsigned)event->data.preview.path
            > (unsigned)TDC_DIAG_PREVIEW_MEMORY) {
            return TDC_ERR_MALFORMED;
        }
        state->preview.has_presented_frame = true;
        state->preview.black_placeholder = false;
        state->preview.last_presented = event->token.deps.preview;
        state->preview.last_presented_at_us =
            event->data.preview.presented_at_us;
        state->diagnostics.measurements.paths.preview =
            event->data.preview.path;
        return TDC_OK;

    case TDC_EVENT_OUTPUT_PUBLISHED: {
        const TdcOutputPublication *publication = &event->data.publication;
        TdcVideoMeasurements *video = &state->diagnostics.measurements.video;
        TdcMetricU64 *counter = NULL;

        if (publication->output != TDC_OUTPUT_MICROPHONE) {
            if (publication->slate) {
                counter = &video->slate_frames;
            } else if (publication->repeated) {
                counter = &video->repeated_frames;
            }
        }
        if (counter != NULL) {
            if (counter->state != TDC_MEASUREMENT_VALUE) {
                counter->state = TDC_MEASUREMENT_VALUE;
                counter->value = 0;
            }
            if (counter->value != UINT64_MAX) {
                ++counter->value;
            }
        }
        return TDC_OK;
    }

    case TDC_EVENT_PW_NODE_CHANGED:
        return node_changed(controller, &event->data.pw_node);

    case TDC_EVENT_V4L2_CHANGED:
        if ((unsigned)event->data.v4l2.state > (unsigned)TDC_V4L2_FAILED) {
            return TDC_ERR_MALFORMED;
        }
        state->v4l2 = event->data.v4l2;
        return TDC_OK;

    case TDC_EVENT_RECEIVER_TEST_PROGRESS:
    case TDC_EVENT_RECEIVER_TEST_COMPLETED:
        return test_event(controller, event);

    case TDC_EVENT_CONFIG_LOADED:
        return config_loaded(controller, &event->data.config_loaded,
                             event->error);

    case TDC_EVENT_CONFIG_SAVED:
        tdc_core_end(controller, TDC_OP_CONFIG_SAVE, false);
        state->config_state.save_in_progress = false;
        state->config_state.save_error = TDC_OK;
        state->config_state.last_saved_rev = event->data.config_saved.saved_rev;
        state->config_state.dirty =
            state->revisions.config_rev != event->data.config_saved.saved_rev;
        state->config_state.migration_backup_complete =
            state->config_state.migration_backup_complete
            || event->data.config_saved.migration_backup_complete;
        return TDC_OK;

    case TDC_EVENT_DEPENDENCIES_APPLIED:
        return dependencies_applied(controller, &event->data.dependencies);

    case TDC_EVENT_DIAGNOSTIC_MEASUREMENTS:
    case TDC_EVENT_DIAGNOSTIC_ENTRY:
    case TDC_EVENT_TIMING_TRACE_CHANGED:
    case TDC_EVENT_DIAGNOSTICS_EXPORTED:
        return receive_diagnostic(controller, event);

    default:
        return TDC_ERR_INVALID_ARGUMENT;
    }
}

TdcError tdc_controller_receive(TdcController *controller,
                                const TdcEvent *event)
{
    TdcStateSnapshot *state;
    TdcOperationKind operation;
    TdcError error;

    if (controller == NULL || event == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    state = &controller->state;
    operation = event->token.kind;
    if (!tdc_state_accepts_event(state, event)
        || (event->kind == TDC_EVENT_DIAGNOSTICS_EXPORTED
            && controller->diagnostic_request != TDC_REQ_EXPORT_DIAGNOSTICS)
        || (event->kind == TDC_EVENT_TIMING_TRACE_CHANGED
            && controller->diagnostic_request == TDC_REQ_EXPORT_DIAGNOSTICS)) {
        log_event(controller, operation, TDC_DIAG_STALE_COMPLETION,
                  TDC_ERR_STALE, event->observed_at_us);
        return TDC_ERR_STALE;
    }

    state->operations[operation].last_sequence = event->sequence;
    if (event->observed_at_us > controller->now_us) {
        controller->now_us = event->observed_at_us;
    }

    if (tdc_pair_busy(state) && state->pairing.expires_at_us != 0
        && controller->now_us >= state->pairing.expires_at_us
        && operation != TDC_OP_PAIR && operation != TDC_OP_CONNECT) {
        tdc_pair_finish(controller, TDC_PAIR_EXPIRED, TDC_ERR_TIMEOUT, true);
    }

    error = receive_event(controller, event);
    if (error == TDC_ERR_STALE) {
        log_event(controller, operation, TDC_DIAG_STALE_COMPLETION,
                  TDC_ERR_STALE, event->observed_at_us);
    } else if (error != TDC_OK) {
        state->last_error = error;
    } else if (!state->operations[operation].active
               && event->kind != TDC_EVENT_OPERATION_CANCELED
               && event->kind != TDC_EVENT_OPERATION_FAILED) {
        log_event(controller, operation, TDC_DIAG_OPERATION_COMPLETED,
                  TDC_OK, controller->now_us);
    }
    changed(controller);
    return error;
}

static void controller_receive_trampoline(const TdcEvent *event,
                                          void *user_data)
{
    TdcController *controller = user_data;

    (void)tdc_controller_receive(controller, event);
}

TdcController *tdc_controller_create(struct TdcBackend *backend)
{
    TdcController *controller = calloc(1u, sizeof *controller);
    TdcStateSnapshot *state;

    if (controller == NULL) {
        return NULL;
    }

    controller->backend = backend;
    state = &controller->state;
    tdc_config_defaults(&state->config);
    tdc_composition_defaults(&state->composition);
    tdc_diagnostics_defaults(&state->diagnostics);
    tdc_capture_profile_defaults(TDC_SOURCE_CAMERA,
                                 &state->profiles.draft.value);

    state->revisions.state_rev = UINT64_C(1);
    state->revisions.draft_rev = UINT64_C(1);
    state->revisions.config_rev = UINT64_C(1);
    state->revisions.dependencies_rev = UINT64_C(1);
    state->revisions.composition_rev = UINT64_C(1);
    state->revisions.preview_vis_gen = UINT64_C(1);
    state->profiles.draft.draft_rev = state->revisions.draft_rev;
    state->composition.composition_rev = state->revisions.composition_rev;
    state->composition.preview_scaler = state->config.video.preview_scaler;
    state->composition.output_scaler = state->config.video.output_scaler;
    state->dependencies.draft = state->config.dependencies;

    state->session = TDC_SESSION_STOPPED;
    state->video_source = TDC_SOURCE_CAMERA;
    state->video_content = TDC_VIDEO_CONTENT_STOPPED_SLATE;
    state->mic_content = TDC_MIC_CONTENT_OFF;
    state->publication.muted = false;
    state->pairing.stage = TDC_PAIR_IDLE;
    state->preview.visibility.window_visible = true;
    state->preview.visibility.capture_page_visible = true;
    state->preview.consumer_active = true;
    state->preview.black_placeholder = true;
    state->camera.output = TDC_OUTPUT_CAMERA;
    state->camera.node_id = TDC_NODE_ID_INVALID;
    state->microphone.output = TDC_OUTPUT_MICROPHONE;
    state->microphone.node_id = TDC_NODE_ID_INVALID;
    state->test_token.tested_node_id = TDC_NODE_ID_INVALID;
    state->receiver_test = TDC_TEST_NOT_REQUESTED;
    state->config_state.report.status = TDC_CONFIG_NOT_LOADED;

    /* Node and diagnostic subscriptions outlive individual captures. */
    subscribe(controller, TDC_OP_PW_CAMERA);
    subscribe(controller, TDC_OP_PW_MIC);
    subscribe(controller, TDC_OP_V4L2);
    diagnostic_subscription(controller);
    update_media_operations(controller);

    if (backend != NULL && backend->vtbl != NULL
        && backend->vtbl->set_event_sink != NULL) {
        backend->vtbl->set_event_sink(backend,
                                      controller_receive_trampoline,
                                      controller);
    }
    return controller;
}

void tdc_controller_destroy(TdcController *controller)
{
    if (controller == NULL) {
        return;
    }
    shutdown_controller(controller);
    free(controller);
}

const TdcStateSnapshot *tdc_controller_snapshot(
    const TdcController *controller)
{
    return controller == NULL ? NULL : &controller->state;
}

static TdcAdbStatus adb_status(const TdcStateSnapshot *state)
{
    size_t index;
    size_t i;

    switch (state->adb.state) {
    case TDC_ADB_GUARD_CHECKING:
        return TDC_ADB_STATUS_CHECKING;
    case TDC_ADB_GUARD_CONFLICT:
        return TDC_ADB_STATUS_CONFLICT;
    case TDC_ADB_GUARD_MISSING:
        return TDC_ADB_STATUS_UNAVAILABLE;
    case TDC_ADB_GUARD_FAILED:
        return TDC_ADB_STATUS_FAILED;
    default:
        break;
    }

    if (tdc_state_selected_device(state, &index) == TDC_OK) {
        switch (state->devices.devices[index].state) {
        case TDC_DEV_AUTHORIZED:
            return TDC_ADB_STATUS_CONNECTED;
        case TDC_DEV_UNAUTHORIZED:
            return TDC_ADB_STATUS_UNAUTHORIZED;
        case TDC_DEV_NO_PERMISSIONS:
            return TDC_ADB_STATUS_NO_PERMISSIONS;
        default:
            return TDC_ADB_STATUS_OFFLINE;
        }
    }
    if (state->devices.count != 0
        && state->devices.count <= TDC_MAX_DEVICES) {
        for (i = 0; i < state->devices.count; ++i) {
            if (state->devices.devices[i].state == TDC_DEV_AUTHORIZED) {
                return TDC_ADB_STATUS_READY;
            }
        }
        switch (state->devices.devices[0].state) {
        case TDC_DEV_UNAUTHORIZED:
            return TDC_ADB_STATUS_UNAUTHORIZED;
        case TDC_DEV_NO_PERMISSIONS:
            return TDC_ADB_STATUS_NO_PERMISSIONS;
        default:
            return TDC_ADB_STATUS_OFFLINE;
        }
    }
    if (state->revisions.inventory_rev != TDC_REVISION_NONE) {
        return TDC_ADB_STATUS_NO_DEVICE;
    }
    if (state->adb.state == TDC_ADB_GUARD_COMPATIBLE
        || state->adb.state == TDC_ADB_GUARD_NO_SERVER) {
        return TDC_ADB_STATUS_READY;
    }
    return TDC_ADB_STATUS_UNKNOWN;
}

static TdcStatusTone adb_tone(TdcAdbStatus status)
{
    switch (status) {
    case TDC_ADB_STATUS_CONNECTED:
    case TDC_ADB_STATUS_READY:
        return TDC_TONE_SUCCESS;
    case TDC_ADB_STATUS_CHECKING:
        return TDC_TONE_INFO;
    case TDC_ADB_STATUS_UNAUTHORIZED:
    case TDC_ADB_STATUS_OFFLINE:
    case TDC_ADB_STATUS_NO_PERMISSIONS:
        return TDC_TONE_WARNING;
    case TDC_ADB_STATUS_CONFLICT:
    case TDC_ADB_STATUS_UNAVAILABLE:
    case TDC_ADB_STATUS_FAILED:
        return TDC_TONE_ERROR;
    default:
        return TDC_TONE_NEUTRAL;
    }
}

static TdcCaptureStatus capture_status(TdcSessionState session)
{
    switch (session) {
    case TDC_SESSION_PROBING:
        return TDC_CAPTURE_STATUS_PROBING;
    case TDC_SESSION_READY:
        return TDC_CAPTURE_STATUS_READY;
    case TDC_SESSION_STARTING:
        return TDC_CAPTURE_STATUS_STARTING;
    case TDC_SESSION_LIVE:
        return TDC_CAPTURE_STATUS_LIVE;
    case TDC_SESSION_WAITING:
        return TDC_CAPTURE_STATUS_WAITING;
    case TDC_SESSION_RECONFIGURING:
        return TDC_CAPTURE_STATUS_RECONFIGURING;
    case TDC_SESSION_RECONNECTING:
        return TDC_CAPTURE_STATUS_RECONNECTING;
    case TDC_SESSION_STOPPING:
        return TDC_CAPTURE_STATUS_STOPPING;
    case TDC_SESSION_FAILED:
        return TDC_CAPTURE_STATUS_FAILED;
    default:
        return TDC_CAPTURE_STATUS_STOPPED;
    }
}

static TdcStatusTone capture_tone(const TdcStateSnapshot *state)
{
    switch (state->session) {
    case TDC_SESSION_LIVE:
        return TDC_TONE_SUCCESS;
    case TDC_SESSION_FAILED:
        return TDC_TONE_ERROR;
    case TDC_SESSION_RECONNECTING:
        return TDC_TONE_WARNING;
    case TDC_SESSION_WAITING:
        return state->video_content == TDC_VIDEO_CONTENT_STALE
            ? TDC_TONE_WARNING : TDC_TONE_INFO;
    case TDC_SESSION_PROBING:
    case TDC_SESSION_STARTING:
    case TDC_SESSION_RECONFIGURING:
    case TDC_SESSION_STOPPING:
        return TDC_TONE_INFO;
    default:
        return TDC_TONE_NEUTRAL;
    }
}

static TdcCameraStatus camera_status(const TdcStateSnapshot *state)
{
    switch (state->camera.registration) {
    case TDC_PW_REG_REGISTERING:
        return TDC_CAMERA_STATUS_REGISTERING;
    case TDC_PW_REG_FAILED:
        return TDC_CAMERA_STATUS_FAILED;
    case TDC_PW_REG_REGISTERED:
        break;
    default:
        return TDC_CAMERA_STATUS_UNAVAILABLE;
    }
    if (state->camera.activity == TDC_PW_ACTIVITY_NEGOTIATING) {
        return TDC_CAMERA_STATUS_NEGOTIATING;
    }
    if (state->camera.activity == TDC_PW_ACTIVITY_IDLE) {
        return state->camera.has_negotiated_format
            ? TDC_CAMERA_STATUS_IDLE : TDC_CAMERA_STATUS_READY;
    }
    switch (state->video_content) {
    case TDC_VIDEO_CONTENT_STOPPED_SLATE:
        return TDC_CAMERA_STATUS_SLATE;
    case TDC_VIDEO_CONTENT_RECONFIGURING_SLATE:
        return TDC_CAMERA_STATUS_RECONFIGURING;
    case TDC_VIDEO_CONTENT_LIVE_FRAME:
        return state->publication.video_eligible
            ? TDC_CAMERA_STATUS_LIVE : TDC_CAMERA_STATUS_STREAMING;
    case TDC_VIDEO_CONTENT_STALE:
        return TDC_CAMERA_STATUS_STALE;
    default:
        return TDC_CAMERA_STATUS_STREAMING;
    }
}

static TdcStatusTone camera_tone(TdcCameraStatus status)
{
    switch (status) {
    case TDC_CAMERA_STATUS_FAILED:
        return TDC_TONE_ERROR;
    case TDC_CAMERA_STATUS_STALE:
        return TDC_TONE_WARNING;
    case TDC_CAMERA_STATUS_LIVE:
        return TDC_TONE_SUCCESS;
    case TDC_CAMERA_STATUS_REGISTERING:
    case TDC_CAMERA_STATUS_NEGOTIATING:
    case TDC_CAMERA_STATUS_RECONFIGURING:
    case TDC_CAMERA_STATUS_STREAMING:
        return TDC_TONE_INFO;
    default:
        return TDC_TONE_NEUTRAL;
    }
}

static TdcMicStatus mic_status(const TdcStateSnapshot *state)
{
    switch (state->microphone.registration) {
    case TDC_PW_REG_REGISTERING:
        return TDC_MIC_STATUS_REGISTERING;
    case TDC_PW_REG_FAILED:
        return TDC_MIC_STATUS_FAILED;
    case TDC_PW_REG_REGISTERED:
        break;
    default:
        return TDC_MIC_STATUS_UNAVAILABLE;
    }
    if (state->microphone.activity == TDC_PW_ACTIVITY_NEGOTIATING) {
        return TDC_MIC_STATUS_NEGOTIATING;
    }
    if (state->microphone.activity == TDC_PW_ACTIVITY_IDLE) {
        if (state->mic_content == TDC_MIC_CONTENT_MUTED) {
            return TDC_MIC_STATUS_MUTED;
        }
        if (state->mic_content == TDC_MIC_CONTENT_OFF
            && state->explicit_start_active) {
            return TDC_MIC_STATUS_OFF;
        }
        return state->microphone.has_negotiated_format
            ? TDC_MIC_STATUS_IDLE : TDC_MIC_STATUS_READY;
    }
    switch (state->mic_content) {
    case TDC_MIC_CONTENT_WAITING_FOR_PCM:
        return TDC_MIC_STATUS_WAITING;
    case TDC_MIC_CONTENT_LIVE:
        return tdc_state_audio_eligible(state)
            ? TDC_MIC_STATUS_LIVE : TDC_MIC_STATUS_SILENCE;
    case TDC_MIC_CONTENT_MUTED:
        return TDC_MIC_STATUS_MUTED;
    case TDC_MIC_CONTENT_STALE:
        return TDC_MIC_STATUS_STALE;
    default:
        return TDC_MIC_STATUS_SILENCE;
    }
}

static TdcStatusTone mic_tone(TdcMicStatus status)
{
    switch (status) {
    case TDC_MIC_STATUS_FAILED:
        return TDC_TONE_ERROR;
    case TDC_MIC_STATUS_STALE:
        return TDC_TONE_WARNING;
    case TDC_MIC_STATUS_LIVE:
        return TDC_TONE_SUCCESS;
    case TDC_MIC_STATUS_REGISTERING:
    case TDC_MIC_STATUS_NEGOTIATING:
    case TDC_MIC_STATUS_WAITING:
    case TDC_MIC_STATUS_MUTED:
        return TDC_TONE_INFO;
    default:
        return TDC_TONE_NEUTRAL;
    }
}

TdcPresentation tdc_presentation_from_snapshot(
    const TdcStateSnapshot *snapshot)
{
    TdcPresentation presentation = {0};
    TdcStartOptions options = {0};
    bool idle;
    bool wireless_available;
    bool test_available;
    TdcError reason;

    presentation.primary_action = TDC_PRIMARY_NONE;
    if (snapshot == NULL) {
        presentation.primary_reason = TDC_ERR_INVALID_ARGUMENT;
        return presentation;
    }

    presentation.state_rev = snapshot->revisions.state_rev;
    presentation.adb = adb_status(snapshot);
    presentation.adb_tone = adb_tone(presentation.adb);
    presentation.capture = capture_status(snapshot->session);
    presentation.capture_tone = capture_tone(snapshot);
    presentation.camera = camera_status(snapshot);
    presentation.camera_tone = camera_tone(presentation.camera);
    presentation.mic = mic_status(snapshot);
    presentation.mic_tone = mic_tone(presentation.mic);
    presentation.operation = snapshot->foreground_operation;
    presentation.preview_visible = snapshot->preview.consumer_active
        && !snapshot->preview.hidden && !snapshot->shutting_down;
    presentation.preview_black = snapshot->preview.black_placeholder
        || !snapshot->preview.has_presented_frame
        || !tdc_state_preview_eligible(snapshot,
                                      snapshot->preview.last_presented);
    presentation.profile_invalid =
        snapshot->profiles.validation_issue.error != TDC_OK;
    presentation.invalid_setting = presentation.profile_invalid
        ? snapshot->profiles.validation_issue.setting : TDC_SETTING_NONE;
    presentation.restart_pending =
        snapshot->profiles.pending.phase == TDC_PENDING_DEBOUNCE
        || snapshot->session == TDC_SESSION_RECONFIGURING
        || (snapshot->profiles.pending.phase == TDC_PENDING_APPLYING
            && snapshot->video_content
                   == TDC_VIDEO_CONTENT_RECONFIGURING_SLATE);
    presentation.endpoint_choice_required =
        snapshot->pairing.stage == TDC_PAIR_CHOOSING_ENDPOINT;
    presentation.config_write_protected =
        !tdc_config_can_save(&snapshot->config_state.report,
                             snapshot->config_state.migration_backup_complete);
    if (snapshot->explicit_start_active && snapshot->has_active_plan
        && tdc_config_start_options(&snapshot->config, &options) == TDC_OK) {
        presentation.next_start_changes =
            !start_options_equal(&options, &snapshot->active_plan.start_options);
    }

    if (snapshot->shutting_down) {
        presentation.primary_reason = TDC_ERR_INVALID_STATE;
        return presentation;
    }

    idle = !session_busy(snapshot) && !snapshot->dependencies.applying;
    reason = start_reason(snapshot);
    presentation.can_start = reason == TDC_OK;
    presentation.can_stop = snapshot->explicit_start_active
        && snapshot->session != TDC_SESSION_STOPPING;
    presentation.can_select_device = idle;
    presentation.can_change_video_source = idle;
    presentation.can_edit_profile = !snapshot->dependencies.applying
        && snapshot->session != TDC_SESSION_STOPPING;
    presentation.can_apply_dependencies = dependencies_idle(snapshot)
        && snapshot->dependencies.draft_changed;

    wireless_available = !snapshot->dependencies.applying
        && !tdc_pair_busy(snapshot)
        && !snapshot->operations[TDC_OP_DISCONNECT].active
        && snapshot->adb.state != TDC_ADB_GUARD_CONFLICT
        && snapshot->adb.state != TDC_ADB_GUARD_MISSING
        && snapshot->adb.state != TDC_ADB_GUARD_FAILED;
    presentation.can_connect = wireless_available;
    presentation.can_pair = wireless_available;

    test_available = snapshot->receiver_test != TDC_TEST_RUNNING
        && !snapshot->dependencies.applying
        && snapshot->session != TDC_SESSION_STOPPING;
    presentation.can_test_camera = test_available
        && snapshot->camera.registration == TDC_PW_REG_REGISTERED
        && snapshot->camera.node_id != TDC_NODE_ID_INVALID;
    presentation.can_test_microphone = test_available
        && snapshot->microphone.registration == TDC_PW_REG_REGISTERED
        && snapshot->microphone.node_id != TDC_NODE_ID_INVALID;
    presentation.can_mute = snapshot->explicit_start_active
        && (snapshot->publication.session_live || snapshot->publication.audio_enabled
            || (snapshot->has_active_plan
                && snapshot->active_plan.profile.requested.audio_source
                       == TDC_AUDIO_PHONE_MIC));

    if (presentation.can_stop) {
        presentation.primary_action = TDC_PRIMARY_STOP_CAPTURE;
        presentation.primary_enabled = true;
    } else if (snapshot->session == TDC_SESSION_STOPPING) {
        presentation.primary_action = TDC_PRIMARY_NONE;
        presentation.primary_reason = TDC_ERR_BUSY;
    } else if (snapshot->session == TDC_SESSION_PROBING
               && snapshot->operations[TDC_OP_PROBE].active) {
        presentation.primary_action = TDC_PRIMARY_CANCEL;
        presentation.primary_enabled =
            snapshot->operations[TDC_OP_PROBE].cancelable;
    } else if (!snapshot->has_selection) {
        presentation.primary_action = TDC_PRIMARY_SELECT_DEVICE;
        presentation.primary_enabled = presentation.can_select_device
            && snapshot->devices.count != 0;
        presentation.primary_reason = TDC_ERR_DEVICE_NOT_SELECTED;
    } else {
        presentation.primary_action = snapshot->session == TDC_SESSION_FAILED
            ? TDC_PRIMARY_RETRY : TDC_PRIMARY_START_CAPTURE;
        presentation.primary_enabled = presentation.can_start;
        presentation.primary_reason = reason;
    }
    return presentation;
}

TdcPresentation tdc_controller_presentation(
    const TdcController *controller)
{
    return tdc_presentation_from_snapshot(tdc_controller_snapshot(controller));
}
