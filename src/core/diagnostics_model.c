#include "tdc/diagnostics.h"

#include <math.h>
#include <string.h>

static bool measurement_state_valid(TdcMeasurementState state)
{
    return (unsigned)state <= (unsigned)TDC_MEASUREMENT_VALUE;
}

static bool metric_double_valid(const TdcMetricDouble *metric,
                                bool allow_negative)
{
    if (!measurement_state_valid(metric->state)) {
        return false;
    }

    if (metric->state != TDC_MEASUREMENT_VALUE) {
        return true;
    }

    return isfinite(metric->value)
        && (allow_negative || metric->value >= 0.0);
}

static bool metric_size_valid(const TdcMetricSize *metric)
{
    return measurement_state_valid(metric->state)
        && (metric->state != TDC_MEASUREMENT_VALUE
            || (metric->value.width != 0u
                && metric->value.height != 0u));
}

static bool metric_ordered(const TdcMetricDouble *lower,
                           const TdcMetricDouble *upper)
{
    return lower->state != TDC_MEASUREMENT_VALUE
        || upper->state != TDC_MEASUREMENT_VALUE
        || lower->value <= upper->value;
}

static bool paths_valid(const TdcDiagnosticPaths *paths)
{
    return (unsigned)paths->decode
               <= (unsigned)TDC_DIAG_DECODE_VULKAN_VIDEO
        && (unsigned)paths->renderer
               <= (unsigned)TDC_DIAG_RENDER_OPENGL_EGL
        && (unsigned)paths->decode_transfer
               <= (unsigned)TDC_DIAG_TRANSFER_GPU_READBACK
        && (unsigned)paths->camera_transfer
               <= (unsigned)TDC_DIAG_TRANSFER_GPU_READBACK
        && (unsigned)paths->camera_sync
               <= (unsigned)TDC_DIAG_SYNC_IMPLICIT_FENCE_BRIDGE
        && (unsigned)paths->preview
               <= (unsigned)TDC_DIAG_PREVIEW_MEMORY
        && (unsigned)paths->decode_fallback
               <= (unsigned)TDC_FALLBACK_NEGOTIATION
        && (unsigned)paths->render_fallback
               <= (unsigned)TDC_FALLBACK_NEGOTIATION
        && (unsigned)paths->output_fallback
               <= (unsigned)TDC_FALLBACK_NEGOTIATION;
}

static bool video_valid(const TdcVideoMeasurements *video)
{
    return metric_size_valid(&video->source_size)
        && metric_size_valid(&video->output_size)
        && metric_double_valid(&video->source_fps, false)
        && metric_double_valid(&video->presentation_fps, false)
        && metric_double_valid(&video->output_fps, false)
        && measurement_state_valid(video->heartbeat_age_us.state)
        && measurement_state_valid(video->content_age_us.state)
        && measurement_state_valid(video->target_playout_delay_us.state)
        && measurement_state_valid(video->decoded_queue_depth.state)
        && measurement_state_valid(video->decoded_frame_drops.state)
        && measurement_state_valid(video->keyframe_resyncs.state)
        && measurement_state_valid(video->repeated_frames.state)
        && measurement_state_valid(video->slate_frames.state);
}

static bool audio_valid(const TdcAudioMeasurements *audio)
{
    return measurement_state_valid(audio->has_pcm.state)
        && metric_double_valid(&audio->pre_mute_peak_dbfs, true)
        && measurement_state_valid(audio->pcm_age_us.state)
        && measurement_state_valid(audio->ring_fill_frames.state)
        && measurement_state_valid(audio->graph_delay_us.state)
        && measurement_state_valid(audio->resampler_delay_us.state)
        && measurement_state_valid(audio->underruns.state)
        && measurement_state_valid(audio->intentional_silence_frames.state)
        && measurement_state_valid(audio->initial_av_offset_us.state)
        && measurement_state_valid(audio->current_av_offset_us.state)
        && metric_double_valid(&audio->drift_ppm, true)
        && metric_double_valid(&audio->compensation_ppm, true);
}

static bool stage_valid(const TdcStageMetrics *stage)
{
    return measurement_state_valid(stage->samples.state)
        && metric_double_valid(&stage->mean_us, false)
        && metric_double_valid(&stage->p50_us, false)
        && metric_double_valid(&stage->p95_us, false)
        && metric_double_valid(&stage->maximum_us, false)
        && metric_double_valid(&stage->rate_hz, false)
        && measurement_state_valid(stage->dropped.state)
        && measurement_state_valid(stage->errors.state)
        && metric_ordered(&stage->p50_us, &stage->p95_us)
        && metric_ordered(&stage->p50_us, &stage->maximum_us)
        && metric_ordered(&stage->p95_us, &stage->maximum_us)
        && metric_ordered(&stage->mean_us, &stage->maximum_us);
}

static bool diagnostic_entry_valid(const TdcDiagnosticEntry *entry)
{
    return (unsigned)entry->level <= (unsigned)TDC_LOG_ERROR
        && (unsigned)entry->stage < (unsigned)TDC_STAGE_COUNT
        && (unsigned)entry->code <= (unsigned)TDC_DIAG_CONFIG_PROTECTED
        && (unsigned)entry->error <= (unsigned)TDC_ERR_INTERNAL
        && (unsigned)entry->operation < (unsigned)TDC_OP_COUNT;
}

static void receiver_defaults(TdcReceiverTestResult *test,
                              TdcOutputKind output)
{
    TdcReceiverEvidence *evidence = &test->evidence;

    test->token.tested_node_id = TDC_NODE_ID_INVALID;
    test->output = output;
    test->state = TDC_TEST_NOT_REQUESTED;
    test->evidence_tier = TDC_EVIDENCE_NONE;
    test->error = TDC_OK;

    evidence->node_opened.state = TDC_MEASUREMENT_NOT_REQUESTED;
    evidence->format_negotiated.state = TDC_MEASUREMENT_NOT_REQUESTED;
    evidence->buffers_received.state = TDC_MEASUREMENT_NOT_REQUESTED;
    evidence->stopped_slate_verified.state = TDC_MEASUREMENT_NOT_REQUESTED;
    evidence->live_video_verified.state = TDC_MEASUREMENT_NOT_REQUESTED;
    evidence->pcm_verified.state = TDC_MEASUREMENT_NOT_REQUESTED;
    evidence->mute_silence_verified.state = TDC_MEASUREMENT_NOT_REQUESTED;
    evidence->stopped_silence_verified.state =
        TDC_MEASUREMENT_NOT_REQUESTED;
    evidence->buffers_received_count.state =
        TDC_MEASUREMENT_NOT_REQUESTED;
    evidence->duration_us.state = TDC_MEASUREMENT_NOT_REQUESTED;
}

void tdc_diagnostics_defaults(TdcDiagnostics *out_diagnostics)
{
    TdcDiagnosticMeasurements *measurements;
    TdcVideoMeasurements *video;
    TdcAudioMeasurements *audio;
    size_t i;

    if (out_diagnostics == NULL) {
        return;
    }

    memset(out_diagnostics, 0, sizeof(*out_diagnostics));
    measurements = &out_diagnostics->measurements;
    video = &measurements->video;
    audio = &measurements->audio;

    measurements->paths.decode = TDC_DIAG_DECODE_UNKNOWN;
    measurements->paths.renderer = TDC_DIAG_RENDER_UNKNOWN;
    measurements->paths.decode_transfer = TDC_DIAG_TRANSFER_UNKNOWN;
    measurements->paths.camera_transfer = TDC_DIAG_TRANSFER_UNKNOWN;
    measurements->paths.camera_sync = TDC_DIAG_SYNC_UNKNOWN;
    measurements->paths.preview = TDC_DIAG_PREVIEW_UNKNOWN;

    video->source_size.state = TDC_MEASUREMENT_NOT_MEASURED;
    video->output_size.state = TDC_MEASUREMENT_NOT_MEASURED;
    video->source_fps.state = TDC_MEASUREMENT_NOT_MEASURED;
    video->presentation_fps.state = TDC_MEASUREMENT_NOT_MEASURED;
    video->output_fps.state = TDC_MEASUREMENT_NOT_MEASURED;
    video->heartbeat_age_us.state = TDC_MEASUREMENT_NOT_MEASURED;
    video->content_age_us.state = TDC_MEASUREMENT_NOT_MEASURED;
    video->target_playout_delay_us.state = TDC_MEASUREMENT_NOT_MEASURED;
    video->decoded_queue_depth.state = TDC_MEASUREMENT_NOT_MEASURED;
    video->decoded_frame_drops.state = TDC_MEASUREMENT_NOT_MEASURED;
    video->keyframe_resyncs.state = TDC_MEASUREMENT_NOT_MEASURED;
    video->repeated_frames.state = TDC_MEASUREMENT_NOT_MEASURED;
    video->slate_frames.state = TDC_MEASUREMENT_NOT_MEASURED;

    audio->has_pcm.state = TDC_MEASUREMENT_NOT_MEASURED;
    audio->pre_mute_peak_dbfs.state = TDC_MEASUREMENT_NOT_MEASURED;
    audio->pcm_age_us.state = TDC_MEASUREMENT_NOT_MEASURED;
    audio->ring_fill_frames.state = TDC_MEASUREMENT_NOT_MEASURED;
    audio->graph_delay_us.state = TDC_MEASUREMENT_NOT_MEASURED;
    audio->resampler_delay_us.state = TDC_MEASUREMENT_NOT_MEASURED;
    audio->underruns.state = TDC_MEASUREMENT_NOT_MEASURED;
    audio->intentional_silence_frames.state =
        TDC_MEASUREMENT_NOT_MEASURED;
    audio->initial_av_offset_us.state = TDC_MEASUREMENT_NOT_MEASURED;
    audio->current_av_offset_us.state = TDC_MEASUREMENT_NOT_MEASURED;
    audio->drift_ppm.state = TDC_MEASUREMENT_NOT_MEASURED;
    audio->compensation_ppm.state = TDC_MEASUREMENT_NOT_MEASURED;

    for (i = 0u; i < (size_t)TDC_STAGE_COUNT; ++i) {
        TdcStageMetrics *stage = &measurements->stages[i];

        stage->samples.state = TDC_MEASUREMENT_NOT_MEASURED;
        stage->mean_us.state = TDC_MEASUREMENT_NOT_MEASURED;
        stage->p50_us.state = TDC_MEASUREMENT_NOT_MEASURED;
        stage->p95_us.state = TDC_MEASUREMENT_NOT_MEASURED;
        stage->maximum_us.state = TDC_MEASUREMENT_NOT_MEASURED;
        stage->rate_hz.state = TDC_MEASUREMENT_NOT_MEASURED;
        stage->dropped.state = TDC_MEASUREMENT_NOT_MEASURED;
        stage->errors.state = TDC_MEASUREMENT_NOT_MEASURED;
    }

    receiver_defaults(&out_diagnostics->camera_test, TDC_OUTPUT_CAMERA);
    receiver_defaults(&out_diagnostics->mic_test, TDC_OUTPUT_MICROPHONE);

    out_diagnostics->log.next_sequence = UINT64_C(1);
    out_diagnostics->timing_trace_rows.state =
        TDC_MEASUREMENT_NOT_REQUESTED;
}

TdcError tdc_diagnostics_append(TdcDiagnosticLog *log,
                                const TdcDiagnosticEntry *entry)
{
    TdcDiagnosticEntry candidate;
    uint64_t next;
    uint64_t previous = 0u;
    size_t i;
    size_t insertion;

    if (log == NULL || entry == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    if (log->first >= TDC_MAX_DIAGNOSTIC_LOG
        || log->count > TDC_MAX_DIAGNOSTIC_LOG) {
        return TDC_ERR_INVALID_STATE;
    }

    candidate = *entry;
    if (!diagnostic_entry_valid(&candidate)) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    for (i = 0u; i < log->count; ++i) {
        size_t index = (log->first + i) % TDC_MAX_DIAGNOSTIC_LOG;
        const TdcDiagnosticEntry *existing = &log->entries[index];

        if (!diagnostic_entry_valid(existing)
            || existing->sequence == 0u
            || existing->sequence <= previous) {
            return TDC_ERR_INVALID_STATE;
        }

        previous = existing->sequence;
    }

    next = log->next_sequence;
    if (next == 0u) {
        if (log->count != 0u || log->discarded != 0u) {
            return TDC_ERR_INVALID_STATE;
        }
        next = UINT64_C(1);
    }

    if (next <= previous) {
        return TDC_ERR_INVALID_STATE;
    }

    /* Zero requests automatic sequence allocation. */
    if (candidate.sequence == 0u) {
        candidate.sequence = next;
    } else if (candidate.sequence < next) {
        return TDC_ERR_STALE;
    }

    if (candidate.sequence == UINT64_MAX
        || (log->count == TDC_MAX_DIAGNOSTIC_LOG
            && log->discarded == UINT64_MAX)) {
        return TDC_ERR_CAPACITY;
    }

    if (log->count == TDC_MAX_DIAGNOSTIC_LOG) {
        insertion = log->first;
        log->first = (log->first + 1u) % TDC_MAX_DIAGNOSTIC_LOG;
        ++log->discarded;
    } else {
        insertion = (log->first + log->count) % TDC_MAX_DIAGNOSTIC_LOG;
        ++log->count;
    }

    log->entries[insertion] = candidate;
    log->next_sequence = candidate.sequence + UINT64_C(1);

    return TDC_OK;
}

TdcError tdc_diagnostics_measurements_validate(
    const TdcDiagnosticMeasurements *measurements)
{
    size_t i;

    if (measurements == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    if (!paths_valid(&measurements->paths)) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    if (!video_valid(&measurements->video)
        || !audio_valid(&measurements->audio)) {
        return TDC_ERR_OUT_OF_RANGE;
    }

    for (i = 0u; i < (size_t)TDC_STAGE_COUNT; ++i) {
        if (!stage_valid(&measurements->stages[i])) {
            return TDC_ERR_OUT_OF_RANGE;
        }
    }

    return TDC_OK;
}
