#ifndef TDC_DIAGNOSTICS_H
#define TDC_DIAGNOSTICS_H

#include "tdc/types.h"
#include "tdc/revisions.h"

#define TDC_MAX_DIAGNOSTIC_LOG      128u
#define TDC_DIAGNOSTIC_EXPORT_MAX 65536u
#define TDC_DIAGNOSTIC_SCHEMA_VERSION 1u

typedef enum TdcMeasurementState {
    TDC_MEASUREMENT_UNKNOWN = 0,
    TDC_MEASUREMENT_NOT_MEASURED,
    TDC_MEASUREMENT_NOT_REQUESTED,
    TDC_MEASUREMENT_UNAVAILABLE,
    TDC_MEASUREMENT_VALUE
} TdcMeasurementState;

/* A numeric value is meaningful only with TDC_MEASUREMENT_VALUE. */
typedef struct TdcMetricU64 {
    TdcMeasurementState state;
    uint64_t value;
} TdcMetricU64;

typedef struct TdcMetricI64 {
    TdcMeasurementState state;
    int64_t value;
} TdcMetricI64;

typedef struct TdcMetricDouble {
    TdcMeasurementState state;
    double value;
} TdcMetricDouble;

typedef struct TdcMetricBool {
    TdcMeasurementState state;
    bool value;
} TdcMetricBool;

typedef struct TdcMetricSize {
    TdcMeasurementState state;
    TdcSize value;
} TdcMetricSize;

typedef enum TdcEvidenceTier {
    TDC_EVIDENCE_NONE = 0,
    TDC_EVIDENCE_SYNTHETIC,
    TDC_EVIDENCE_COMPONENT,
    TDC_EVIDENCE_LOCAL_RECEIVER,
    TDC_EVIDENCE_EXTERNAL_APP
} TdcEvidenceTier;

typedef enum TdcDiagnosticStage {
    TDC_STAGE_ADB = 0,
    TDC_STAGE_DISCOVERY,
    TDC_STAGE_PAIRING,
    TDC_STAGE_EXPORT,
    TDC_STAGE_VIDEO_RECEIVE,
    TDC_STAGE_DECODE,
    TDC_STAGE_PACING,
    TDC_STAGE_COMPOSITION,
    TDC_STAGE_PREVIEW,
    TDC_STAGE_CAMERA_OUTPUT,
    TDC_STAGE_AUDIO_INGEST,
    TDC_STAGE_AUDIO_RESAMPLE,
    TDC_STAGE_MIC_OUTPUT,
    TDC_STAGE_V4L2,
    TDC_STAGE_RECEIVER_TEST,
    TDC_STAGE_CONFIG,
    TDC_STAGE_COUNT
} TdcDiagnosticStage;

typedef enum TdcDiagDecodePath {
    TDC_DIAG_DECODE_UNKNOWN = 0,
    TDC_DIAG_DECODE_CPU,
    TDC_DIAG_DECODE_VAAPI,
    TDC_DIAG_DECODE_VULKAN_VIDEO
} TdcDiagDecodePath;

typedef enum TdcDiagRenderPath {
    TDC_DIAG_RENDER_UNKNOWN = 0,
    TDC_DIAG_RENDER_CPU,
    TDC_DIAG_RENDER_VULKAN,
    TDC_DIAG_RENDER_OPENGL_EGL
} TdcDiagRenderPath;

typedef enum TdcDiagTransferPath {
    TDC_DIAG_TRANSFER_UNKNOWN = 0,
    TDC_DIAG_TRANSFER_CPU,
    TDC_DIAG_TRANSFER_MEMFD,
    TDC_DIAG_TRANSFER_DMABUF,
    TDC_DIAG_TRANSFER_GPU_READBACK
} TdcDiagTransferPath;

typedef enum TdcDiagSyncPath {
    TDC_DIAG_SYNC_UNKNOWN = 0,
    TDC_DIAG_SYNC_CPU_COMPLETE,
    TDC_DIAG_SYNC_EXPLICIT_TIMELINE,
    TDC_DIAG_SYNC_IMPLICIT_FENCE_BRIDGE
} TdcDiagSyncPath;

typedef enum TdcDiagPreviewPath {
    TDC_DIAG_PREVIEW_UNKNOWN = 0,
    TDC_DIAG_PREVIEW_SUSPENDED,
    TDC_DIAG_PREVIEW_DMABUF,
    TDC_DIAG_PREVIEW_GL,
    TDC_DIAG_PREVIEW_MEMORY
} TdcDiagPreviewPath;

typedef enum TdcDiagVideoFormat {
    TDC_DIAG_VIDEO_UNKNOWN = 0,
    TDC_DIAG_VIDEO_NV12,
    TDC_DIAG_VIDEO_I420,
    TDC_DIAG_VIDEO_BGRA,
    TDC_DIAG_VIDEO_YUY2
} TdcDiagVideoFormat;

typedef enum TdcDiagAudioFormat {
    TDC_DIAG_AUDIO_UNKNOWN = 0,
    TDC_DIAG_AUDIO_S16_LE,
    TDC_DIAG_AUDIO_F32_LE
} TdcDiagAudioFormat;

typedef enum TdcFallbackReason {
    TDC_FALLBACK_NONE = 0,
    TDC_FALLBACK_UNSUPPORTED,
    TDC_FALLBACK_FORMAT,
    TDC_FALLBACK_MODIFIER,
    TDC_FALLBACK_SYNC,
    TDC_FALLBACK_SURFACE_EXHAUSTION,
    TDC_FALLBACK_DRIVER,
    TDC_FALLBACK_SOFTWARE,
    TDC_FALLBACK_DOWNSCALE,
    TDC_FALLBACK_NEGOTIATION
} TdcFallbackReason;

typedef struct TdcDiagnosticPaths {
    TdcDiagDecodePath decode;
    TdcDiagRenderPath renderer;
    TdcDiagTransferPath decode_transfer;
    TdcDiagTransferPath camera_transfer;
    TdcDiagSyncPath camera_sync;
    TdcDiagPreviewPath preview;
    TdcFallbackReason decode_fallback;
    TdcFallbackReason render_fallback;
    TdcFallbackReason output_fallback;
} TdcDiagnosticPaths;

typedef struct TdcStageMetrics {
    TdcMetricU64 samples;
    TdcMetricDouble mean_us;
    TdcMetricDouble p50_us;
    TdcMetricDouble p95_us;
    TdcMetricDouble maximum_us;
    TdcMetricDouble rate_hz;
    TdcMetricU64 dropped;
    TdcMetricU64 errors;
} TdcStageMetrics;

typedef struct TdcVideoMeasurements {
    TdcMetricSize source_size;
    TdcMetricSize output_size;
    TdcMetricDouble source_fps;
    TdcMetricDouble presentation_fps;
    TdcMetricDouble output_fps;
    TdcMetricU64 heartbeat_age_us;
    TdcMetricU64 content_age_us;
    TdcMetricU64 target_playout_delay_us;
    TdcMetricU64 decoded_queue_depth;
    TdcMetricU64 decoded_frame_drops;
    TdcMetricU64 keyframe_resyncs;
    TdcMetricU64 repeated_frames;
    TdcMetricU64 slate_frames;
} TdcVideoMeasurements;

typedef struct TdcAudioMeasurements {
    TdcMetricBool has_pcm;
    TdcMetricDouble pre_mute_peak_dbfs;
    TdcMetricU64 pcm_age_us;
    TdcMetricU64 ring_fill_frames;
    TdcMetricU64 graph_delay_us;
    TdcMetricU64 resampler_delay_us;
    TdcMetricU64 underruns;
    TdcMetricU64 intentional_silence_frames;
    TdcMetricI64 initial_av_offset_us;
    TdcMetricI64 current_av_offset_us;
    TdcMetricDouble drift_ppm;
    TdcMetricDouble compensation_ppm;
} TdcAudioMeasurements;

typedef struct TdcDiagnosticMeasurements {
    TdcDiagnosticPaths paths;
    TdcVideoMeasurements video;
    TdcAudioMeasurements audio;
    TdcStageMetrics stages[TDC_STAGE_COUNT];
} TdcDiagnosticMeasurements;

typedef struct TdcReceiverEvidence {
    TdcMetricBool node_opened;
    TdcMetricBool format_negotiated;
    TdcMetricBool buffers_received;
    TdcMetricBool stopped_slate_verified;
    TdcMetricBool live_video_verified;
    TdcMetricBool pcm_verified;
    TdcMetricBool mute_silence_verified;
    TdcMetricBool stopped_silence_verified;
    TdcMetricU64 buffers_received_count;
    TdcMetricU64 duration_us;
} TdcReceiverEvidence;

typedef struct TdcReceiverTestResult {
    TdcTestToken token;
    TdcOutputKind output;
    TdcReceiverTestState state;
    TdcEvidenceTier evidence_tier;
    TdcReceiverEvidence evidence;
    TdcError error;
} TdcReceiverTestResult;

typedef enum TdcLogLevel {
    TDC_LOG_DEBUG = 0,
    TDC_LOG_INFO,
    TDC_LOG_WARNING,
    TDC_LOG_ERROR
} TdcLogLevel;

typedef enum TdcDiagnosticCode {
    TDC_DIAG_OPERATION_STARTED = 0,
    TDC_DIAG_OPERATION_COMPLETED,
    TDC_DIAG_OPERATION_CANCELED,
    TDC_DIAG_OPERATION_FAILED,
    TDC_DIAG_STALE_COMPLETION,
    TDC_DIAG_STATE_CHANGED,
    TDC_DIAG_FALLBACK,
    TDC_DIAG_RECONNECT,
    TDC_DIAG_KEYFRAME_RESYNC,
    TDC_DIAG_FORMAT_CHANGED,
    TDC_DIAG_PRIVACY_GATE,
    TDC_DIAG_CONFIG_PROTECTED
} TdcDiagnosticCode;

/* Local log entries carry typed codes and bounded numeric context only. */
typedef struct TdcDiagnosticEntry {
    uint64_t sequence;
    uint64_t monotonic_us;
    TdcLogLevel level;
    TdcDiagnosticStage stage;
    TdcDiagnosticCode code;
    TdcError error;
    TdcOperationKind operation;
} TdcDiagnosticEntry;

typedef struct TdcDiagnosticLog {
    size_t first;
    size_t count;
    uint64_t next_sequence;
    uint64_t discarded;
    TdcDiagnosticEntry entries[TDC_MAX_DIAGNOSTIC_LOG];
} TdcDiagnosticLog;

typedef struct TdcDiagnostics {
    TdcRevision revision;
    uint64_t sampled_at_us;
    TdcDiagnosticMeasurements measurements;
    TdcReceiverTestResult camera_test;
    TdcReceiverTestResult mic_test;
    TdcDiagnosticLog log;
    bool timing_trace_enabled;
    TdcMetricU64 timing_trace_rows;
} TdcDiagnostics;

/* The export schema deliberately has no identity, endpoint, path,
 * free-form text, operation token, node ID or absolute timestamp field.
 */
typedef struct TdcExportTestSummary {
    TdcReceiverTestState state;
    TdcEvidenceTier evidence_tier;
    TdcReceiverEvidence evidence;
    TdcError error;
} TdcExportTestSummary;

typedef struct TdcExportLogEntry {
    TdcLogLevel level;
    TdcDiagnosticStage stage;
    TdcDiagnosticCode code;
    TdcError error;
} TdcExportLogEntry;

typedef struct TdcRedactedDiagnostics {
    uint32_t schema_version;
    TdcDiagnosticMeasurements measurements;
    TdcExportTestSummary camera_test;
    TdcExportTestSummary mic_test;
    size_t log_count;
    TdcExportLogEntry log[TDC_MAX_DIAGNOSTIC_LOG];
} TdcRedactedDiagnostics;

void tdc_diagnostics_defaults(TdcDiagnostics *out_diagnostics);

TdcError tdc_diagnostics_append(TdcDiagnosticLog *log,
                                const TdcDiagnosticEntry *entry);

TdcError tdc_diagnostics_measurements_validate(
    const TdcDiagnosticMeasurements *measurements);

/* Pure allowlist projection and serialization. Reject invalid enum values
 * and non-finite measurements. Never serialize source struct memory.
 */
TdcError tdc_redaction_build(const TdcDiagnostics *diagnostics,
                              TdcRedactedDiagnostics *out_export);

TdcError tdc_redaction_encode(const TdcRedactedDiagnostics *redacted,
                               char output[],
                               size_t capacity,
                               size_t *out_length);

#endif
