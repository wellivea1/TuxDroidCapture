#ifndef TDC_REVISIONS_H
#define TDC_REVISIONS_H

#include "tdc/types.h"

/* Tokens are immutable values. Compare individual fields, never padding. */

typedef struct TdcProbeToken {
    TdcTransportKey transport_key;
    TdcGeneration transport_incarnation;
    TdcRevision probe_rev;
} TdcProbeToken;

typedef struct TdcPairToken {
    TdcRevision pair_op_rev;
    TdcGeneration discovery_gen;
    TdcEndpointId target_endpoint_id;
} TdcPairToken;

typedef struct TdcSessionToken {
    TdcGeneration session_gen;
    TdcRevision launch_plan_rev;
} TdcSessionToken;

typedef struct TdcPreviewToken {
    TdcGeneration session_gen;
    TdcGeneration video_epoch;
    TdcRevision composition_rev;
    TdcGeneration preview_vis_gen;
} TdcPreviewToken;

typedef struct TdcOutputToken {
    TdcGeneration session_gen;
    TdcGeneration video_epoch;
    TdcGeneration negotiated_format_gen;
} TdcOutputToken;

typedef struct TdcTestToken {
    TdcRevision test_rev;
    TdcNodeId tested_node_id;
    TdcGeneration tested_session_gen;
} TdcTestToken;

typedef enum TdcOperationKind {
    TDC_OP_NONE = 0,
    TDC_OP_ADB_CHECK,
    TDC_OP_TRACK_DEVICES,
    TDC_OP_DISCOVERY,
    TDC_OP_PROBE,
    TDC_OP_PAIR,
    TDC_OP_CONNECT,
    TDC_OP_DISCONNECT,
    TDC_OP_SESSION,
    TDC_OP_TEARDOWN,
    TDC_OP_RECONNECT,
    TDC_OP_RESTART_TIMER,
    TDC_OP_WATCHDOG,
    TDC_OP_PREVIEW,
    TDC_OP_OUTPUT,
    TDC_OP_PW_CAMERA,
    TDC_OP_PW_MIC,
    TDC_OP_V4L2,
    TDC_OP_RECEIVER_TEST,
    TDC_OP_CONFIG_LOAD,
    TDC_OP_CONFIG_SAVE,
    TDC_OP_APPLY_DEPENDENCIES,
    TDC_OP_DIAGNOSTICS,
    TDC_OP_COUNT
} TdcOperationKind;

/* operation_rev identifies one submission or subscription lifetime.
 * The operation kind selects the active dependency member.
 * Operations without additional dependencies use operation_rev alone.
 */
typedef union TdcOperationDependencies {
    TdcProbeToken probe;
    TdcPairToken pair;
    TdcSessionToken session;
    TdcPreviewToken preview;
    TdcOutputToken output;
    TdcTestToken test;
    TdcTransportSelection transport;
    TdcRevision draft_rev;
    TdcRevision config_rev;
    TdcRevision dependencies_rev;
} TdcOperationDependencies;

typedef struct TdcOperationToken {
    TdcOperationKind kind;
    TdcRevision operation_rev;
    TdcOperationDependencies deps;
} TdcOperationToken;

typedef struct TdcDomainRevisions {
    TdcRevision state_rev;
    TdcRevision inventory_rev;
    TdcGeneration discovery_gen;
    TdcRevision probe_rev;
    TdcRevision pair_op_rev;
    TdcRevision draft_rev;
    TdcRevision validated_rev;
    TdcRevision launch_plan_rev;
    TdcGeneration session_gen;
    TdcGeneration video_epoch;
    TdcRevision composition_rev;
    TdcGeneration preview_vis_gen;
    TdcGeneration negotiated_format_gen;
    TdcRevision test_rev;
    TdcRevision config_rev;
    TdcRevision dependencies_rev;
} TdcDomainRevisions;

static inline bool tdc_probe_token_equal(TdcProbeToken a, TdcProbeToken b)
{
    return a.transport_key == b.transport_key
        && a.transport_incarnation == b.transport_incarnation
        && a.probe_rev == b.probe_rev;
}

static inline bool tdc_pair_token_equal(TdcPairToken a, TdcPairToken b)
{
    return a.pair_op_rev == b.pair_op_rev
        && a.discovery_gen == b.discovery_gen
        && a.target_endpoint_id == b.target_endpoint_id;
}

static inline bool tdc_session_token_equal(TdcSessionToken a, TdcSessionToken b)
{
    return a.session_gen == b.session_gen
        && a.launch_plan_rev == b.launch_plan_rev;
}

static inline bool tdc_preview_token_equal(TdcPreviewToken a, TdcPreviewToken b)
{
    return a.session_gen == b.session_gen
        && a.video_epoch == b.video_epoch
        && a.composition_rev == b.composition_rev
        && a.preview_vis_gen == b.preview_vis_gen;
}

/* A frame composed before the latest zoom, pan or rotation still belongs to the
 * same picture. Only a different session, stream or visibility makes it stale. */
static inline bool tdc_preview_token_same_stream(TdcPreviewToken a, TdcPreviewToken b)
{
    return a.session_gen == b.session_gen
        && a.video_epoch == b.video_epoch
        && a.preview_vis_gen == b.preview_vis_gen;
}

static inline bool tdc_output_token_equal(TdcOutputToken a, TdcOutputToken b)
{
    return a.session_gen == b.session_gen
        && a.video_epoch == b.video_epoch
        && a.negotiated_format_gen == b.negotiated_format_gen;
}

static inline bool tdc_test_token_equal(TdcTestToken a, TdcTestToken b)
{
    return a.test_rev == b.test_rev
        && a.tested_node_id == b.tested_node_id
        && a.tested_session_gen == b.tested_session_gen;
}

static inline bool tdc_operation_token_equal(TdcOperationToken a,
                                              TdcOperationToken b)
{
    if (a.kind != b.kind || a.operation_rev != b.operation_rev) {
        return false;
    }

    switch (a.kind) {
    case TDC_OP_PROBE:
        return tdc_probe_token_equal(a.deps.probe, b.deps.probe);

    case TDC_OP_PAIR:
    case TDC_OP_CONNECT:
        return tdc_pair_token_equal(a.deps.pair, b.deps.pair);

    case TDC_OP_DISCONNECT:
        return a.deps.transport.transport_key
                   == b.deps.transport.transport_key
            && a.deps.transport.transport_incarnation
                   == b.deps.transport.transport_incarnation;

    case TDC_OP_SESSION:
    case TDC_OP_TEARDOWN:
    case TDC_OP_RECONNECT:
    case TDC_OP_WATCHDOG:
        return tdc_session_token_equal(a.deps.session, b.deps.session);

    case TDC_OP_RESTART_TIMER:
        return a.deps.draft_rev == b.deps.draft_rev;

    case TDC_OP_PREVIEW:
        return tdc_preview_token_equal(a.deps.preview, b.deps.preview);

    case TDC_OP_OUTPUT:
        return tdc_output_token_equal(a.deps.output, b.deps.output);

    case TDC_OP_RECEIVER_TEST:
        return tdc_test_token_equal(a.deps.test, b.deps.test);

    case TDC_OP_CONFIG_SAVE:
        return a.deps.config_rev == b.deps.config_rev;

    case TDC_OP_APPLY_DEPENDENCIES:
        return a.deps.dependencies_rev == b.deps.dependencies_rev;

    case TDC_OP_ADB_CHECK:
    case TDC_OP_TRACK_DEVICES:
    case TDC_OP_DISCOVERY:
    case TDC_OP_PW_CAMERA:
    case TDC_OP_PW_MIC:
    case TDC_OP_V4L2:
    case TDC_OP_CONFIG_LOAD:
    case TDC_OP_DIAGNOSTICS:
        return true;

    case TDC_OP_NONE:
    case TDC_OP_COUNT:
    default:
        return false;
    }
}

#endif
