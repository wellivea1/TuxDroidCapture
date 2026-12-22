#include "ui_internal.h"
#include "tdc/diagnostics.h"

#include <math.h>
#include <string.h>

#define DIAGNOSTICS_DATA_KEY "tdc-diagnostics-page"
#define DIAGNOSTICS_LOG_INTERVAL_US INT64_C(200000)

enum {
    DIAG_PATH_DECODE,
    DIAG_PATH_RENDER,
    DIAG_PATH_PREVIEW,
    DIAG_PATH_DECODE_TRANSFER,
    DIAG_PATH_CAMERA_TRANSFER,
    DIAG_PATH_CAMERA_SYNC,
    DIAG_PATH_DECODE_FALLBACK,
    DIAG_PATH_RENDER_FALLBACK,
    DIAG_PATH_OUTPUT_FALLBACK,
    DIAG_PATH_COUNT
};

enum {
    DIAG_COLUMN_STAGE,
    DIAG_COLUMN_SAMPLES,
    DIAG_COLUMN_MEAN,
    DIAG_COLUMN_P50,
    DIAG_COLUMN_P95,
    DIAG_COLUMN_MAX,
    DIAG_COLUMN_RATE,
    DIAG_COLUMN_DROPPED,
    DIAG_COLUMN_ERRORS,
    DIAG_COLUMN_COUNT
};

typedef struct DiagnosticsPage {
    TdcUiApp *app;
    GtkWidget *root;

    GtkLabel *paths[DIAG_PATH_COUNT];
    GtkLabel *summary_source;
    GtkLabel *summary_output;
    GtkLabel *summary_delay;
    GtkLabel *trace_status;
    GtkPaned *paned;
    guint split_source;
    bool split_initialized;

    GtkListBox *table;
    GtkScrolledWindow *table_scroll;
    GtkListBoxRow *rows[TDC_STAGE_COUNT];
    GtkLabel *cells[TDC_STAGE_COUNT][DIAG_COLUMN_COUNT];
    TdcDiagnosticStage focused_stage;
    bool focus_initialized;

    GtkTextView *log_view;
    GtkTextBuffer *log_buffer;
    GtkTextMark *log_end;
    GtkTextTag *warning_tag;
    GtkTextTag *error_tag;
    GtkCheckButton *follow;
    GtkWidget *clear;
    GtkLabel *log_status;
    GtkAdjustment *log_adjustment;
    double last_scroll_value;

    TdcDiagnosticLog displayed_log;
    TdcDiagnosticLog pending_log;
    guint log_source;
    gint64 last_log_update;

    GtkToggleButton *trace;
    GtkWidget *copy;
    GtkWidget *save;
    GCancellable *chooser;
    bool choosing_trace;
    bool trace_enabled;
    bool diagnostics_busy;
    bool updating;
    bool updating_log;
    bool shutting_down;
} DiagnosticsPage;

typedef struct DiagnosticsFileRequest {
    GWeakRef page;
    bool trace;
} DiagnosticsFileRequest;

static const char *const stage_names[TDC_STAGE_COUNT] = {
    [TDC_STAGE_ADB] = "ADB transport",
    [TDC_STAGE_DISCOVERY] = "Wireless discovery",
    [TDC_STAGE_PAIRING] = "Pairing",
    [TDC_STAGE_EXPORT] = "Capture export",
    [TDC_STAGE_VIDEO_RECEIVE] = "Video receive",
    [TDC_STAGE_DECODE] = "Decode",
    [TDC_STAGE_PACING] = "Presentation pacing",
    [TDC_STAGE_COMPOSITION] = "Composition",
    [TDC_STAGE_PREVIEW] = "Preview",
    [TDC_STAGE_CAMERA_OUTPUT] = "PipeWire camera",
    [TDC_STAGE_AUDIO_INGEST] = "Audio ingest",
    [TDC_STAGE_AUDIO_RESAMPLE] = "Audio resampling",
    [TDC_STAGE_MIC_OUTPUT] = "PipeWire microphone",
    [TDC_STAGE_V4L2] = "V4L2 compatibility",
    [TDC_STAGE_RECEIVER_TEST] = "Local receiver",
    [TDC_STAGE_CONFIG] = "Configuration"
};

static const char *const column_names[DIAG_COLUMN_COUNT] = {
    "Stage",
    "Samples",
    "Mean (µs)",
    "P50 (µs)",
    "P95 (µs)",
    "Max (µs)",
    "Rate (Hz)",
    "Dropped",
    "Errors"
};

static const char *const path_names[DIAG_PATH_COUNT] = {
    "Decode",
    "Renderer",
    "Preview",
    "Decode transfer",
    "Camera transfer",
    "Camera sync",
    "Decode fallback",
    "Render fallback",
    "Output fallback"
};

static const char *const decode_names[] = {
    [TDC_DIAG_DECODE_UNKNOWN] = "Unknown",
    [TDC_DIAG_DECODE_CPU] = "CPU",
    [TDC_DIAG_DECODE_VAAPI] = "VA-API",
    [TDC_DIAG_DECODE_VULKAN_VIDEO] = "Vulkan Video"
};

static const char *const render_names[] = {
    [TDC_DIAG_RENDER_UNKNOWN] = "Unknown",
    [TDC_DIAG_RENDER_CPU] = "CPU",
    [TDC_DIAG_RENDER_VULKAN] = "Vulkan",
    [TDC_DIAG_RENDER_OPENGL_EGL] = "OpenGL / EGL"
};

static const char *const transfer_names[] = {
    [TDC_DIAG_TRANSFER_UNKNOWN] = "Unknown",
    [TDC_DIAG_TRANSFER_CPU] = "CPU",
    [TDC_DIAG_TRANSFER_MEMFD] = "memfd",
    [TDC_DIAG_TRANSFER_DMABUF] = "DMA-BUF",
    [TDC_DIAG_TRANSFER_GPU_READBACK] = "GPU readback"
};

static const char *const sync_names[] = {
    [TDC_DIAG_SYNC_UNKNOWN] = "Unknown",
    [TDC_DIAG_SYNC_CPU_COMPLETE] = "CPU complete",
    [TDC_DIAG_SYNC_EXPLICIT_TIMELINE] = "Explicit timeline",
    [TDC_DIAG_SYNC_IMPLICIT_FENCE_BRIDGE] = "Implicit fence bridge"
};

static const char *const preview_names[] = {
    [TDC_DIAG_PREVIEW_UNKNOWN] = "Unknown",
    [TDC_DIAG_PREVIEW_SUSPENDED] = "Suspended",
    [TDC_DIAG_PREVIEW_DMABUF] = "DMA-BUF",
    [TDC_DIAG_PREVIEW_GL] = "OpenGL",
    [TDC_DIAG_PREVIEW_MEMORY] = "Memory"
};

static const char *const fallback_names[] = {
    [TDC_FALLBACK_NONE] = "None reported",
    [TDC_FALLBACK_UNSUPPORTED] = "Unsupported capability",
    [TDC_FALLBACK_FORMAT] = "Format",
    [TDC_FALLBACK_MODIFIER] = "Buffer modifier",
    [TDC_FALLBACK_SYNC] = "Synchronization",
    [TDC_FALLBACK_SURFACE_EXHAUSTION] = "Surface exhaustion",
    [TDC_FALLBACK_DRIVER] = "Driver",
    [TDC_FALLBACK_SOFTWARE] = "Software rendering",
    [TDC_FALLBACK_DOWNSCALE] = "Downscale limit",
    [TDC_FALLBACK_NEGOTIATION] = "Negotiation"
};

static const char *const log_levels[] = {
    [TDC_LOG_DEBUG] = "DEBUG",
    [TDC_LOG_INFO] = "INFO",
    [TDC_LOG_WARNING] = "WARN",
    [TDC_LOG_ERROR] = "ERROR"
};

static const char *const log_codes[] = {
    [TDC_DIAG_OPERATION_STARTED] = "Operation started",
    [TDC_DIAG_OPERATION_COMPLETED] = "Operation completed",
    [TDC_DIAG_OPERATION_CANCELED] = "Operation canceled",
    [TDC_DIAG_OPERATION_FAILED] = "Operation failed",
    [TDC_DIAG_STALE_COMPLETION] = "Stale completion ignored",
    [TDC_DIAG_STATE_CHANGED] = "State changed",
    [TDC_DIAG_FALLBACK] = "Fallback selected",
    [TDC_DIAG_RECONNECT] = "Reconnect",
    [TDC_DIAG_KEYFRAME_RESYNC] = "Keyframe resynchronization",
    [TDC_DIAG_FORMAT_CHANGED] = "Format changed",
    [TDC_DIAG_PRIVACY_GATE] = "Publication gate changed",
    [TDC_DIAG_CONFIG_PROTECTED] = "Configuration write-protected"
};

static const char *const operation_names[TDC_OP_COUNT] = {
    [TDC_OP_NONE] = "",
    [TDC_OP_ADB_CHECK] = "ADB check",
    [TDC_OP_TRACK_DEVICES] = "Device tracking",
    [TDC_OP_DISCOVERY] = "Discovery",
    [TDC_OP_PROBE] = "Device inspection",
    [TDC_OP_PAIR] = "Pairing",
    [TDC_OP_CONNECT] = "Connect",
    [TDC_OP_DISCONNECT] = "Disconnect",
    [TDC_OP_SESSION] = "Capture session",
    [TDC_OP_TEARDOWN] = "Teardown",
    [TDC_OP_RECONNECT] = "Reconnect",
    [TDC_OP_RESTART_TIMER] = "Restart timer",
    [TDC_OP_WATCHDOG] = "Watchdog",
    [TDC_OP_PREVIEW] = "Preview",
    [TDC_OP_OUTPUT] = "Output",
    [TDC_OP_PW_CAMERA] = "Camera publication",
    [TDC_OP_PW_MIC] = "Microphone publication",
    [TDC_OP_V4L2] = "V4L2",
    [TDC_OP_RECEIVER_TEST] = "Receiver test",
    [TDC_OP_CONFIG_LOAD] = "Load settings",
    [TDC_OP_CONFIG_SAVE] = "Save settings",
    [TDC_OP_APPLY_DEPENDENCIES] = "Dependency validation",
    [TDC_OP_DIAGNOSTICS] = "Diagnostics"
};

static const char *diagnostics_lookup(const char *const *names,
                                      size_t count,
                                      unsigned value)
{
    return value < count && names[value] != NULL
        ? names[value] : "Unknown";
}

#define DIAGNOSTICS_NAME(array, value) \
    diagnostics_lookup((array), G_N_ELEMENTS(array), (unsigned)(value))

static bool diagnostics_interactive(const DiagnosticsPage *page)
{
    return !page->updating
        && !page->app->syncing
        && !page->app->closing
        && !page->shutting_down;
}

static TdcError diagnostics_dispatch(DiagnosticsPage *page,
                                     TdcCommand *cmd)
{
    if (!diagnostics_interactive(page)) {
        return TDC_ERR_INVALID_STATE;
    }

    cmd->issued_at_us = (uint64_t)g_get_monotonic_time();
    return tdc_ui_dispatch(page->app, cmd);
}

static void diagnostics_set_label(GtkLabel *label, const char *text)
{
    if (g_strcmp0(gtk_label_get_text(label), text) != 0) {
        gtk_label_set_text(label, text);
    }
}

static GtkWidget *diagnostics_label(const char *text)
{
    GtkWidget *label = gtk_label_new(text);

    gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
    gtk_widget_set_valign(label, GTK_ALIGN_CENTER);
    return label;
}

static GtkWidget *diagnostics_heading(const char *text)
{
    GtkWidget *label = diagnostics_label(text);

    gtk_widget_add_css_class(label, "td-section-title");
    gtk_widget_set_hexpand(label, TRUE);
    return label;
}

static const char *diagnostics_measurement_state(TdcMeasurementState state)
{
    switch (state) {
    case TDC_MEASUREMENT_NOT_MEASURED:
        return "Not measured";
    case TDC_MEASUREMENT_NOT_REQUESTED:
        return "Not requested";
    case TDC_MEASUREMENT_UNAVAILABLE:
        return "Unavailable";
    case TDC_MEASUREMENT_UNKNOWN:
    case TDC_MEASUREMENT_VALUE:
    default:
        return "Unknown";
    }
}

static char *diagnostics_u64(TdcMetricU64 metric)
{
    if (metric.state != TDC_MEASUREMENT_VALUE) {
        return g_strdup(diagnostics_measurement_state(metric.state));
    }

    return g_strdup_printf("%" G_GUINT64_FORMAT, (guint64)metric.value);
}

static char *diagnostics_double(TdcMetricDouble metric)
{
    if (metric.state != TDC_MEASUREMENT_VALUE) {
        return g_strdup(diagnostics_measurement_state(metric.state));
    }

    if (!isfinite(metric.value)) {
        return g_strdup("Unavailable");
    }

    /* Significant digits retain small, nonzero measurements. */
    return g_strdup_printf("%.6g", metric.value);
}

static char *diagnostics_size(TdcMetricSize metric)
{
    if (metric.state != TDC_MEASUREMENT_VALUE) {
        return g_strdup(diagnostics_measurement_state(metric.state));
    }

    return g_strdup_printf("%u × %u",
                           (unsigned)metric.value.width,
                           (unsigned)metric.value.height);
}

static void diagnostics_metric_cell(GtkLabel *label, char *text)
{
    diagnostics_set_label(label, text);
    g_free(text);
}

static void diagnostics_sync_paths(DiagnosticsPage *page,
                                   const TdcDiagnosticMeasurements *values)
{
    const TdcDiagnosticPaths *paths = &values->paths;
    const char *names[DIAG_PATH_COUNT] = {
        DIAGNOSTICS_NAME(decode_names, paths->decode),
        DIAGNOSTICS_NAME(render_names, paths->renderer),
        DIAGNOSTICS_NAME(preview_names, paths->preview),
        DIAGNOSTICS_NAME(transfer_names, paths->decode_transfer),
        DIAGNOSTICS_NAME(transfer_names, paths->camera_transfer),
        DIAGNOSTICS_NAME(sync_names, paths->camera_sync),
        DIAGNOSTICS_NAME(fallback_names, paths->decode_fallback),
        DIAGNOSTICS_NAME(fallback_names, paths->render_fallback),
        DIAGNOSTICS_NAME(fallback_names, paths->output_fallback)
    };
    char *source = diagnostics_size(values->video.source_size);
    char *output = diagnostics_size(values->video.output_size);
    char *source_fps = diagnostics_double(values->video.source_fps);
    char *output_fps = diagnostics_double(values->video.output_fps);
    char *delay = diagnostics_u64(values->video.target_playout_delay_us);
    char *src_text = g_strdup_printf("Source: %s · %s fps", source, source_fps);
    char *out_text = g_strdup_printf("Output: %s · %s fps", output, output_fps);
    char *del_text = g_strdup_printf("Playout delay: %s µs", delay);

    for (unsigned i = 0; i < DIAG_PATH_COUNT; ++i) {
        diagnostics_set_label(page->paths[i], names[i]);
        gtk_widget_set_tooltip_text(GTK_WIDGET(page->paths[i]), names[i]);
    }

    diagnostics_set_label(page->summary_source, src_text);
    gtk_widget_set_tooltip_text(GTK_WIDGET(page->summary_source), src_text);
    diagnostics_set_label(page->summary_output, out_text);
    gtk_widget_set_tooltip_text(GTK_WIDGET(page->summary_output), out_text);
    diagnostics_set_label(page->summary_delay, del_text);
    gtk_widget_set_tooltip_text(GTK_WIDGET(page->summary_delay), del_text);

    g_free(del_text);
    g_free(out_text);
    g_free(src_text);
    g_free(delay);
    g_free(output_fps);
    g_free(source_fps);
    g_free(output);
    g_free(source);
}

static void diagnostics_sync_metrics(DiagnosticsPage *page,
                                     const TdcDiagnosticMeasurements *values)
{
    for (unsigned i = 0; i < TDC_STAGE_COUNT; ++i) {
        const TdcStageMetrics *metrics = &values->stages[i];
        GtkLabel **cells = page->cells[i];

        diagnostics_metric_cell(cells[DIAG_COLUMN_SAMPLES],
                                diagnostics_u64(metrics->samples));
        diagnostics_metric_cell(cells[DIAG_COLUMN_MEAN],
                                diagnostics_double(metrics->mean_us));
        diagnostics_metric_cell(cells[DIAG_COLUMN_P50],
                                diagnostics_double(metrics->p50_us));
        diagnostics_metric_cell(cells[DIAG_COLUMN_P95],
                                diagnostics_double(metrics->p95_us));
        diagnostics_metric_cell(cells[DIAG_COLUMN_MAX],
                                diagnostics_double(metrics->maximum_us));
        diagnostics_metric_cell(cells[DIAG_COLUMN_RATE],
                                diagnostics_double(metrics->rate_hz));
        diagnostics_metric_cell(cells[DIAG_COLUMN_DROPPED],
                                diagnostics_u64(metrics->dropped));
        diagnostics_metric_cell(cells[DIAG_COLUMN_ERRORS],
                                diagnostics_u64(metrics->errors));
    }
}

static void diagnostics_reveal_stage(DiagnosticsPage *page)
{
    GtkWidget *row;
    GtkAdjustment *adjustment;
    graphene_rect_t bounds;

    if (!page->focus_initialized
        || (unsigned)page->focused_stage >= TDC_STAGE_COUNT
        || !gtk_widget_get_mapped(GTK_WIDGET(page->table))) {
        return;
    }

    row = GTK_WIDGET(page->rows[page->focused_stage]);

    if (!gtk_widget_compute_bounds(row, GTK_WIDGET(page->table),
                                   &bounds)) {
        return;
    }

    adjustment = gtk_scrolled_window_get_vadjustment(page->table_scroll);
    gtk_adjustment_clamp_page(adjustment,
                              (double)bounds.origin.y,
                              (double)bounds.origin.y
                              + (double)bounds.size.height);
}

static void diagnostics_table_mapped(GtkWidget *widget, gpointer user_data)
{
    (void)widget;
    diagnostics_reveal_stage(user_data);
}

static void diagnostics_focus_stage(DiagnosticsPage *page,
                                    TdcDiagnosticStage stage)
{
    if (page->focus_initialized && page->focused_stage == stage) {
        return;
    }

    if (page->focus_initialized
        && (unsigned)page->focused_stage < TDC_STAGE_COUNT) {
        gtk_widget_remove_css_class(
            GTK_WIDGET(page->rows[page->focused_stage]),
            "td-stage-focus");
    }

    page->focused_stage = stage;
    page->focus_initialized = true;

    if ((unsigned)stage < TDC_STAGE_COUNT) {
        GtkListBoxRow *row = page->rows[stage];

        gtk_widget_add_css_class(GTK_WIDGET(row), "td-stage-focus");
        gtk_list_box_select_row(page->table, row);
        diagnostics_reveal_stage(page);
    } else {
        gtk_list_box_unselect_all(page->table);
    }
}

static const TdcDiagnosticEntry *diagnostics_log_entry(
    const TdcDiagnosticLog *log,
    size_t index)
{
    return &log->entries[(log->first + index) % TDC_MAX_DIAGNOSTIC_LOG];
}

static bool diagnostics_entry_equal(const TdcDiagnosticEntry *a,
                                    const TdcDiagnosticEntry *b)
{
    return a->sequence == b->sequence
        && a->monotonic_us == b->monotonic_us
        && a->level == b->level
        && a->stage == b->stage
        && a->code == b->code
        && a->error == b->error
        && a->operation == b->operation;
}

static bool diagnostics_log_equal(const TdcDiagnosticLog *a,
                                  const TdcDiagnosticLog *b)
{
    if (a->count != b->count
        || a->first != b->first
        || a->next_sequence != b->next_sequence
        || a->discarded != b->discarded) {
        return false;
    }

    for (size_t i = 0; i < a->count; ++i) {
        if (!diagnostics_entry_equal(diagnostics_log_entry(a, i),
                                     diagnostics_log_entry(b, i))) {
            return false;
        }
    }

    return true;
}

static char *diagnostics_local_time(uint64_t timestamp,
                                    gint64 monotonic_now,
                                    gint64 wall_now)
{
    GDateTime *time;
    gint64 age;
    char *text;

    if (timestamp == 0u || timestamp > (uint64_t)monotonic_now) {
        return g_strdup("--:--:--");
    }

    age = monotonic_now - (gint64)timestamp;
    if (age > wall_now) {
        return g_strdup("--:--:--");
    }

    time = g_date_time_new_from_unix_local(
        (wall_now - age) / G_TIME_SPAN_SECOND);
    if (time == NULL) {
        return g_strdup("--:--:--");
    }

    text = g_date_time_format(time, "%H:%M:%S");
    g_date_time_unref(time);

    return text != NULL ? text : g_strdup("--:--:--");
}

static void diagnostics_append_entry(DiagnosticsPage *page,
                                     const TdcDiagnosticEntry *entry,
                                     gint64 monotonic_now,
                                     gint64 wall_now)
{
    GtkTextIter end;
    GtkTextTag *tag = NULL;
    char *time = diagnostics_local_time(entry->monotonic_us,
                                        monotonic_now, wall_now);
    const char *level = DIAGNOSTICS_NAME(log_levels, entry->level);
    const char *stage = DIAGNOSTICS_NAME(stage_names, entry->stage);
    const char *code = DIAGNOSTICS_NAME(log_codes, entry->code);
    const char *operation = DIAGNOSTICS_NAME(operation_names,
                                             entry->operation);
    GString *line = g_string_new(NULL);

    g_string_append_printf(line, "%s  %-5s  %s · %s",
                           time, level, stage, code);

    if (entry->operation != TDC_OP_NONE) {
        g_string_append_printf(line, " · %s", operation);
    }

    if (entry->error != TDC_OK) {
        g_string_append_printf(line, " · %s",
                               tdc_ui_error_label(entry->error));
    }

    /* One logical entry always occupies exactly one buffer line. */
    g_strdelimit(line->str, "\r\n", ' ');
    g_string_append_c(line, '\n');

    if (entry->level == TDC_LOG_ERROR) {
        tag = page->error_tag;
    } else if (entry->level == TDC_LOG_WARNING) {
        tag = page->warning_tag;
    }

    gtk_text_buffer_get_end_iter(page->log_buffer, &end);

    if (tag != NULL) {
        gtk_text_buffer_insert_with_tags(page->log_buffer, &end,
                                         line->str, -1, tag, NULL);
    } else {
        gtk_text_buffer_insert(page->log_buffer, &end, line->str, -1);
    }

    g_string_free(line, TRUE);
    g_free(time);
}

static void diagnostics_follow_end(DiagnosticsPage *page)
{
    if (gtk_check_button_get_active(page->follow)) {
        gtk_text_view_scroll_to_mark(page->log_view, page->log_end,
                                     0.0, TRUE, 0.0, 1.0);
    }
}

static size_t diagnostics_log_overlap(const TdcDiagnosticLog *old_log,
                                      const TdcDiagnosticLog *new_log)
{
    size_t start = 0u;
    size_t kept;

    if (old_log->count == 0u || new_log->count == 0u) {
        return 0u;
    }

    while (start < old_log->count
           && !diagnostics_entry_equal(
               diagnostics_log_entry(old_log, start),
               diagnostics_log_entry(new_log, 0u))) {
        ++start;
    }

    kept = old_log->count - start;
    if (kept > new_log->count) {
        return 0u;
    }

    for (size_t i = 0; i < kept; ++i) {
        if (!diagnostics_entry_equal(
                diagnostics_log_entry(old_log, start + i),
                diagnostics_log_entry(new_log, i))) {
            return 0u;
        }
    }

    return kept;
}

static void diagnostics_render_log(DiagnosticsPage *page,
                                   const TdcDiagnosticLog *log)
{
    size_t kept = diagnostics_log_overlap(&page->displayed_log, log);
    size_t removed = page->displayed_log.count - kept;
    GtkTextBuffer *buffer = page->log_buffer;
    GtkTextIter start;
    GtkTextIter end;
    GtkTextIter selection_start;
    GtkTextIter selection_end;
    gint selection_a = 0;
    gint selection_b = 0;
    bool restore_selection = false;
    bool insert_at_start = false;
    gint64 monotonic_now = g_get_monotonic_time();
    gint64 wall_now = g_get_real_time();
    char *status;

    page->updating_log = true;

    if (removed != 0u) {
        gtk_text_buffer_get_start_iter(buffer, &start);

        if (kept == 0u
            || !gtk_text_buffer_get_iter_at_line(buffer, &end,
                                                 (gint)removed)) {
            gtk_text_buffer_get_end_iter(buffer, &end);
            kept = 0u;
        }

        gtk_text_buffer_delete(buffer, &start, &end);
    }

    if (gtk_text_buffer_get_selection_bounds(buffer,
                                              &selection_start,
                                              &selection_end)) {
        GtkTextIter insert;

        gtk_text_buffer_get_iter_at_mark(
            buffer, &insert, gtk_text_buffer_get_insert(buffer));

        selection_a = gtk_text_iter_get_offset(&selection_start);
        selection_b = gtk_text_iter_get_offset(&selection_end);
        insert_at_start = gtk_text_iter_equal(&insert, &selection_start);
        restore_selection = gtk_text_iter_is_end(&selection_end);
    }

    for (size_t i = kept; i < log->count; ++i) {
        diagnostics_append_entry(page, diagnostics_log_entry(log, i),
                                 monotonic_now, wall_now);
    }

    if (restore_selection) {
        gtk_text_buffer_get_iter_at_offset(buffer, &selection_start,
                                           selection_a);
        gtk_text_buffer_get_iter_at_offset(buffer, &selection_end,
                                           selection_b);
        gtk_text_buffer_select_range(
            buffer,
            insert_at_start ? &selection_start : &selection_end,
            insert_at_start ? &selection_end : &selection_start);
    }

    page->displayed_log = *log;
    page->last_log_update = monotonic_now;

    if (log->discarded != 0u) {
        status = g_strdup_printf(
            "%" G_GSIZE_FORMAT " entries · %" G_GUINT64_FORMAT " evicted",
            (gsize)log->count, (guint64)log->discarded);
    } else {
        status = g_strdup_printf("%" G_GSIZE_FORMAT " entries",
                                 (gsize)log->count);
    }

    diagnostics_set_label(page->log_status, status);
    g_free(status);

    if (log->count != 0u) {
        diagnostics_follow_end(page);
    }

    page->last_scroll_value =
        gtk_adjustment_get_value(page->log_adjustment);
    page->updating_log = false;
}

static gboolean diagnostics_flush_log(gpointer user_data)
{
    DiagnosticsPage *page = user_data;

    page->log_source = 0u;
    diagnostics_render_log(page, &page->pending_log);

    return G_SOURCE_REMOVE;
}

static void diagnostics_sync_log(DiagnosticsPage *page,
                                 const TdcDiagnosticLog *log)
{
    const TdcDiagnosticLog *latest;
    gint64 elapsed;

    if (log->count > TDC_MAX_DIAGNOSTIC_LOG
        || (log->count != 0u
            && log->first >= TDC_MAX_DIAGNOSTIC_LOG)) {
        diagnostics_set_label(page->log_status, "Log unavailable");
        gtk_widget_set_sensitive(page->clear, FALSE);
        return;
    }

    gtk_widget_set_sensitive(page->clear,
                             log->count != 0u && !page->shutting_down);

    latest = page->log_source != 0u
        ? &page->pending_log : &page->displayed_log;

    if (diagnostics_log_equal(latest, log)) {
        return;
    }

    elapsed = g_get_monotonic_time() - page->last_log_update;

    if (log->count == 0u || page->last_log_update == 0
        || elapsed >= DIAGNOSTICS_LOG_INTERVAL_US) {
        if (page->log_source != 0u) {
            g_source_remove(page->log_source);
            page->log_source = 0u;
        }

        diagnostics_render_log(page, log);
        return;
    }

    /* Copy only the bounded typed ring while coalescing updates. */
    page->pending_log = *log;

    if (page->log_source == 0u) {
        guint delay = (guint)((DIAGNOSTICS_LOG_INTERVAL_US
                               - elapsed + 999) / 1000);

        page->log_source = g_timeout_add(delay,
                                         diagnostics_flush_log, page);
    }
}

static void diagnostics_scroll_changed(GtkAdjustment *adjustment,
                                       gpointer user_data)
{
    DiagnosticsPage *page = user_data;
    double value = gtk_adjustment_get_value(adjustment);
    double bottom = gtk_adjustment_get_upper(adjustment)
        - gtk_adjustment_get_page_size(adjustment);

    if (!page->updating_log && diagnostics_interactive(page)
        && gtk_check_button_get_active(page->follow)
        && value + 1.0 < page->last_scroll_value
        && value + 1.0 < bottom) {
        gtk_check_button_set_active(page->follow, FALSE);
    }

    page->last_scroll_value = value;
}

static void diagnostics_follow_toggled(GtkCheckButton *button,
                                       gpointer user_data)
{
    DiagnosticsPage *page = user_data;

    if (diagnostics_interactive(page)
        && gtk_check_button_get_active(button)) {
        diagnostics_follow_end(page);
    }
}

static void diagnostics_clear_clicked(GtkButton *button, gpointer user_data)
{
    DiagnosticsPage *page = user_data;
    TdcCommand cmd = { .kind = TDC_CMD_CLEAR_DIAGNOSTIC_LOG };

    (void)button;

    if (diagnostics_interactive(page)) {
        (void)diagnostics_dispatch(page, &cmd);
    }
}

static void diagnostics_copy_clicked(GtkButton *button, gpointer user_data)
{
    DiagnosticsPage *page = user_data;
    const TdcStateSnapshot *snap;
    TdcRedactedDiagnostics *redacted;
    TdcError error;
    char *encoded;
    size_t length = 0u;

    if (!diagnostics_interactive(page)) {
        return;
    }

    snap = tdc_controller_snapshot(page->app->controller);
    if (snap == NULL) {
        tdc_ui_notice(page->app, "Diagnostics are unavailable.",
                      TDC_TONE_WARNING);
        return;
    }

    redacted = g_new0(TdcRedactedDiagnostics, 1);
    encoded = g_malloc0((gsize)TDC_DIAGNOSTIC_EXPORT_MAX + 1u);

    /* Only the allowlisted schema reaches the serializer or clipboard. */
    error = tdc_redaction_build(&snap->diagnostics, redacted);

    if (error == TDC_OK) {
        error = tdc_redaction_encode(redacted, encoded,
                                     TDC_DIAGNOSTIC_EXPORT_MAX, &length);
    }

    g_free(redacted);

    if (error != TDC_OK
        || length == 0u
        || length > TDC_DIAGNOSTIC_EXPORT_MAX
        || memchr(encoded, '\0', length) != NULL
        || !g_utf8_validate(encoded, (gssize)length, NULL)) {
        g_free(encoded);
        tdc_ui_notice(page->app,
                      "Could not build redacted diagnostics.",
                      TDC_TONE_ERROR);
        return;
    }

    encoded[length] = '\0';

    gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(button)),
                           encoded);
    g_free(encoded);

    tdc_ui_notice(page->app, "Redacted diagnostics copied.",
                  TDC_TONE_SUCCESS);
}

static void diagnostics_update_actions(DiagnosticsPage *page)
{
    bool available = !page->shutting_down && page->chooser == NULL;

    gtk_widget_set_sensitive(GTK_WIDGET(page->trace),
                             available && !page->diagnostics_busy);
    gtk_widget_set_sensitive(page->save,
                             available && !page->diagnostics_busy);
    gtk_widget_set_sensitive(page->copy, !page->shutting_down);
}

static void diagnostics_restore_trace(DiagnosticsPage *page)
{
    bool was_updating = page->updating;

    page->updating = true;
    gtk_toggle_button_set_active(page->trace, page->trace_enabled);
    page->updating = was_updating;
}

static void diagnostics_file_finished(GObject *source,
                                      GAsyncResult *result,
                                      gpointer user_data)
{
    DiagnosticsFileRequest *request = user_data;
    GtkWidget *root = g_weak_ref_get(&request->page);
    bool trace = request->trace;
    GError *error = NULL;
    GFile *file = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(source),
                                              result, &error);
    DiagnosticsPage *page = NULL;

    g_weak_ref_clear(&request->page);
    g_free(request);

    if (root != NULL) {
        page = g_object_get_data(G_OBJECT(root), DIAGNOSTICS_DATA_KEY);
    }

    if (page != NULL) {
        g_clear_object(&page->chooser);
        page->choosing_trace = false;
        diagnostics_restore_trace(page);
        diagnostics_update_actions(page);
    }

    if (page != NULL && gtk_widget_get_root(root) != NULL
        && diagnostics_interactive(page)) {
        if (file != NULL) {
            char *path = g_file_get_path(file);

            if (path == NULL || path[0] == '\0'
                || strlen(path) >= TDC_PATH_MAX
                || !g_utf8_validate(path, -1, NULL)) {
                tdc_ui_notice(page->app,
                              "Choose a local file with a valid, "
                              "shorter path.",
                              TDC_TONE_WARNING);
            } else if (page->diagnostics_busy) {
                tdc_ui_notice(page->app,
                              "Another diagnostics operation is active.",
                              TDC_TONE_WARNING);
            } else {
                TdcCommand cmd = { 0 };
                size_t length = strlen(path);

                if (trace) {
                    cmd.kind = TDC_CMD_SET_TIMING_TRACE;
                    cmd.data.timing_trace.enabled = true;
                    memcpy(cmd.data.timing_trace.path, path, length + 1u);
                } else {
                    /* The controller owns redacted export and completion. */
                    cmd.kind = TDC_CMD_EXPORT_DIAGNOSTICS;
                    memcpy(cmd.data.export_diagnostics.path, path,
                           length + 1u);
                }

                if (diagnostics_dispatch(page, &cmd) != TDC_OK) {
                    tdc_ui_notice(page->app,
                                  trace
                                  ? "Could not start the timing trace."
                                  : "Could not start the redacted export.",
                                  TDC_TONE_ERROR);
                }
            }

            g_free(path);
        } else if (error != NULL
                   && !g_error_matches(error, GTK_DIALOG_ERROR,
                                       GTK_DIALOG_ERROR_DISMISSED)
                   && !g_error_matches(error, GTK_DIALOG_ERROR,
                                       GTK_DIALOG_ERROR_CANCELLED)
                   && !g_error_matches(error, G_IO_ERROR,
                                       G_IO_ERROR_CANCELLED)) {
            tdc_ui_notice(page->app, "The save dialog could not be opened.",
                          TDC_TONE_ERROR);
        }
    }

    g_clear_error(&error);
    g_clear_object(&file);
    g_clear_object(&root);
}

static void diagnostics_choose_file(DiagnosticsPage *page, bool trace)
{
    DiagnosticsFileRequest *request;
    GtkFileDialog *dialog;
    GDateTime *now;
    char *stamp;
    char *filename;

    if (!diagnostics_interactive(page)
        || page->chooser != NULL || page->diagnostics_busy) {
        return;
    }

    request = g_new0(DiagnosticsFileRequest, 1);
    g_weak_ref_init(&request->page, G_OBJECT(page->root));
    request->trace = trace;

    dialog = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dialog,
                              trace ? "Save timing trace"
                              : "Save redacted diagnostics");
    gtk_file_dialog_set_modal(dialog, FALSE);

    now = g_date_time_new_now_local();
    stamp = now != NULL
        ? g_date_time_format(now, "%Y%m%d-%H%M%S") : NULL;
    /* A trace is a folder of CSV files. */
    filename = g_strdup_printf("TuxDroid-%s-%s%s",
                               trace ? "timing" : "diagnostics",
                               stamp != NULL ? stamp : "report",
                               trace ? "" : ".txt");

    gtk_file_dialog_set_initial_name(dialog, filename);

    g_free(filename);
    g_free(stamp);
    if (now != NULL) {
        g_date_time_unref(now);
    }

    page->chooser = g_cancellable_new();
    page->choosing_trace = trace;
    diagnostics_update_actions(page);

    gtk_file_dialog_save(dialog, GTK_WINDOW(page->app->window),
                         page->chooser, diagnostics_file_finished,
                         request);
    g_object_unref(dialog);
}

static void diagnostics_save_clicked(GtkButton *button, gpointer user_data)
{
    (void)button;
    diagnostics_choose_file(user_data, false);
}

static void diagnostics_trace_toggled(GtkToggleButton *button,
                                      gpointer user_data)
{
    DiagnosticsPage *page = user_data;
    TdcCommand cmd = { .kind = TDC_CMD_SET_TIMING_TRACE };
    bool enabled;

    if (!diagnostics_interactive(page)) {
        return;
    }

    enabled = gtk_toggle_button_get_active(button);

    if (enabled == page->trace_enabled) {
        return;
    }

    if (page->chooser != NULL || page->diagnostics_busy) {
        diagnostics_restore_trace(page);
        return;
    }

    if (enabled) {
        /* Enabling a trace needs an explicit destination. */
        diagnostics_choose_file(page, true);
        return;
    }

    cmd.data.timing_trace.enabled = false;

    if (diagnostics_dispatch(page, &cmd) != TDC_OK) {
        diagnostics_restore_trace(page);
    }
}

static GtkWidget *diagnostics_build_toolbar(DiagnosticsPage *page)
{
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *trace = gtk_toggle_button_new_with_label("Timing trace");
    GtkWidget *copy =
        gtk_button_new_with_label("Copy redacted diagnostics");
    GtkWidget *save =
        gtk_button_new_with_label("Save redacted diagnostics…");

    gtk_widget_add_css_class(row, "td-diagnostics-actions");
    gtk_widget_set_vexpand(row, FALSE);

    page->trace = GTK_TOGGLE_BUTTON(trace);
    page->copy = copy;
    page->save = save;
    page->trace_status = GTK_LABEL(diagnostics_label(""));

    gtk_widget_set_hexpand(GTK_WIDGET(page->trace_status), TRUE);
    gtk_label_set_single_line_mode(page->trace_status, TRUE);
    gtk_label_set_ellipsize(page->trace_status, PANGO_ELLIPSIZE_END);
    gtk_widget_add_css_class(GTK_WIDGET(page->trace_status), "td-secondary");

    gtk_box_append(GTK_BOX(row), trace);
    gtk_box_append(GTK_BOX(row), GTK_WIDGET(page->trace_status));
    gtk_box_append(GTK_BOX(row), copy);
    gtk_box_append(GTK_BOX(row), save);

    g_signal_connect(trace, "toggled",
                     G_CALLBACK(diagnostics_trace_toggled), page);
    g_signal_connect(copy, "clicked",
                     G_CALLBACK(diagnostics_copy_clicked), page);
    g_signal_connect(save, "clicked",
                     G_CALLBACK(diagnostics_save_clicked), page);

    return row;
}

static GtkWidget *diagnostics_summary_label(void)
{
    GtkWidget *label = diagnostics_label("");

    gtk_label_set_single_line_mode(GTK_LABEL(label), TRUE);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    gtk_label_set_selectable(GTK_LABEL(label), TRUE);
    gtk_widget_add_css_class(label, "td-secondary");
    gtk_widget_set_hexpand(label, TRUE);
    return label;
}

static GtkWidget *diagnostics_build_paths(DiagnosticsPage *page)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GtkWidget *grid = gtk_grid_new();
    GtkWidget *summary_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);

    gtk_widget_add_css_class(box, "td-section");
    gtk_widget_add_css_class(box, "td-pipeline-summary");
    gtk_widget_set_vexpand(box, FALSE);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 16);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 4);
    gtk_grid_set_column_homogeneous(GTK_GRID(grid), TRUE);

    for (unsigned i = 0; i < DIAG_PATH_COUNT; ++i) {
        GtkWidget *field = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        GtkWidget *name = diagnostics_label(path_names[i]);
        GtkWidget *value = diagnostics_label("Unknown");

        gtk_widget_add_css_class(name, "td-secondary");
        gtk_label_set_single_line_mode(GTK_LABEL(name), TRUE);
        gtk_label_set_single_line_mode(GTK_LABEL(value), TRUE);
        gtk_label_set_ellipsize(GTK_LABEL(value), PANGO_ELLIPSIZE_END);
        gtk_label_set_selectable(GTK_LABEL(value), TRUE);
        gtk_label_set_xalign(GTK_LABEL(value), 1.0f);
        gtk_widget_set_hexpand(value, TRUE);

        page->paths[i] = GTK_LABEL(value);

        gtk_box_append(GTK_BOX(field), name);
        gtk_box_append(GTK_BOX(field), value);
        gtk_grid_attach(GTK_GRID(grid), field,
                        (int)(i % 3u), (int)(i / 3u), 1, 1);
    }

    page->summary_source = GTK_LABEL(diagnostics_summary_label());
    page->summary_output = GTK_LABEL(diagnostics_summary_label());
    page->summary_delay = GTK_LABEL(diagnostics_summary_label());
    gtk_box_append(GTK_BOX(summary_row), GTK_WIDGET(page->summary_source));
    gtk_box_append(GTK_BOX(summary_row), GTK_WIDGET(page->summary_output));
    gtk_box_append(GTK_BOX(summary_row), GTK_WIDGET(page->summary_delay));

    gtk_box_append(GTK_BOX(box), grid);
    gtk_box_append(GTK_BOX(box),
                   gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    gtk_box_append(GTK_BOX(box), summary_row);

    return box;
}

static GtkWidget *diagnostics_build_table(DiagnosticsPage *page)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    GtkWidget *table_wrap = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *header_scroll = gtk_scrolled_window_new();
    GtkWidget *header_line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *scroll = gtk_scrolled_window_new();
    GtkWidget *table = gtk_list_box_new();
    GtkSizeGroup *groups[DIAG_COLUMN_COUNT];

    page->table = GTK_LIST_BOX(table);
    page->table_scroll = GTK_SCROLLED_WINDOW(scroll);

    gtk_box_append(GTK_BOX(box),
                   diagnostics_heading("Observed capture stages"));

    gtk_widget_add_css_class(header_scroll, "td-table-header");
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(header_scroll),
                                   GTK_POLICY_EXTERNAL,
                                   GTK_POLICY_NEVER);
    gtk_scrolled_window_set_propagate_natural_width(
        GTK_SCROLLED_WINDOW(header_scroll), FALSE);
    gtk_scrolled_window_set_propagate_natural_height(
        GTK_SCROLLED_WINDOW(header_scroll), TRUE);
    gtk_widget_set_hexpand(header_scroll, TRUE);
    gtk_widget_set_vexpand(header_scroll, FALSE);
    gtk_widget_add_css_class(table, "td-stage-table");
    gtk_list_box_set_selection_mode(page->table, GTK_SELECTION_SINGLE);
    gtk_list_box_set_show_separators(page->table, TRUE);

    for (unsigned column = 0; column < DIAG_COLUMN_COUNT; ++column) {
        groups[column] = gtk_size_group_new(GTK_SIZE_GROUP_HORIZONTAL);
    }

    /* Pinned sticky header synchronized with rows via GtkSizeGroup + shared hadjustment */
    for (unsigned column = 0; column < DIAG_COLUMN_COUNT; ++column) {
        GtkWidget *label = diagnostics_label(column_names[column]);

        gtk_label_set_single_line_mode(GTK_LABEL(label), TRUE);
        if (column == DIAG_COLUMN_STAGE) {
            gtk_label_set_width_chars(GTK_LABEL(label), 18);
            gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
        } else {
            gtk_label_set_xalign(GTK_LABEL(label), 1.0f);
            gtk_widget_set_hexpand(label, TRUE);
        }
        gtk_size_group_add_widget(groups[column], label);
        gtk_box_append(GTK_BOX(header_line), label);
    }

    for (unsigned stage = 0; stage < TDC_STAGE_COUNT; ++stage) {
        GtkWidget *row = gtk_list_box_row_new();
        GtkWidget *line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);

        gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), FALSE);
        gtk_list_box_row_set_selectable(GTK_LIST_BOX_ROW(row), TRUE);
        page->rows[stage] = GTK_LIST_BOX_ROW(row);

        for (unsigned column = 0; column < DIAG_COLUMN_COUNT; ++column) {
            const char *text = column == DIAG_COLUMN_STAGE
                ? stage_names[stage] : "Unknown";
            GtkWidget *label = diagnostics_label(text);

            gtk_label_set_single_line_mode(GTK_LABEL(label), TRUE);
            if (column == DIAG_COLUMN_STAGE) {
                gtk_label_set_width_chars(GTK_LABEL(label), 18);
                gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
            } else {
                gtk_label_set_xalign(GTK_LABEL(label), 1.0f);
                gtk_widget_set_hexpand(label, TRUE);
                gtk_widget_add_css_class(label, "td-numeric");
            }

            gtk_size_group_add_widget(groups[column], label);
            gtk_box_append(GTK_BOX(line), label);
            page->cells[stage][column] = GTK_LABEL(label);
        }

        gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), line);
        gtk_list_box_append(page->table, row);
    }

    for (unsigned column = 0; column < DIAG_COLUMN_COUNT; ++column) {
        g_object_unref(groups[column]);
    }

    gtk_scrolled_window_set_policy(page->table_scroll,
                                   GTK_POLICY_AUTOMATIC,
                                   GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_min_content_height(page->table_scroll, 64);
    gtk_scrolled_window_set_child(page->table_scroll, table);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(header_scroll),
                                  header_line);
    gtk_scrolled_window_set_hadjustment(
        GTK_SCROLLED_WINDOW(header_scroll),
        gtk_scrolled_window_get_hadjustment(page->table_scroll));
    gtk_widget_set_vexpand(scroll, TRUE);
    gtk_widget_set_hexpand(scroll, TRUE);
    gtk_widget_set_vexpand(table_wrap, TRUE);
    gtk_widget_set_hexpand(table_wrap, TRUE);

    gtk_box_append(GTK_BOX(table_wrap), header_scroll);
    gtk_box_append(GTK_BOX(table_wrap), scroll);
    gtk_box_append(GTK_BOX(box), table_wrap);

    g_signal_connect(table, "map",
                     G_CALLBACK(diagnostics_table_mapped), page);

    return box;
}

static GtkWidget *diagnostics_build_log(DiagnosticsPage *page)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    GtkWidget *toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget *scroll = gtk_scrolled_window_new();
    GtkWidget *view = gtk_text_view_new();
    GtkWidget *follow = gtk_check_button_new_with_label("Follow");
    GtkWidget *clear = gtk_button_new_with_label("Clear log");
    GtkWidget *status = diagnostics_label("0 entries");
    GtkTextIter end;

    page->log_view = GTK_TEXT_VIEW(view);
    page->log_buffer = gtk_text_view_get_buffer(page->log_view);
    page->follow = GTK_CHECK_BUTTON(follow);
    page->clear = clear;
    page->log_status = GTK_LABEL(status);

    gtk_widget_add_css_class(status, "td-secondary");
    gtk_widget_add_css_class(view, "td-diagnostics-log");
    gtk_widget_add_css_class(scroll, "td-log-frame");

    gtk_check_button_set_active(page->follow, TRUE);
    gtk_widget_set_sensitive(clear, FALSE);

    gtk_box_append(GTK_BOX(toolbar), diagnostics_heading("Log"));
    gtk_box_append(GTK_BOX(toolbar), status);
    gtk_box_append(GTK_BOX(toolbar), follow);
    gtk_box_append(GTK_BOX(toolbar), clear);
    gtk_box_append(GTK_BOX(box), toolbar);

    gtk_text_view_set_editable(page->log_view, FALSE);
    gtk_text_view_set_monospace(page->log_view, TRUE);
    gtk_text_view_set_wrap_mode(page->log_view, GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_left_margin(page->log_view, 8);
    gtk_text_view_set_right_margin(page->log_view, 8);
    gtk_text_view_set_top_margin(page->log_view, 6);
    gtk_text_view_set_bottom_margin(page->log_view, 6);
    gtk_text_buffer_set_enable_undo(page->log_buffer, FALSE);
    tdc_ui_set_accessible_name(view, "Diagnostic log");

    gtk_text_buffer_get_end_iter(page->log_buffer, &end);
    page->log_end = gtk_text_buffer_create_mark(page->log_buffer,
                                                 NULL, &end, FALSE);
    page->warning_tag = gtk_text_buffer_create_tag(
        page->log_buffer, "td-warning",
        "weight", PANGO_WEIGHT_SEMIBOLD, NULL);
    page->error_tag = gtk_text_buffer_create_tag(
        page->log_buffer, "td-error",
        "weight", PANGO_WEIGHT_BOLD,
        "underline", PANGO_UNDERLINE_SINGLE, NULL);

    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                   GTK_POLICY_AUTOMATIC,
                                   GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_min_content_height(
        GTK_SCROLLED_WINDOW(scroll), 64);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), view);
    gtk_widget_set_vexpand(scroll, TRUE);
    gtk_widget_set_hexpand(scroll, TRUE);
    gtk_box_append(GTK_BOX(box), scroll);

    page->log_adjustment = gtk_scrolled_window_get_vadjustment(
        GTK_SCROLLED_WINDOW(scroll));

    g_signal_connect(page->log_adjustment, "value-changed",
                     G_CALLBACK(diagnostics_scroll_changed), page);
    g_signal_connect(follow, "toggled",
                     G_CALLBACK(diagnostics_follow_toggled), page);
    g_signal_connect(clear, "clicked",
                     G_CALLBACK(diagnostics_clear_clicked), page);

    return box;
}

static gboolean diagnostics_init_split_idle(gpointer user_data)
{
    DiagnosticsPage *page = user_data;
    int h;

    page->split_source = 0u;
    if (page->split_initialized || page->paned == NULL) {
        return G_SOURCE_REMOVE;
    }

    h = gtk_widget_get_height(GTK_WIDGET(page->paned));
    if (h > 140) {
        int pos = CLAMP((int)((double)h * 0.58), 100, h - 100);
        gtk_paned_set_position(page->paned, pos);
        page->split_initialized = true;
    }
    return G_SOURCE_REMOVE;
}

static void diagnostics_paned_mapped(GtkWidget *widget, gpointer user_data)
{
    DiagnosticsPage *page = user_data;

    (void)widget;

    if (!page->split_initialized && page->split_source == 0u) {
        page->split_source = g_idle_add(diagnostics_init_split_idle, page);
    }
}

static void diagnostics_page_free(gpointer data)
{
    DiagnosticsPage *page = data;

    if (page->log_source != 0u) {
        g_source_remove(page->log_source);
    }

    if (page->split_source != 0u) {
        g_source_remove(page->split_source);
    }

    if (page->chooser != NULL) {
        g_cancellable_cancel(page->chooser);
        g_clear_object(&page->chooser);
    }

    g_free(page);
}

GtkWidget *tdc_ui_diagnostics_page_create(TdcUiApp *app)
{
    DiagnosticsPage *page;
    GtkWidget *root;
    GtkWidget *paned;
    GtkWidget *table;
    GtkWidget *log;

    g_return_val_if_fail(app != NULL, NULL);

    page = g_new0(DiagnosticsPage, 1);
    root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    page->app = app;
    page->root = root;
    page->updating = true;
    page->focused_stage = TDC_STAGE_COUNT;

    g_object_set_data_full(G_OBJECT(root), DIAGNOSTICS_DATA_KEY,
                           page, diagnostics_page_free);

    gtk_widget_add_css_class(root, "td-page");
    gtk_widget_add_css_class(root, "td-diagnostics-page");
    gtk_widget_set_hexpand(root, TRUE);
    gtk_widget_set_vexpand(root, TRUE);

    gtk_box_append(GTK_BOX(root), diagnostics_build_toolbar(page));
    gtk_box_append(GTK_BOX(root), diagnostics_build_paths(page));

    paned = gtk_paned_new(GTK_ORIENTATION_VERTICAL);
    page->paned = GTK_PANED(paned);
    table = diagnostics_build_table(page);
    log = diagnostics_build_log(page);

    gtk_paned_set_start_child(GTK_PANED(paned), table);
    gtk_paned_set_end_child(GTK_PANED(paned), log);
    gtk_paned_set_resize_start_child(GTK_PANED(paned), TRUE);
    gtk_paned_set_resize_end_child(GTK_PANED(paned), TRUE);
    gtk_paned_set_shrink_start_child(GTK_PANED(paned), TRUE);
    gtk_paned_set_shrink_end_child(GTK_PANED(paned), TRUE);

    gtk_widget_set_hexpand(paned, TRUE);
    gtk_widget_set_vexpand(paned, TRUE);
    gtk_box_append(GTK_BOX(root), paned);

    g_signal_connect(paned, "map",
                     G_CALLBACK(diagnostics_paned_mapped), page);

    page->updating = false;
    diagnostics_update_actions(page);

    return root;
}

void tdc_ui_diagnostics_page_sync(TdcUiApp *app,
                                  const TdcStateSnapshot *snap,
                                  const TdcPresentation *pres)
{
    DiagnosticsPage *page;
    const TdcDiagnostics *diagnostics;
    char *rows;
    char *trace_text;

    g_return_if_fail(app != NULL);
    g_return_if_fail(snap != NULL);
    g_return_if_fail(pres != NULL);

    if (app->diagnostics_page == NULL) {
        return;
    }

    page = g_object_get_data(G_OBJECT(app->diagnostics_page),
                             DIAGNOSTICS_DATA_KEY);
    if (page == NULL) {
        return;
    }

    page->updating = true;
    page->shutting_down = snap->shutting_down;
    page->diagnostics_busy =
        snap->operations[TDC_OP_DIAGNOSTICS].active;
    diagnostics = &snap->diagnostics;

    diagnostics_sync_paths(page, &diagnostics->measurements);
    diagnostics_sync_metrics(page, &diagnostics->measurements);
    diagnostics_focus_stage(page, app->diagnostic_stage);
    diagnostics_sync_log(page, &diagnostics->log);

    page->trace_enabled = diagnostics->timing_trace_enabled;

    if (!page->choosing_trace) {
        gtk_toggle_button_set_active(page->trace, page->trace_enabled);
    }

    rows = diagnostics_u64(diagnostics->timing_trace_rows);
    trace_text = g_strdup_printf("%s · Rows %s",
                                 page->trace_enabled ? "On" : "Off",
                                 rows);
    diagnostics_set_label(page->trace_status, trace_text);
    g_free(trace_text);
    g_free(rows);

    diagnostics_update_actions(page);
    page->updating = false;
}
