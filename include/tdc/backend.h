#ifndef TDC_BACKEND_H
#define TDC_BACKEND_H

#include "tdc/types.h"
#include "tdc/revisions.h"
#include "tdc/device.h"
#include "tdc/profiles.h"
#include "tdc/composition.h"
#include "tdc/config.h"
#include "tdc/commands.h"
#include "tdc/events.h"
#include "tdc/preview.h"

/*
 * Controller -> Backend execution interface (owned by Agent A).
 *
 * Ownership & threading contract:
 *   1. All methods are called exclusively on the controller's owning main context.
 *   2. submit() synchronously copies request values before returning.
 *   3. Pair requests take ownership of *secret via tdc_pairing_secret_take()
 *      and scrub it immediately after passing to stdin or on any failure/cancel.
 *   4. invalidate_session_sync() synchronously updates atomic publication gates,
 *      clears the preview mailbox to black, and engages slate/silence output
 *      before returning (never blocks on child exit or GPU teardown).
 *   5. Completions and status updates arrive asynchronously via immutable
 *      TdcEvent values marshaled back to tdc_controller_receive() on the main context.
 */

typedef enum TdcRequestKind {
    TDC_REQ_NONE = 0,
    TDC_REQ_CHECK_ADB,
    TDC_REQ_REFRESH_DEVICES,
    TDC_REQ_REFRESH_DISCOVERY,
    TDC_REQ_PROBE_DEVICE,
    TDC_REQ_PAIR_CODE,
    TDC_REQ_PAIR_QR_WAIT,
    TDC_REQ_CONNECT,
    TDC_REQ_DISCONNECT,
    TDC_REQ_START_SESSION,
    TDC_REQ_STOP_SESSION,
    TDC_REQ_START_RECEIVER_TEST,
    TDC_REQ_RETRY_OUTPUT,
    TDC_REQ_APPLY_DEPENDENCIES,
    TDC_REQ_LOAD_CONFIG,
    TDC_REQ_SAVE_CONFIG,
    TDC_REQ_SET_TIMING_TRACE,
    TDC_REQ_EXPORT_DIAGNOSTICS,
    TDC_REQ_SCHEDULE_TIMER
} TdcRequestKind;

typedef struct TdcPairCodeRequest {
    TdcEndpoint        pairing_endpoint;
    TdcEndpointId      pairing_endpoint_id;
    TdcPairingSecret **secret; /* Consumed synchronously via tdc_pairing_secret_take() */
} TdcPairCodeRequest;

typedef struct TdcPairQrRequest {
    char               qr_instance[TDC_QR_INSTANCE_MAX];
    uint64_t           expires_at_us;
    TdcPairingSecret **secret; /* Consumed synchronously via tdc_pairing_secret_take() */
} TdcPairQrRequest;

typedef struct TdcConnectRequest {
    TdcEndpoint   endpoint;
    TdcEndpointId endpoint_id;
} TdcConnectRequest;

typedef struct TdcConfigSaveRequest {
    TdcConfig config;
    bool      backup_before_write;
    uint32_t  backup_from_version;
} TdcConfigSaveRequest;

typedef struct TdcTimerRequest {
    uint64_t delay_us;
} TdcTimerRequest;

typedef union TdcRequestData {
    TdcTransportRef       probe_transport;
    TdcPairCodeRequest    pair_code;
    TdcPairQrRequest      pair_qr;
    TdcConnectRequest     connect;
    TdcTransportRef       disconnect_transport;
    TdcLaunchPlan         launch_plan;
    TdcOutputKind         output_kind;
    TdcDependenciesConfig dependencies;
    TdcConfigSaveRequest  config_save;
    TdcTimingTraceIntent  timing_trace;
    TdcExportIntent       export_diagnostics;
    TdcTimerRequest       timer;
} TdcRequestData;

typedef struct TdcRequest {
    TdcRequestKind    kind;
    TdcOperationToken token;
    TdcRequestData    data;
} TdcRequest;

typedef struct TdcBackend TdcBackend;

typedef void (*TdcBackendEventSinkFn)(const TdcEvent *event, void *user_data);

typedef struct TdcBackendVtbl {
    /* Attach the main-context event sink (called once during controller setup). */
    void (*set_event_sink)(TdcBackend *backend,
                           TdcBackendEventSinkFn sink,
                           void *user_data);

    /* Submit an asynchronous request (copies payload synchronously). */
    TdcError (*submit)(TdcBackend *backend, const TdcRequest *request);

    /* Cancel an active operation identified by its composite operation token. */
    void (*cancel)(TdcBackend *backend, TdcOperationToken token);

    /* Live zero-restart composition update (rotation, framing, mirror, zoom, pan, scalers). */
    void (*publish_composition)(TdcBackend *backend,
                                const TdcComposition *composition);

    /* Live preview consumer suspension / resume (never affects PipeWire/V4L2 outputs). */
    void (*set_preview_visibility)(TdcBackend *backend,
                                   bool active,
                                   TdcGeneration preview_vis_gen,
                                   TdcSize canvas_size);

    /* Immediate RT microphone mute gate (never restarts Android capture). */
    void (*set_mute)(TdcBackend *backend, bool muted);

    /* Synchronous Stop / reconfiguration invalidation fence. */
    void (*invalidate_session_sync)(TdcBackend *backend,
                                    TdcGeneration new_session_gen,
                                    TdcGeneration new_video_epoch,
                                    TdcGeneration new_preview_vis_gen,
                                    TdcVideoContentState next_video_state);

    /* Borrowed preview mailbox for GTK4 preview widget consumption. */
    TdcPreviewMailbox *(*preview_mailbox)(TdcBackend *backend);

    /* Begin bounded asynchronous shutdown of all workers and child processes. */
    void (*shutdown)(TdcBackend *backend);
} TdcBackendVtbl;

struct TdcBackend {
    const TdcBackendVtbl *vtbl;
};

static inline TdcError tdc_backend_submit(TdcBackend *backend,
                                          const TdcRequest *request)
{
    if (backend == NULL || backend->vtbl == NULL || backend->vtbl->submit == NULL
        || request == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    return backend->vtbl->submit(backend, request);
}

static inline void tdc_backend_cancel(TdcBackend *backend,
                                      TdcOperationToken token)
{
    if (backend != NULL && backend->vtbl != NULL && backend->vtbl->cancel != NULL) {
        backend->vtbl->cancel(backend, token);
    }
}

static inline void tdc_backend_publish_composition(TdcBackend *backend,
                                                   const TdcComposition *comp)
{
    if (backend != NULL && backend->vtbl != NULL
        && backend->vtbl->publish_composition != NULL && comp != NULL) {
        backend->vtbl->publish_composition(backend, comp);
    }
}

static inline void tdc_backend_set_mute(TdcBackend *backend, bool muted)
{
    if (backend != NULL && backend->vtbl != NULL && backend->vtbl->set_mute != NULL) {
        backend->vtbl->set_mute(backend, muted);
    }
}

static inline void tdc_backend_invalidate_session_sync(
    TdcBackend *backend,
    TdcGeneration new_session_gen,
    TdcGeneration new_video_epoch,
    TdcGeneration new_preview_vis_gen,
    TdcVideoContentState next_video_state)
{
    if (backend != NULL && backend->vtbl != NULL
        && backend->vtbl->invalidate_session_sync != NULL) {
        backend->vtbl->invalidate_session_sync(backend,
                                               new_session_gen,
                                               new_video_epoch,
                                               new_preview_vis_gen,
                                               next_video_state);
    }
}

#endif /* TDC_BACKEND_H */
