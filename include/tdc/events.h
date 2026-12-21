#ifndef TDC_EVENTS_H
#define TDC_EVENTS_H

#include "tdc/types.h"
#include "tdc/revisions.h"
#include "tdc/device.h"
#include "tdc/profiles.h"
#include "tdc/diagnostics.h"
#include "tdc/config.h"

typedef enum TdcEventOrigin {
    TDC_ORIGIN_UNKNOWN = 0,
    TDC_ORIGIN_ADB_GUARD,
    TDC_ORIGIN_ADB_TRACKER,
    TDC_ORIGIN_ADB_MDNS,
    TDC_ORIGIN_AVAHI,
    TDC_ORIGIN_PAIR_EXECUTOR,
    TDC_ORIGIN_CAPABILITY_PROBE,
    TDC_ORIGIN_SESSION,
    TDC_ORIGIN_EXPORT_READER,
    TDC_ORIGIN_VIDEO_PIPELINE,
    TDC_ORIGIN_AUDIO_PIPELINE,
    TDC_ORIGIN_PREVIEW,
    TDC_ORIGIN_PW_CAMERA,
    TDC_ORIGIN_PW_MIC,
    TDC_ORIGIN_V4L2,
    TDC_ORIGIN_RECEIVER,
    TDC_ORIGIN_CONFIG_STORE,
    TDC_ORIGIN_DEPENDENCIES,
    TDC_ORIGIN_TIMER,
    TDC_ORIGIN_DIAGNOSTICS,
    TDC_ORIGIN_SYNTHETIC
} TdcEventOrigin;

typedef enum TdcEventKind {
    TDC_EVENT_NONE = 0,
    TDC_EVENT_ADB_CHECKED,
    TDC_EVENT_DEVICE_INVENTORY,
    TDC_EVENT_DISCOVERY_BATCH,
    TDC_EVENT_DISCOVERY_EXPIRED,
    TDC_EVENT_PROBE_COMPLETED,
    TDC_EVENT_PAIR_PROGRESS,
    TDC_EVENT_PAIR_COMPLETED,
    TDC_EVENT_CONNECT_COMPLETED,
    TDC_EVENT_DISCONNECT_COMPLETED,
    TDC_EVENT_SESSION_STARTING,
    TDC_EVENT_SESSION_STARTED,
    TDC_EVENT_SESSION_STOPPED,
    TDC_EVENT_SESSION_FAILED,
    TDC_EVENT_SESSION_HEARTBEAT,
    TDC_EVENT_VIDEO_EPOCH_CHANGED,
    TDC_EVENT_VIDEO_FRAME_READY,
    TDC_EVENT_VIDEO_RESYNC_REQUIRED,
    TDC_EVENT_PCM_RECEIVED,
    TDC_EVENT_PCM_DISABLED,
    TDC_EVENT_PREVIEW_PRESENTED,
    TDC_EVENT_OUTPUT_PUBLISHED,
    TDC_EVENT_PW_NODE_CHANGED,
    TDC_EVENT_V4L2_CHANGED,
    TDC_EVENT_RECEIVER_TEST_PROGRESS,
    TDC_EVENT_RECEIVER_TEST_COMPLETED,
    TDC_EVENT_RESTART_DUE,
    TDC_EVENT_RECONNECT_DUE,
    TDC_EVENT_WATCHDOG,
    TDC_EVENT_CONFIG_LOADED,
    TDC_EVENT_CONFIG_SAVED,
    TDC_EVENT_DEPENDENCIES_APPLIED,
    TDC_EVENT_DIAGNOSTIC_MEASUREMENTS,
    TDC_EVENT_DIAGNOSTIC_ENTRY,
    TDC_EVENT_TIMING_TRACE_CHANGED,
    TDC_EVENT_DIAGNOSTICS_EXPORTED,
    TDC_EVENT_OPERATION_CANCELED,
    TDC_EVENT_OPERATION_FAILED
} TdcEventKind;

typedef struct TdcPairCompletion {
    TdcAdbPairResult result;
    TdcEndpointId pairing_endpoint_id;
} TdcPairCompletion;

typedef struct TdcConnectCompletion {
    TdcAdbConnectResult result;
    TdcEndpointId connect_endpoint_id;
} TdcConnectCompletion;

typedef struct TdcSessionStarted {
    TdcEffectiveProfile effective;
    TdcGeneration video_epoch;
    TdcSize initial_size;
    bool video_enabled;
    bool audio_enabled;
} TdcSessionStarted;

typedef struct TdcSessionHeartbeat {
    uint32_t sequence;
    uint64_t received_at_us;
} TdcSessionHeartbeat;

typedef struct TdcVideoEpochChange {
    TdcGeneration video_epoch;
    TdcSize source_size;
    bool client_resized;
    bool awaiting_keyframe;
} TdcVideoEpochChange;

/* Metadata only. Media payload ownership remains in the backend. */
typedef struct TdcVideoFrameReport {
    TdcGeneration video_epoch;
    uint64_t frame_sequence;
    int64_t source_pts_us;
    uint64_t received_at_us;
    uint64_t ready_at_us;
    TdcSize source_size;
    bool keyframe;
    bool physical_member_confirmed;
    TdcCameraRef confirmed_camera;
} TdcVideoFrameReport;

typedef struct TdcPcmReport {
    uint64_t received_at_us;
    int64_t source_pts_us;
    uint32_t sample_rate;
    uint32_t channels;
    uint32_t frames;
    bool has_pcm;
    double pre_mute_peak_dbfs;
} TdcPcmReport;

typedef struct TdcPreviewReport {
    uint64_t frame_sequence;
    uint64_t presented_at_us;
    TdcDiagPreviewPath path;
} TdcPreviewReport;

typedef struct TdcOutputPublication {
    TdcOutputKind output;
    uint64_t published_at_us;
    uint64_t sequence;
    bool slate;
    bool silence;
    bool repeated;
} TdcOutputPublication;

typedef struct TdcCameraFormatReport {
    TdcDiagVideoFormat format;
    TdcSize size;
    TdcRate fps;
    TdcDiagTransferPath transfer;
    TdcDiagSyncPath sync;
} TdcCameraFormatReport;

typedef struct TdcMicFormatReport {
    TdcDiagAudioFormat format;
    uint32_t sample_rate;
    uint32_t channels;
    uint32_t quantum_frames;
} TdcMicFormatReport;

typedef union TdcNodeFormatReport {
    TdcCameraFormatReport camera;
    TdcMicFormatReport mic;
} TdcNodeFormatReport;

/* Registration and activity have independent lifetimes. A node loss
 * invalidates its ID, negotiated format and outstanding receiver test.
 */
typedef struct TdcPwNodeReport {
    TdcOutputKind output;
    TdcPwRegState registration;
    TdcPwActivityState activity;
    TdcNodeId node_id;
    TdcGeneration negotiated_format_gen;
    bool has_negotiated_format;
    TdcNodeFormatReport format;
    TdcError error;
} TdcPwNodeReport;

typedef enum TdcV4l2State {
    TDC_V4L2_DISABLED = 0,
    TDC_V4L2_OPENING,
    TDC_V4L2_READY,
    TDC_V4L2_STREAMING,
    TDC_V4L2_BUSY,
    TDC_V4L2_UNAVAILABLE,
    TDC_V4L2_FAILED
} TdcV4l2State;

typedef struct TdcV4l2Report {
    TdcV4l2State state;
    bool has_format;
    TdcSize size;
    TdcDiagVideoFormat format;
    uint32_t bytes_per_line;
    uint32_t size_image;
    TdcError error;
} TdcV4l2Report;

typedef struct TdcConfigLoaded {
    TdcConfigReport report;
    TdcConfig config;
    bool migration_backup_complete;
} TdcConfigLoaded;

typedef struct TdcConfigSaved {
    TdcRevision saved_rev;
    bool migration_backup_complete;
} TdcConfigSaved;

typedef struct TdcDependenciesApplied {
    TdcRevision dependencies_rev;
    TdcDependenciesConfig validated;
    TdcAdbGuard adb_guard;
    bool managed_client_verified;
    bool server_verified;
} TdcDependenciesApplied;

typedef struct TdcTimingTraceReport {
    bool enabled;
    TdcMetricU64 rows;
} TdcTimingTraceReport;

typedef union TdcEventData {
    TdcAdbGuard adb;
    TdcDeviceList inventory;
    TdcMdnsBatch discovery;
    TdcCapabilities capabilities;
    TdcPairProgress pair_progress;
    TdcPairCompletion pair_completed;
    TdcConnectCompletion connect_completed;
    TdcTransportSelection disconnected;
    TdcSessionStarted session_started;
    TdcSessionHeartbeat heartbeat;
    TdcVideoEpochChange video_epoch;
    TdcVideoFrameReport video_frame;
    TdcPcmReport pcm;
    TdcPreviewReport preview;
    TdcOutputPublication publication;
    TdcPwNodeReport pw_node;
    TdcV4l2Report v4l2;
    TdcReceiverTestResult receiver_test;
    TdcConfigLoaded config_loaded;
    TdcConfigSaved config_saved;
    TdcDependenciesApplied dependencies;
    TdcDiagnosticMeasurements measurements;
    TdcDiagnosticEntry diagnostic_entry;
    TdcTimingTraceReport timing_trace;
} TdcEventData;

/* Events are immutable, self-contained deliveries to the main context.
 * The token identifies the originating operation and all its dependencies.
 * Sequence is monotonic within an operation subscription. It is independent
 * of the wrapping packet sequence in the media protocol.
 *
 * Validate provenance, token, sequence and any nested token before mutation.
 * A successful ADB connect completion still requires an authorized inventory
 * entry before the controller can report a connected device.
 */
typedef struct TdcEvent {
    TdcEventKind kind;
    TdcEventOrigin origin;
    TdcOperationToken token;
    uint64_t sequence;
    uint64_t observed_at_us;
    TdcError error;
    TdcEventData data;
} TdcEvent;

#endif
