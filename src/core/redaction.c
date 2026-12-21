#include "tdc/diagnostics.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* The frozen TdcError enum represents a short output buffer with
 * TDC_ERR_TRUNCATED.
 */
#define TDC_ERR_BUFFER_TOO_SMALL TDC_ERR_TRUNCATED

/* These lists define the complete allowlist of exportable metrics. */
#define VIDEO_FIELDS(M) \
    M(size, source_size) \
    M(size, output_size) \
    M(real, source_fps) \
    M(real, presentation_fps) \
    M(real, output_fps) \
    M(u64, heartbeat_age_us) \
    M(u64, content_age_us) \
    M(u64, target_playout_delay_us) \
    M(u64, decoded_queue_depth) \
    M(u64, decoded_frame_drops) \
    M(u64, keyframe_resyncs) \
    M(u64, repeated_frames) \
    M(u64, slate_frames)

#define AUDIO_FIELDS(M) \
    M(boolean, has_pcm) \
    M(real, pre_mute_peak_dbfs) \
    M(u64, pcm_age_us) \
    M(u64, ring_fill_frames) \
    M(u64, graph_delay_us) \
    M(u64, resampler_delay_us) \
    M(u64, underruns) \
    M(u64, intentional_silence_frames) \
    M(i64, initial_av_offset_us) \
    M(i64, current_av_offset_us) \
    M(real, drift_ppm) \
    M(real, compensation_ppm)

#define STAGE_FIELDS(M) \
    M(u64, samples) \
    M(real, mean_us) \
    M(real, p50_us) \
    M(real, p95_us) \
    M(real, maximum_us) \
    M(real, rate_hz) \
    M(u64, dropped) \
    M(u64, errors)

#define EVIDENCE_FIELDS(M) \
    M(boolean, node_opened) \
    M(boolean, format_negotiated) \
    M(boolean, buffers_received) \
    M(boolean, stopped_slate_verified) \
    M(boolean, live_video_verified) \
    M(boolean, pcm_verified) \
    M(boolean, mute_silence_verified) \
    M(boolean, stopped_silence_verified) \
    M(u64, buffers_received_count) \
    M(u64, duration_us)

typedef struct ReportWriter {
    char *output;
    size_t capacity;
    size_t length;
    TdcError error;
} ReportWriter;

static const char *const measurement_names[] = {
    "Unknown",
    "NotMeasured",
    "NotRequested",
    "Unavailable",
    "Value"
};

static const char *const decode_names[] = {
    "Unknown",
    "CPU",
    "VAAPI",
    "VulkanVideo"
};

static const char *const renderer_names[] = {
    "Unknown",
    "CPU",
    "Vulkan",
    "OpenGL_EGL"
};

static const char *const transfer_names[] = {
    "Unknown",
    "CPU",
    "MemFD",
    "DMABUF",
    "GPUReadback"
};

static const char *const sync_names[] = {
    "Unknown",
    "CPUComplete",
    "ExplicitTimeline",
    "ImplicitFenceBridge"
};

static const char *const preview_names[] = {
    "Unknown",
    "Suspended",
    "DMABUF",
    "GL",
    "Memory"
};

static const char *const fallback_names[] = {
    "None",
    "Unsupported",
    "Format",
    "Modifier",
    "Sync",
    "SurfaceExhaustion",
    "Driver",
    "Software",
    "Downscale",
    "Negotiation"
};

static const char *const stage_names[] = {
    "ADB",
    "Discovery",
    "Pairing",
    "Export",
    "VideoReceive",
    "Decode",
    "Pacing",
    "Composition",
    "Preview",
    "CameraOutput",
    "AudioIngest",
    "AudioResample",
    "MicOutput",
    "V4L2",
    "ReceiverTest",
    "Config"
};

static const char *const test_state_names[] = {
    "NotRequested",
    "Running",
    "Passed",
    "Failed",
    "Inconclusive",
    "Canceled"
};

static const char *const evidence_tier_names[] = {
    "None",
    "Synthetic",
    "Component",
    "LocalReceiver",
    "ExternalApp"
};

static const char *const level_names[] = {
    "Debug",
    "Info",
    "Warning",
    "Error"
};

static const char *const diagnostic_code_names[] = {
    "OperationStarted",
    "OperationCompleted",
    "OperationCanceled",
    "OperationFailed",
    "StaleCompletion",
    "StateChanged",
    "Fallback",
    "Reconnect",
    "KeyframeResync",
    "FormatChanged",
    "PrivacyGate",
    "ConfigProtected"
};

#define ERROR_NAME(name) [TDC_ERR_##name] = #name

static const char *const error_names[] = {
    [TDC_OK] = "OK",
    ERROR_NAME(INVALID_ARGUMENT),
    ERROR_NAME(INVALID_STATE),
    ERROR_NAME(INVALID_UTF8),
    ERROR_NAME(OUT_OF_RANGE),
    ERROR_NAME(CAPACITY),
    ERROR_NAME(TRUNCATED),
    ERROR_NAME(MALFORMED),
    ERROR_NAME(UNSUPPORTED),
    ERROR_NAME(NOT_FOUND),
    ERROR_NAME(AMBIGUOUS),
    ERROR_NAME(BUSY),
    ERROR_NAME(STALE),
    ERROR_NAME(CANCELED),
    ERROR_NAME(TIMEOUT),
    ERROR_NAME(NO_MEMORY),
    ERROR_NAME(IO),
    ERROR_NAME(PERMISSION),
    ERROR_NAME(DEPENDENCY),
    ERROR_NAME(ADB_MISSING),
    ERROR_NAME(ADB_CONFLICT),
    ERROR_NAME(ADB_PROTOCOL),
    ERROR_NAME(ADB_UNAVAILABLE),
    ERROR_NAME(DEVICE_NOT_SELECTED),
    ERROR_NAME(DEVICE_UNAUTHORIZED),
    ERROR_NAME(DEVICE_OFFLINE),
    ERROR_NAME(DEVICE_NO_PERMISSIONS),
    ERROR_NAME(DEVICE_DISCONNECTED),
    ERROR_NAME(IDENTITY_MISMATCH),
    ERROR_NAME(ENDPOINT_EXPIRED),
    ERROR_NAME(PAIR_FAILED),
    ERROR_NAME(CONNECT_FAILED),
    ERROR_NAME(PROBE_FAILED),
    ERROR_NAME(INVALID_PROFILE),
    ERROR_NAME(PHYSICAL_CAMERA_UNAVAILABLE),
    ERROR_NAME(PHYSICAL_CAMERA_UNCONFIRMED),
    ERROR_NAME(SERVER_UNAVAILABLE),
    ERROR_NAME(SERVER_MISMATCH),
    ERROR_NAME(LAUNCH_FAILED),
    ERROR_NAME(EXPORT_PROTOCOL),
    ERROR_NAME(FIRST_FRAME_TIMEOUT),
    ERROR_NAME(CONTENT_STALE),
    ERROR_NAME(DECODE),
    ERROR_NAME(RENDER),
    ERROR_NAME(FORMAT),
    ERROR_NAME(PIPEWIRE),
    ERROR_NAME(V4L2),
    ERROR_NAME(CONFIG_CORRUPT),
    ERROR_NAME(CONFIG_FUTURE),
    ERROR_NAME(CONFIG_MIGRATION),
    ERROR_NAME(CONFIG_READ_ONLY),
    ERROR_NAME(INTERNAL)
};

#undef ERROR_NAME

#define ARRAY_COUNT(array) (sizeof(array) / sizeof((array)[0]))

_Static_assert(ARRAY_COUNT(measurement_names)
               == (size_t)TDC_MEASUREMENT_VALUE + 1u,
               "Measurement state table mismatch");
_Static_assert(ARRAY_COUNT(decode_names)
               == (size_t)TDC_DIAG_DECODE_VULKAN_VIDEO + 1u,
               "Decode table mismatch");
_Static_assert(ARRAY_COUNT(renderer_names)
               == (size_t)TDC_DIAG_RENDER_OPENGL_EGL + 1u,
               "Renderer table mismatch");
_Static_assert(ARRAY_COUNT(transfer_names)
               == (size_t)TDC_DIAG_TRANSFER_GPU_READBACK + 1u,
               "Transfer table mismatch");
_Static_assert(ARRAY_COUNT(sync_names)
               == (size_t)TDC_DIAG_SYNC_IMPLICIT_FENCE_BRIDGE + 1u,
               "Sync table mismatch");
_Static_assert(ARRAY_COUNT(preview_names)
               == (size_t)TDC_DIAG_PREVIEW_MEMORY + 1u,
               "Preview table mismatch");
_Static_assert(ARRAY_COUNT(fallback_names)
               == (size_t)TDC_FALLBACK_NEGOTIATION + 1u,
               "Fallback table mismatch");
_Static_assert(ARRAY_COUNT(stage_names) == (size_t)TDC_STAGE_COUNT,
               "Diagnostic stage table mismatch");
_Static_assert(ARRAY_COUNT(test_state_names)
               == (size_t)TDC_TEST_CANCELED + 1u,
               "Test state table mismatch");
_Static_assert(ARRAY_COUNT(evidence_tier_names)
               == (size_t)TDC_EVIDENCE_EXTERNAL_APP + 1u,
               "Evidence tier table mismatch");
_Static_assert(ARRAY_COUNT(level_names) == (size_t)TDC_LOG_ERROR + 1u,
               "Log level table mismatch");
_Static_assert(ARRAY_COUNT(diagnostic_code_names)
               == (size_t)TDC_DIAG_CONFIG_PROTECTED + 1u,
               "Diagnostic code table mismatch");
_Static_assert(ARRAY_COUNT(error_names) == (size_t)TDC_ERR_INTERNAL + 1u,
               "Error table mismatch");

static bool valid_error(TdcError error)
{
    return (unsigned)error <= (unsigned)TDC_ERR_INTERNAL
        && error_names[(size_t)error] != NULL;
}

static bool valid_evidence(const TdcReceiverEvidence *evidence)
{
#define CHECK_EVIDENCE(type, field) \
    if ((unsigned)evidence->field.state \
        > (unsigned)TDC_MEASUREMENT_VALUE) { \
        return false; \
    }

    EVIDENCE_FIELDS(CHECK_EVIDENCE)

#undef CHECK_EVIDENCE

    return true;
}

static bool valid_test(TdcReceiverTestState state,
                       TdcEvidenceTier tier,
                       const TdcReceiverEvidence *evidence,
                       TdcError error)
{
    return (unsigned)state <= (unsigned)TDC_TEST_CANCELED
        && (unsigned)tier <= (unsigned)TDC_EVIDENCE_EXTERNAL_APP
        && valid_error(error)
        && valid_evidence(evidence);
}

static bool valid_log_fields(TdcLogLevel level,
                             TdcDiagnosticStage stage,
                             TdcDiagnosticCode code,
                             TdcError error)
{
    return (unsigned)level <= (unsigned)TDC_LOG_ERROR
        && (unsigned)stage < (unsigned)TDC_STAGE_COUNT
        && (unsigned)code <= (unsigned)TDC_DIAG_CONFIG_PROTECTED
        && valid_error(error);
}

/* Inactive numeric slots remain cleared throughout the projection. */
#define PROJECT_METRIC(type, field) \
    do { \
        dst->field.state = src->field.state; \
        if (src->field.state == TDC_MEASUREMENT_VALUE) { \
            dst->field.value = src->field.value; \
        } \
    } while (0);

static void project_video(const TdcVideoMeasurements *src,
                          TdcVideoMeasurements *dst)
{
    VIDEO_FIELDS(PROJECT_METRIC)
}

static void project_audio(const TdcAudioMeasurements *src,
                          TdcAudioMeasurements *dst)
{
    AUDIO_FIELDS(PROJECT_METRIC)
}

static void project_stage(const TdcStageMetrics *src,
                          TdcStageMetrics *dst)
{
    STAGE_FIELDS(PROJECT_METRIC)
}

static void project_evidence(const TdcReceiverEvidence *src,
                             TdcReceiverEvidence *dst)
{
    EVIDENCE_FIELDS(PROJECT_METRIC)
}

#undef PROJECT_METRIC

static void project_measurements(
    const TdcDiagnosticMeasurements *source,
    TdcDiagnosticMeasurements *destination)
{
    size_t i;

    destination->paths.decode = source->paths.decode;
    destination->paths.renderer = source->paths.renderer;
    destination->paths.decode_transfer = source->paths.decode_transfer;
    destination->paths.camera_transfer = source->paths.camera_transfer;
    destination->paths.camera_sync = source->paths.camera_sync;
    destination->paths.preview = source->paths.preview;
    destination->paths.decode_fallback = source->paths.decode_fallback;
    destination->paths.render_fallback = source->paths.render_fallback;
    destination->paths.output_fallback = source->paths.output_fallback;

    project_video(&source->video, &destination->video);
    project_audio(&source->audio, &destination->audio);

    for (i = 0u; i < (size_t)TDC_STAGE_COUNT; ++i) {
        project_stage(&source->stages[i], &destination->stages[i]);
    }
}

static TdcError project_test(const TdcReceiverTestResult *source,
                             TdcExportTestSummary *destination)
{
    if ((unsigned)source->output > (unsigned)TDC_OUTPUT_V4L2
        || !valid_test(source->state, source->evidence_tier,
                       &source->evidence, source->error)) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    destination->state = source->state;
    destination->evidence_tier = source->evidence_tier;
    destination->error = source->error;
    project_evidence(&source->evidence, &destination->evidence);
    return TDC_OK;
}

TdcError tdc_redaction_build(const TdcDiagnostics *diagnostics,
                              TdcRedactedDiagnostics *out_export)
{
    TdcRedactedDiagnostics result;
    const TdcDiagnosticLog *log;
    TdcError error;
    size_t i;
    uint64_t previous = 0u;

    if (out_export == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    memset(out_export, 0, sizeof(*out_export));
    memset(&result, 0, sizeof(result));

    if (diagnostics == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    error = tdc_diagnostics_measurements_validate(
        &diagnostics->measurements);
    if (error != TDC_OK) {
        return error;
    }

    if ((unsigned)diagnostics->timing_trace_rows.state
        > (unsigned)TDC_MEASUREMENT_VALUE) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    log = &diagnostics->log;
    if (log->count > TDC_MAX_DIAGNOSTIC_LOG
        || log->first >= TDC_MAX_DIAGNOSTIC_LOG) {
        return TDC_ERR_CAPACITY;
    }

    result.schema_version = TDC_DIAGNOSTIC_SCHEMA_VERSION;
    project_measurements(&diagnostics->measurements, &result.measurements);

    error = project_test(&diagnostics->camera_test, &result.camera_test);
    if (error != TDC_OK) {
        return error;
    }

    error = project_test(&diagnostics->mic_test, &result.mic_test);
    if (error != TDC_OK) {
        return error;
    }

    for (i = 0u; i < log->count; ++i) {
        size_t index = (log->first + i) % TDC_MAX_DIAGNOSTIC_LOG;
        const TdcDiagnosticEntry *entry = &log->entries[index];
        TdcExportLogEntry *exported = &result.log[i];

        if (!valid_log_fields(entry->level, entry->stage,
                              entry->code, entry->error)
            || (unsigned)entry->operation >= (unsigned)TDC_OP_COUNT) {
            return TDC_ERR_INVALID_ARGUMENT;
        }

        if (entry->sequence == 0u || entry->sequence <= previous) {
            return TDC_ERR_INVALID_STATE;
        }

        previous = entry->sequence;

        exported->level = entry->level;
        exported->stage = entry->stage;
        exported->code = entry->code;
        exported->error = entry->error;
    }

    if (log->count != 0u && log->next_sequence <= previous) {
        return TDC_ERR_INVALID_STATE;
    }

    result.log_count = log->count;
    *out_export = result;
    return TDC_OK;
}

static TdcError validate_export(const TdcRedactedDiagnostics *redacted)
{
    TdcError error;
    size_t i;

    if (redacted->schema_version != TDC_DIAGNOSTIC_SCHEMA_VERSION) {
        return TDC_ERR_UNSUPPORTED;
    }

    if (redacted->log_count > TDC_MAX_DIAGNOSTIC_LOG) {
        return TDC_ERR_CAPACITY;
    }

    error = tdc_diagnostics_measurements_validate(
        &redacted->measurements);
    if (error != TDC_OK) {
        return error;
    }

    if (!valid_test(redacted->camera_test.state,
                    redacted->camera_test.evidence_tier,
                    &redacted->camera_test.evidence,
                    redacted->camera_test.error)
        || !valid_test(redacted->mic_test.state,
                       redacted->mic_test.evidence_tier,
                       &redacted->mic_test.evidence,
                       redacted->mic_test.error)) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    for (i = 0u; i < redacted->log_count; ++i) {
        const TdcExportLogEntry *entry = &redacted->log[i];

        if (!valid_log_fields(entry->level, entry->stage,
                              entry->code, entry->error)) {
            return TDC_ERR_INVALID_ARGUMENT;
        }
    }

    return TDC_OK;
}

static void report_bytes(ReportWriter *writer,
                         const char *bytes,
                         size_t length)
{
    size_t available = 0u;
    size_t copied;

    if (writer->error != TDC_OK) {
        return;
    }

    if (length > (size_t)TDC_DIAGNOSTIC_EXPORT_MAX - writer->length) {
        writer->error = TDC_ERR_CAPACITY;
        return;
    }

    if (writer->capacity != 0u
        && writer->length < writer->capacity - 1u) {
        available = writer->capacity - 1u - writer->length;
    }

    copied = length < available ? length : available;

    if (copied != 0u) {
        memcpy(writer->output + writer->length, bytes, copied);
    }

    writer->length += length;
}

static void report_text(ReportWriter *writer, const char *text)
{
    report_bytes(writer, text, strlen(text));
}

static void report_u64(ReportWriter *writer, uint64_t value)
{
    char digits[20] = {0};
    size_t position = sizeof(digits);

    do {
        unsigned digit = (unsigned)(value % UINT64_C(10));

        --position;
        digits[position] = (char)('0' + digit);
        value /= UINT64_C(10);
    } while (value != 0u);

    report_bytes(writer, digits + position, sizeof(digits) - position);
}

static void report_i64(ReportWriter *writer, int64_t value)
{
    uint64_t magnitude = (uint64_t)value;

    if (value < 0) {
        report_text(writer, "-");
        magnitude = UINT64_C(0) - magnitude;
    }

    report_u64(writer, magnitude);
}

static void report_boolean(ReportWriter *writer, bool value)
{
    report_text(writer, value ? "true" : "false");
}

static void report_size(ReportWriter *writer, TdcSize value)
{
    report_u64(writer, value.width);
    report_text(writer, "x");
    report_u64(writer, value.height);
}

static bool decimal_character(char value)
{
    return (value >= '0' && value <= '9')
        || value == '-'
        || value == '+'
        || value == 'e'
        || value == 'E';
}

static void report_real(ReportWriter *writer, double value)
{
    char buffer[DBL_DECIMAL_DIG + 64] = {0};
    char sample[32] = {0};
    const char *separator;
    size_t separator_length;
    size_t i = 0u;
    size_t length;
    int written;
    int sample_length;
    bool emitted_separator = false;

    if (writer->error != TDC_OK) {
        return;
    }

    if (!isfinite(value)) {
        writer->error = TDC_ERR_OUT_OF_RANGE;
        return;
    }

    if (value == 0.0) {
        report_text(writer, "0");
        return;
    }

    written = snprintf(buffer, sizeof(buffer), "%.*g",
                       DBL_DECIMAL_DIG, value);

    if (written < 0 || (size_t)written >= sizeof(buffer)) {
        writer->error = TDC_ERR_FORMAT;
        return;
    }

    /* Discover the current radix without changing process-wide locale. */
    sample_length = snprintf(sample, sizeof(sample), "%.1f", 1.0);
    if (sample_length < 3 || (size_t)sample_length >= sizeof(sample)
        || sample[0] != '1'
        || sample[(size_t)sample_length - 1u] != '0') {
        writer->error = TDC_ERR_FORMAT;
        return;
    }

    separator = sample + 1;
    separator_length = (size_t)sample_length - 2u;
    length = (size_t)written;

    while (i < length) {
        if (!emitted_separator
            && separator_length <= length - i
            && memcmp(buffer + i, separator, separator_length) == 0) {
            report_text(writer, ".");
            i += separator_length;
            emitted_separator = true;
        } else if (decimal_character(buffer[i])) {
            report_bytes(writer, buffer + i, 1u);
            ++i;
        } else {
            writer->error = TDC_ERR_FORMAT;
            return;
        }
    }
}

static void report_named(ReportWriter *writer,
                         const char *key,
                         const char *value)
{
    report_text(writer, key);
    report_text(writer, "=");
    report_text(writer, value);
    report_text(writer, "\n");
}

static void report_paths(ReportWriter *writer,
                         const TdcDiagnosticPaths *paths)
{
    report_text(writer, "\n[paths]\n");

    report_named(writer, "decode",
                 decode_names[(size_t)paths->decode]);
    report_named(writer, "renderer",
                 renderer_names[(size_t)paths->renderer]);
    report_named(writer, "decode_transfer",
                 transfer_names[(size_t)paths->decode_transfer]);
    report_named(writer, "camera_transfer",
                 transfer_names[(size_t)paths->camera_transfer]);
    report_named(writer, "camera_sync",
                 sync_names[(size_t)paths->camera_sync]);
    report_named(writer, "preview",
                 preview_names[(size_t)paths->preview]);
    report_named(writer, "decode_fallback",
                 fallback_names[(size_t)paths->decode_fallback]);
    report_named(writer, "render_fallback",
                 fallback_names[(size_t)paths->render_fallback]);
    report_named(writer, "output_fallback",
                 fallback_names[(size_t)paths->output_fallback]);
}

#define REPORT_METRIC(type, field) \
    do { \
        report_text(writer, #field "="); \
        if (metrics->field.state == TDC_MEASUREMENT_VALUE) { \
            report_##type(writer, metrics->field.value); \
        } else { \
            report_text(writer, \
                        measurement_names[(size_t)metrics->field.state]); \
        } \
        report_text(writer, "\n"); \
    } while (0);

static void report_video(ReportWriter *writer,
                         const TdcVideoMeasurements *metrics)
{
    report_text(writer, "\n[video]\n");
    VIDEO_FIELDS(REPORT_METRIC)
}

static void report_audio(ReportWriter *writer,
                         const TdcAudioMeasurements *metrics)
{
    report_text(writer, "\n[audio]\n");
    AUDIO_FIELDS(REPORT_METRIC)
}

static void report_stage(ReportWriter *writer,
                         size_t index,
                         const TdcStageMetrics *metrics)
{
    report_text(writer, "\n[stage.");
    report_text(writer, stage_names[index]);
    report_text(writer, "]\n");

    STAGE_FIELDS(REPORT_METRIC)
}

static void report_test(ReportWriter *writer,
                        const char *section,
                        const TdcExportTestSummary *test)
{
    const TdcReceiverEvidence *metrics = &test->evidence;

    report_text(writer, "\n[test.");
    report_text(writer, section);
    report_text(writer, "]\n");

    report_named(writer, "state",
                 test_state_names[(size_t)test->state]);
    report_named(writer, "evidence_tier",
                 evidence_tier_names[(size_t)test->evidence_tier]);
    report_named(writer, "error", error_names[(size_t)test->error]);

    EVIDENCE_FIELDS(REPORT_METRIC)
}

#undef REPORT_METRIC

static void report_log(ReportWriter *writer,
                       const TdcRedactedDiagnostics *redacted)
{
    size_t i;

    report_text(writer, "\n[log]\ncount=");
    report_u64(writer, (uint64_t)redacted->log_count);
    report_text(writer, "\n");

    for (i = 0u; i < redacted->log_count; ++i) {
        const TdcExportLogEntry *entry = &redacted->log[i];

        report_text(writer, level_names[(size_t)entry->level]);
        report_text(writer, " ");
        report_text(writer, stage_names[(size_t)entry->stage]);
        report_text(writer, " ");
        report_text(writer, diagnostic_code_names[(size_t)entry->code]);
        report_text(writer, " ");
        report_text(writer, error_names[(size_t)entry->error]);
        report_text(writer, "\n");
    }
}

TdcError tdc_redaction_encode(const TdcRedactedDiagnostics *redacted,
                               char output[],
                               size_t capacity,
                               size_t *out_length)
{
    ReportWriter writer;
    TdcError error;
    size_t i;

    if (out_length == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    *out_length = 0u;

    if (output == NULL && capacity != 0u) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    if (capacity != 0u) {
        output[0] = '\0';
    }

    if (redacted == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    error = validate_export(redacted);
    if (error != TDC_OK) {
        return error;
    }

    memset(&writer, 0, sizeof(writer));
    writer.output = output;
    writer.capacity = capacity;
    writer.error = TDC_OK;

    report_text(&writer, "TuxDroid Capture diagnostics\n");
    report_text(&writer, "schema_version=");
    report_u64(&writer, redacted->schema_version);
    report_text(&writer, "\n");

    report_paths(&writer, &redacted->measurements.paths);
    report_video(&writer, &redacted->measurements.video);
    report_audio(&writer, &redacted->measurements.audio);

    for (i = 0u; i < (size_t)TDC_STAGE_COUNT; ++i) {
        report_stage(&writer, i, &redacted->measurements.stages[i]);
    }

    report_test(&writer, "camera", &redacted->camera_test);
    report_test(&writer, "microphone", &redacted->mic_test);
    report_log(&writer, redacted);

    if (writer.error != TDC_OK) {
        if (capacity != 0u) {
            output[0] = '\0';
        }
        return writer.error;
    }

    /* Length always describes the complete report excluding its NUL.
     * A zero-capacity call therefore supports deterministic sizing.
     */
    *out_length = writer.length;

    if (capacity == 0u || writer.length >= capacity) {
        if (capacity != 0u) {
            output[capacity - 1u] = '\0';
        }
        return TDC_ERR_BUFFER_TOO_SMALL;
    }

    output[writer.length] = '\0';
    return TDC_OK;
}

#undef ARRAY_COUNT
#undef VIDEO_FIELDS
#undef AUDIO_FIELDS
#undef STAGE_FIELDS
#undef EVIDENCE_FIELDS
#undef TDC_ERR_BUFFER_TOO_SMALL
