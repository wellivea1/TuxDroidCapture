#include "ui_internal.h"
#include "tdc/outputs.h"

#define RECEIVER_DATA_KEY "tdc-receiver-dialog"

enum {
    RECEIVER_NODE_OPENED,
    RECEIVER_FORMAT_NEGOTIATED,
    RECEIVER_BUFFERS_RECEIVED,
    RECEIVER_STOPPED_SLATE,
    RECEIVER_LIVE_VIDEO,
    RECEIVER_PCM,
    RECEIVER_MUTE_SILENCE,
    RECEIVER_STOPPED_SILENCE,
    RECEIVER_BUFFER_COUNT,
    RECEIVER_DURATION,
    RECEIVER_FIELD_COUNT
};

typedef struct ReceiverOutput {
    TdcOutputKind kind;
    GtkLabel *identifier;
    GtkLabel *node;
    GtkLabel *result;
    GtkLabel *tier;
    GtkLabel *error;
    GtkLabel *fields[RECEIVER_FIELD_COUNT];
    GtkWidget *test;
    bool can_test;
} ReceiverOutput;

typedef struct ReceiverDialog {
    TdcUiApp *app;
    GtkWindow *window;
    ReceiverOutput outputs[2];
    GtkWidget *cancel;
    GtkWidget *close;
    GtkLabel *progress;
    TdcTestToken running_token;
    TdcOutputKind running_output;
    bool running;
    bool updating;
    bool shutting_down;
} ReceiverDialog;

static const char *const receiver_field_names[RECEIVER_FIELD_COUNT] = {
    [RECEIVER_NODE_OPENED] = "Node opened",
    [RECEIVER_FORMAT_NEGOTIATED] = "Format negotiated",
    [RECEIVER_BUFFERS_RECEIVED] = "Buffers received",
    [RECEIVER_STOPPED_SLATE] = "Stopped slate verified",
    [RECEIVER_LIVE_VIDEO] = "Live video verified",
    [RECEIVER_PCM] = "PCM verified",
    [RECEIVER_MUTE_SILENCE] = "Muted silence verified",
    [RECEIVER_STOPPED_SILENCE] = "Stopped silence verified",
    [RECEIVER_BUFFER_COUNT] = "Buffer count",
    [RECEIVER_DURATION] = "Duration (µs)"
};

static const char *const receiver_field_ids[RECEIVER_FIELD_COUNT] = {
    [RECEIVER_NODE_OPENED] = "node_opened",
    [RECEIVER_FORMAT_NEGOTIATED] = "format_negotiated",
    [RECEIVER_BUFFERS_RECEIVED] = "buffers_received",
    [RECEIVER_STOPPED_SLATE] = "stopped_slate_verified",
    [RECEIVER_LIVE_VIDEO] = "live_video_verified",
    [RECEIVER_PCM] = "pcm_verified",
    [RECEIVER_MUTE_SILENCE] = "mute_silence_verified",
    [RECEIVER_STOPPED_SILENCE] = "stopped_silence_verified",
    [RECEIVER_BUFFER_COUNT] = "buffers_received_count",
    [RECEIVER_DURATION] = "duration_us"
};

static bool receiver_interactive(const ReceiverDialog *dialog)
{
    return !dialog->updating
        && !dialog->app->syncing
        && !dialog->app->closing
        && !dialog->shutting_down;
}

static void receiver_set_label(GtkLabel *label, const char *text)
{
    if (g_strcmp0(gtk_label_get_text(label), text) != 0) {
        gtk_label_set_text(label, text);
    }
}

static GtkWidget *receiver_label(const char *text)
{
    GtkWidget *label = gtk_label_new(text);

    gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
    gtk_label_set_single_line_mode(GTK_LABEL(label), TRUE);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    gtk_widget_set_valign(label, GTK_ALIGN_CENTER);

    return label;
}

static GtkWidget *receiver_wrap_label(const char *text)
{
    GtkWidget *label = gtk_label_new(text);

    gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
    gtk_label_set_wrap(GTK_LABEL(label), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(label), PANGO_WRAP_WORD_CHAR);
    gtk_widget_set_valign(label, GTK_ALIGN_CENTER);

    return label;
}

static const char *receiver_measurement_state(TdcMeasurementState state)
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

static bool receiver_verified(TdcMetricBool metric)
{
    return metric.state == TDC_MEASUREMENT_VALUE && metric.value;
}

static void receiver_show_bool(GtkLabel *label, TdcMetricBool metric)
{
    const char *text;
    TdcStatusTone tone = TDC_TONE_NEUTRAL;

    if (metric.state == TDC_MEASUREMENT_VALUE) {
        text = metric.value ? "Yes" : "No";
        tone = metric.value ? TDC_TONE_SUCCESS : TDC_TONE_WARNING;
    } else {
        text = receiver_measurement_state(metric.state);
    }

    receiver_set_label(label, text);
    tdc_ui_set_tone(GTK_WIDGET(label), tone);
}

static void receiver_show_count(GtkLabel *label, TdcMetricU64 metric)
{
    if (metric.state == TDC_MEASUREMENT_VALUE) {
        char *text = g_strdup_printf("%" G_GUINT64_FORMAT,
                                     (guint64)metric.value);

        receiver_set_label(label, text);
        g_free(text);
    } else {
        receiver_set_label(label,
                           receiver_measurement_state(metric.state));
    }

    tdc_ui_set_tone(GTK_WIDGET(label), TDC_TONE_NEUTRAL);
}

static void receiver_show_evidence(ReceiverOutput *output,
                                   const TdcReceiverEvidence *evidence)
{
    receiver_show_bool(output->fields[RECEIVER_NODE_OPENED],
                       evidence->node_opened);
    receiver_show_bool(output->fields[RECEIVER_FORMAT_NEGOTIATED],
                       evidence->format_negotiated);
    receiver_show_bool(output->fields[RECEIVER_BUFFERS_RECEIVED],
                       evidence->buffers_received);
    receiver_show_bool(output->fields[RECEIVER_STOPPED_SLATE],
                       evidence->stopped_slate_verified);
    receiver_show_bool(output->fields[RECEIVER_LIVE_VIDEO],
                       evidence->live_video_verified);
    receiver_show_bool(output->fields[RECEIVER_PCM],
                       evidence->pcm_verified);
    receiver_show_bool(output->fields[RECEIVER_MUTE_SILENCE],
                       evidence->mute_silence_verified);
    receiver_show_bool(output->fields[RECEIVER_STOPPED_SILENCE],
                       evidence->stopped_silence_verified);
    receiver_show_count(output->fields[RECEIVER_BUFFER_COUNT],
                        evidence->buffers_received_count);
    receiver_show_count(output->fields[RECEIVER_DURATION],
                        evidence->duration_us);
}

static void receiver_clear_evidence(ReceiverOutput *output,
                                    const char *message)
{
    for (unsigned i = 0; i < RECEIVER_FIELD_COUNT; ++i) {
        receiver_set_label(output->fields[i], message);
        tdc_ui_set_tone(GTK_WIDGET(output->fields[i]), TDC_TONE_NEUTRAL);
    }
}

static const char *receiver_tier_label(TdcEvidenceTier tier)
{
    switch (tier) {
    case TDC_EVIDENCE_NONE:
        return "No verification evidence";
    case TDC_EVIDENCE_SYNTHETIC:
        return "Synthetic evidence only";
    case TDC_EVIDENCE_COMPONENT:
        return "Component evidence only";
    case TDC_EVIDENCE_LOCAL_RECEIVER:
        return "Independent local receiver";
    case TDC_EVIDENCE_EXTERNAL_APP:
        return "External application evidence";
    default:
        return "Unknown evidence source";
    }
}

static bool receiver_result_current(const TdcStateSnapshot *snap,
                                    const TdcPwNodeReport *node,
                                    const TdcReceiverTestResult *result,
                                    TdcOutputKind kind)
{
    if (result->state == TDC_TEST_NOT_REQUESTED
        || result->output != kind
        || result->token.test_rev == TDC_REVISION_NONE
        || node->registration != TDC_PW_REG_REGISTERED
        || node->node_id == TDC_NODE_ID_INVALID
        || result->token.tested_node_id != node->node_id
        || result->token.tested_session_gen
           != snap->revisions.session_gen) {
        return false;
    }

    if (snap->tested_output == kind) {
        if (snap->receiver_test == TDC_TEST_NOT_REQUESTED
            || !tdc_test_token_equal(result->token, snap->test_token)) {
            return false;
        }
    }

    return true;
}

static const char *receiver_passed_text(
    TdcOutputKind kind,
    const TdcReceiverTestResult *result,
    TdcStatusTone *tone)
{
    const TdcReceiverEvidence *evidence = &result->evidence;

    if (result->evidence_tier != TDC_EVIDENCE_LOCAL_RECEIVER) {
        *tone = TDC_TONE_WARNING;
        return "Local receipt unverified";
    }

    if (!receiver_verified(evidence->node_opened)
        || !receiver_verified(evidence->format_negotiated)
        || !receiver_verified(evidence->buffers_received)) {
        *tone = TDC_TONE_WARNING;

        if (evidence->buffers_received.state == TDC_MEASUREMENT_VALUE
            && !evidence->buffers_received.value) {
            return "No samples received";
        }

        return "Local receipt unverified";
    }

    if (kind == TDC_OUTPUT_CAMERA) {
        if (receiver_verified(evidence->live_video_verified)) {
            *tone = TDC_TONE_SUCCESS;
            return "Video received locally";
        }

        if (receiver_verified(evidence->stopped_slate_verified)) {
            *tone = TDC_TONE_SUCCESS;
            return "Stopped slate received locally";
        }

        *tone = TDC_TONE_INFO;
        return "Video buffers received · Content unverified";
    }

    if (receiver_verified(evidence->mute_silence_verified)) {
        *tone = TDC_TONE_SUCCESS;
        return "Audio received — output muted";
    }

    if (receiver_verified(evidence->stopped_silence_verified)) {
        *tone = TDC_TONE_SUCCESS;
        return "Stopped silence received locally";
    }

    if (receiver_verified(evidence->pcm_verified)) {
        *tone = TDC_TONE_SUCCESS;
        return "Audio received locally";
    }

    *tone = TDC_TONE_INFO;
    return "Audio buffers received · PCM unverified";
}

static const char *receiver_result_text(
    TdcOutputKind kind,
    TdcReceiverTestState state,
    const TdcReceiverTestResult *result,
    TdcStatusTone *tone)
{
    *tone = TDC_TONE_NEUTRAL;

    switch (state) {
    case TDC_TEST_NOT_REQUESTED:
        return "Not checked";

    case TDC_TEST_RUNNING:
        *tone = TDC_TONE_INFO;
        return "Testing…";

    case TDC_TEST_PASSED:
        if (result != NULL) {
            return receiver_passed_text(kind, result, tone);
        }

        *tone = TDC_TONE_WARNING;
        return "Local receipt unverified";

    case TDC_TEST_FAILED:
        *tone = TDC_TONE_ERROR;
        return kind == TDC_OUTPUT_CAMERA
            ? "Camera test failed" : "Microphone test failed";

    case TDC_TEST_INCONCLUSIVE:
        *tone = TDC_TONE_WARNING;

        if (result != NULL
            && ((result->evidence.buffers_received.state
                 == TDC_MEASUREMENT_VALUE
                 && !result->evidence.buffers_received.value)
                || (result->evidence.buffers_received_count.state
                    == TDC_MEASUREMENT_VALUE
                    && result->evidence.buffers_received_count.value
                       == 0u))) {
            return "No samples received";
        }

        return "Test inconclusive";

    case TDC_TEST_CANCELED:
        return "Test canceled";

    default:
        return "Unknown";
    }
}

static void receiver_sync_output(ReceiverDialog *dialog,
                                 ReceiverOutput *output,
                                 const TdcStateSnapshot *snap,
                                 const TdcPresentation *pres)
{
    bool camera = output->kind == TDC_OUTPUT_CAMERA;
    const TdcPwNodeReport *node = camera
        ? &snap->camera : &snap->microphone;
    const TdcReceiverTestResult *result = camera
        ? &snap->diagnostics.camera_test : &snap->diagnostics.mic_test;
    bool current = receiver_result_current(snap, node, result,
                                           output->kind);
    bool running = dialog->running
        && dialog->running_output == output->kind;
    const char *status = camera
        ? tdc_ui_camera_label(pres->camera)
        : tdc_ui_mic_label(pres->mic);
    TdcStatusTone node_tone = camera
        ? pres->camera_tone : pres->mic_tone;
    TdcReceiverTestState state = current
        ? result->state : TDC_TEST_NOT_REQUESTED;
    TdcStatusTone tone;
    const char *message;
    const char *button_text;
    char *node_text;

    if (node->registration == TDC_PW_REG_REGISTERED
        && node->node_id != TDC_NODE_ID_INVALID) {
        node_text = g_strdup_printf("%s · Node %u",
                                    status, (unsigned)node->node_id);
    } else {
        node_text = g_strdup_printf("%s · Node ID unavailable", status);
    }

    receiver_set_label(output->node, node_text);
    tdc_ui_set_tone(GTK_WIDGET(output->node), node_tone);
    g_free(node_text);

    if (running) {
        state = TDC_TEST_RUNNING;
    } else if (snap->tested_output == output->kind
               && snap->test_token.test_rev != TDC_REVISION_NONE
               && snap->test_token.tested_node_id == node->node_id
               && node->node_id != TDC_NODE_ID_INVALID
               && node->registration == TDC_PW_REG_REGISTERED
               && snap->test_token.tested_session_gen
                  == snap->revisions.session_gen) {
        state = snap->receiver_test;
    } else if (state == TDC_TEST_RUNNING) {
        state = TDC_TEST_NOT_REQUESTED;
        current = false;
    }

    message = receiver_result_text(output->kind, state,
                                   current ? result : NULL, &tone);
    receiver_set_label(output->result, message);
    tdc_ui_set_tone(GTK_WIDGET(output->result), tone);

    if (current && state != TDC_TEST_NOT_REQUESTED
        && result->state == state) {
        receiver_set_label(output->tier,
                           receiver_tier_label(result->evidence_tier));
        receiver_show_evidence(output, &result->evidence);

        if (result->error != TDC_OK
            && state != TDC_TEST_CANCELED) {
            receiver_set_label(output->error,
                               tdc_ui_error_label(result->error));
            gtk_widget_set_visible(GTK_WIDGET(output->error), TRUE);
        } else {
            gtk_widget_set_visible(GTK_WIDGET(output->error), FALSE);
        }
    } else {
        receiver_set_label(output->tier,
                           state == TDC_TEST_NOT_REQUESTED
                           ? "Not requested" : "Awaiting evidence");
        receiver_clear_evidence(output,
                                state == TDC_TEST_NOT_REQUESTED
                                ? "Not requested" : "Unknown");
        gtk_widget_set_visible(GTK_WIDGET(output->error), FALSE);
    }

    output->can_test = camera
        ? pres->can_test_camera : pres->can_test_microphone;

    if (running) {
        button_text = "Testing…";
    } else if (state == TDC_TEST_NOT_REQUESTED) {
        button_text = camera ? "Test camera" : "Test microphone";
    } else {
        button_text = "Test again";
    }

    if (g_strcmp0(gtk_button_get_label(GTK_BUTTON(output->test)),
                  button_text) != 0) {
        gtk_button_set_label(GTK_BUTTON(output->test), button_text);
    }

    gtk_widget_set_sensitive(output->test,
                             output->can_test
                             && !dialog->running
                             && !dialog->shutting_down);
}

static void receiver_start_clicked(GtkButton *button, gpointer user_data)
{
    ReceiverDialog *dialog = user_data;
    ReceiverOutput *output;
    TdcCommand cmd = { .kind = TDC_CMD_START_RECEIVER_TEST };

    if (!receiver_interactive(dialog) || dialog->running) {
        return;
    }

    output = GTK_WIDGET(button) == dialog->outputs[TDC_OUTPUT_CAMERA].test
        ? &dialog->outputs[TDC_OUTPUT_CAMERA]
        : &dialog->outputs[TDC_OUTPUT_MICROPHONE];

    if (!output->can_test) {
        return;
    }

    cmd.issued_at_us = (uint64_t)g_get_monotonic_time();
    cmd.data.receiver_test.output = output->kind;

    (void)tdc_ui_dispatch(dialog->app, &cmd);
}

static void receiver_cancel(ReceiverDialog *dialog)
{
    TdcCommand cmd = { .kind = TDC_CMD_CANCEL_RECEIVER_TEST };
    const TdcStateSnapshot *snap;

    if (!receiver_interactive(dialog) || !dialog->running) {
        return;
    }

    snap = tdc_controller_snapshot(dialog->app->controller);

    if (snap == NULL
        || snap->receiver_test != TDC_TEST_RUNNING
        || snap->tested_output != dialog->running_output
        || !tdc_test_token_equal(snap->test_token,
                                 dialog->running_token)) {
        return;
    }

    cmd.issued_at_us = (uint64_t)g_get_monotonic_time();
    cmd.data.cancel_test = dialog->running_token;

    (void)tdc_ui_dispatch(dialog->app, &cmd);
}

static void receiver_cancel_clicked(GtkButton *button, gpointer user_data)
{
    (void)button;
    receiver_cancel(user_data);
}

static void receiver_close_clicked(GtkButton *button, gpointer user_data)
{
    ReceiverDialog *dialog = user_data;

    (void)button;

    if (!dialog->app->syncing && !dialog->updating) {
        gtk_window_close(dialog->window);
    }
}

static gboolean receiver_close_requested(GtkWindow *window,
                                          gpointer user_data)
{
    ReceiverDialog *dialog = user_data;

    (void)window;

    if (receiver_interactive(dialog) && dialog->running) {
        receiver_cancel(dialog);
    }

    return FALSE;
}

static void receiver_destroyed(GtkWidget *widget, gpointer user_data)
{
    ReceiverDialog *dialog = user_data;
    TdcUiApp *app = dialog->app;

    if (app->receiver_dialog == GTK_WINDOW(widget)) {
        app->receiver_dialog = NULL;
    }
}

static GtkWidget *receiver_build_output(ReceiverDialog *dialog,
                                        TdcOutputKind kind)
{
    ReceiverOutput *output = &dialog->outputs[kind];
    bool camera = kind == TDC_OUTPUT_CAMERA;
    const char *name = camera ? TDC_PW_CAMERA_DESC : TDC_PW_MIC_DESC;
    const char *node_name = camera
        ? TDC_PW_CAMERA_NODE_NAME : TDC_PW_MIC_NODE_NAME;
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
    GtkWidget *title = receiver_label(name);
    GtkWidget *identifier = receiver_label(node_name);
    GtkWidget *node = receiver_label("Unknown");
    GtkWidget *result = receiver_wrap_label("Not checked");
    GtkWidget *tier = receiver_label("Not requested");
    GtkWidget *error = receiver_wrap_label("");
    GtkWidget *spacer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *test = gtk_button_new_with_label(
        camera ? "Test camera" : "Test microphone");

    output->kind = kind;
    output->identifier = GTK_LABEL(identifier);
    output->node = GTK_LABEL(node);
    output->result = GTK_LABEL(result);
    output->tier = GTK_LABEL(tier);
    output->error = GTK_LABEL(error);
    output->test = test;

    gtk_widget_add_css_class(box, "td-section");
    gtk_widget_add_css_class(title, "td-section-title");
    gtk_widget_add_css_class(identifier, "td-secondary");
    gtk_widget_add_css_class(tier, "td-secondary");
    gtk_widget_add_css_class(result, "td-section-title");

    gtk_label_set_selectable(GTK_LABEL(identifier), TRUE);
    gtk_label_set_selectable(GTK_LABEL(node), TRUE);
    gtk_widget_set_focusable(identifier, FALSE);
    gtk_widget_set_focusable(node, FALSE);
    gtk_widget_set_hexpand(box, TRUE);
    gtk_widget_set_vexpand(spacer, TRUE);
    gtk_widget_set_margin_top(test, 4);
    gtk_widget_set_sensitive(test, FALSE);
    gtk_widget_set_visible(error, FALSE);
    tdc_ui_set_tone(error, TDC_TONE_ERROR);

    tdc_ui_set_accessible_name(
        test, camera ? "Test TuxDroid Camera locally"
                     : "Test TuxDroid Microphone locally");

    gtk_box_append(GTK_BOX(box), title);
    gtk_box_append(GTK_BOX(box), identifier);
    gtk_box_append(GTK_BOX(box), node);
    gtk_box_append(GTK_BOX(box), result);
    gtk_box_append(GTK_BOX(box), tier);
    gtk_box_append(GTK_BOX(box), error);
    gtk_box_append(GTK_BOX(box), spacer);
    gtk_box_append(GTK_BOX(box), test);

    g_signal_connect(test, "clicked",
                     G_CALLBACK(receiver_start_clicked), dialog);

    return box;
}

static GtkWidget *receiver_build_evidence(ReceiverDialog *dialog)
{
    GtkWidget *grid = gtk_grid_new();
    GtkWidget *heading = receiver_label("Local receiver evidence");
    GtkWidget *camera = receiver_label("Camera");
    GtkWidget *microphone = receiver_label("Microphone");

    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 4);
    gtk_widget_add_css_class(grid, "td-evidence-table");

    gtk_widget_add_css_class(heading, "td-evidence-heading");
    gtk_widget_add_css_class(camera, "td-evidence-heading");
    gtk_widget_add_css_class(microphone, "td-evidence-heading");

    gtk_grid_attach(GTK_GRID(grid), heading, 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), camera, 1, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), microphone, 2, 0, 1, 1);

    for (unsigned field = 0; field < RECEIVER_FIELD_COUNT; ++field) {
        GtkWidget *name = receiver_label(receiver_field_names[field]);

        gtk_widget_add_css_class(name, "td-muted");
        gtk_widget_set_tooltip_text(name, receiver_field_ids[field]);
        gtk_grid_attach(GTK_GRID(grid), name,
                        0, (int)field + 1, 1, 1);

        for (unsigned index = 0; index < 2u; ++index) {
            ReceiverOutput *output = &dialog->outputs[index];
            GtkWidget *value = receiver_label("Not requested");
            char *accessible = g_strdup_printf(
                "%s · %s",
                index == TDC_OUTPUT_CAMERA ? "Camera" : "Microphone",
                receiver_field_names[field]);

            gtk_widget_set_hexpand(value, TRUE);
            gtk_label_set_selectable(GTK_LABEL(value), TRUE);
            tdc_ui_set_accessible_name(value, accessible);
            gtk_widget_set_tooltip_text(value, receiver_field_ids[field]);
            g_free(accessible);

            output->fields[field] = GTK_LABEL(value);
            gtk_grid_attach(GTK_GRID(grid), value,
                            (int)index + 1, (int)field + 1, 1, 1);
        }
    }

    return grid;
}

static GtkWidget *receiver_build_content(ReceiverDialog *dialog)
{
    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *scroll = gtk_scrolled_window_new();
    GtkWidget *content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    GtkWidget *outputs = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    GtkWidget *title = receiver_label("Test input");
    GtkWidget *description = receiver_wrap_label(
        "The local test client opens only the selected TuxDroid "
        "PipeWire output. Camera and microphone tests run independently.");
    GtkWidget *scope = receiver_wrap_label(
        "Successful local reception confirms publication through the "
        "PipeWire daemon. Browser and conferencing application permissions "
        "and device selections remain unknown.");
    GtkWidget *footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget *progress = receiver_label("");
    GtkWidget *cancel = gtk_button_new_with_label("Cancel test");
    GtkWidget *close = gtk_button_new_with_label("Close");

    dialog->cancel = cancel;
    dialog->close = close;
    dialog->progress = GTK_LABEL(progress);

    gtk_widget_add_css_class(root, "td-receiver-dialog");
    gtk_widget_add_css_class(title, "td-page-title");
    gtk_widget_add_css_class(description, "td-hint");
    gtk_widget_add_css_class(scope, "td-hint");
    gtk_widget_add_css_class(footer, "td-page-footer");

    gtk_widget_set_valign(content, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(content), title);
    gtk_box_append(GTK_BOX(content), description);

    gtk_box_set_homogeneous(GTK_BOX(outputs), TRUE);
    gtk_box_append(GTK_BOX(outputs),
                   receiver_build_output(dialog, TDC_OUTPUT_CAMERA));
    gtk_box_append(GTK_BOX(outputs),
                   receiver_build_output(dialog, TDC_OUTPUT_MICROPHONE));

    gtk_box_append(GTK_BOX(content), outputs);
    gtk_box_append(GTK_BOX(content),
                   gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    gtk_box_append(GTK_BOX(content), receiver_build_evidence(dialog));

    /*
     * The frozen receiver interface supplies evidence, not frame payloads
     * or received audio samples. The capture preview and phone microphone
     * meter cannot be used as independent receiver observations.
     */
    gtk_box_append(GTK_BOX(content), scope);

    gtk_widget_add_css_class(scroll, "td-page");
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                   GTK_POLICY_NEVER,
                                   GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_min_content_height(
        GTK_SCROLLED_WINDOW(scroll), 180);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), content);
    gtk_widget_set_hexpand(scroll, TRUE);
    gtk_widget_set_vexpand(scroll, TRUE);
    gtk_box_append(GTK_BOX(root), scroll);

    gtk_widget_set_hexpand(progress, TRUE);
    gtk_widget_set_visible(cancel, FALSE);
    gtk_widget_set_valign(cancel, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(close, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(footer), progress);
    gtk_box_append(GTK_BOX(footer), cancel);
    gtk_box_append(GTK_BOX(footer), close);

    gtk_box_append(GTK_BOX(root), footer);

    g_signal_connect(cancel, "clicked",
                     G_CALLBACK(receiver_cancel_clicked), dialog);
    g_signal_connect(close, "clicked",
                     G_CALLBACK(receiver_close_clicked), dialog);

    return root;
}

void tdc_ui_receiver_dialog_present(TdcUiApp *app,
                                    TdcOutputKind initial_output)
{
    ReceiverDialog *dialog;
    GtkWindow *window;
    const TdcStateSnapshot *snap;
    TdcPresentation pres;
    GtkWidget *focus;

    g_return_if_fail(app != NULL);
    g_return_if_fail(app->window != NULL);

    if (app->closing) {
        return;
    }

    if (initial_output != TDC_OUTPUT_CAMERA
        && initial_output != TDC_OUTPUT_MICROPHONE) {
        initial_output = TDC_OUTPUT_CAMERA;
    }

    if (app->receiver_dialog == NULL) {
        GtkWidget *content;

        dialog = g_new0(ReceiverDialog, 1);
        window = GTK_WINDOW(gtk_window_new());

        dialog->app = app;
        dialog->window = window;
        dialog->updating = true;
        app->receiver_dialog = window;

        g_object_set_data_full(G_OBJECT(window), RECEIVER_DATA_KEY,
                               dialog, g_free);

        int parent_w = gtk_widget_get_width(GTK_WIDGET(app->window));
        int parent_h = gtk_widget_get_height(GTK_WIDGET(app->window));
        int dlg_w = parent_w > 560 ? MIN(700, parent_w - 32) : 640;
        int dlg_h = parent_h > 440 ? MIN(640, parent_h - 48) : 492;

        gtk_window_set_title(window, "Test input");
        gtk_window_set_icon_name(window, "io.github.wellivea1.TuxDroidCapture");
        gtk_window_set_transient_for(window, GTK_WINDOW(app->window));
        gtk_window_set_destroy_with_parent(window, TRUE);
        gtk_window_set_modal(window, FALSE);
        gtk_window_set_default_size(window, MAX(dlg_w, 520), MAX(dlg_h, 400));
        gtk_window_set_resizable(window, TRUE);

        if (app->gtk_app != NULL) {
            gtk_window_set_application(window, app->gtk_app);
        }

        g_signal_connect(window, "destroy",
                         G_CALLBACK(receiver_destroyed), dialog);
        g_signal_connect(window, "close-request",
                         G_CALLBACK(receiver_close_requested), dialog);

        content = receiver_build_content(dialog);
        gtk_window_set_child(window, content);
        tdc_ui_theme_style_window(app, window);
        dialog->updating = false;
    } else {
        window = app->receiver_dialog;
        dialog = g_object_get_data(G_OBJECT(window), RECEIVER_DATA_KEY);

        if (dialog == NULL) {
            return;
        }
    }

    snap = tdc_controller_snapshot(app->controller);
    if (snap != NULL) {
        pres = tdc_presentation_from_snapshot(snap);
        tdc_ui_receiver_dialog_sync(app, snap, &pres);
    }

    gtk_window_present(window);

    /* Clear any default text selection on selectable node identifiers. */
    for (unsigned i = 0; i < 2u; ++i) {
        if (dialog->outputs[i].identifier != NULL) {
            gtk_label_select_region(dialog->outputs[i].identifier, 0, 0);
        }
        if (dialog->outputs[i].node != NULL) {
            gtk_label_select_region(dialog->outputs[i].node, 0, 0);
        }
    }

    focus = dialog->running
        ? dialog->cancel : dialog->outputs[initial_output].test;

    if (!gtk_widget_get_sensitive(focus)
        || !gtk_widget_get_visible(focus)) {
        focus = dialog->close;
    }

    gtk_widget_grab_focus(focus);
}

void tdc_ui_receiver_dialog_sync(TdcUiApp *app,
                                 const TdcStateSnapshot *snap,
                                 const TdcPresentation *pres)
{
    ReceiverDialog *dialog;

    g_return_if_fail(app != NULL);
    g_return_if_fail(snap != NULL);
    g_return_if_fail(pres != NULL);

    if (app->receiver_dialog == NULL) {
        return;
    }

    dialog = g_object_get_data(G_OBJECT(app->receiver_dialog),
                               RECEIVER_DATA_KEY);
    if (dialog == NULL) {
        return;
    }

    dialog->updating = true;
    dialog->shutting_down = snap->shutting_down;
    dialog->running = snap->receiver_test == TDC_TEST_RUNNING
        && (snap->tested_output == TDC_OUTPUT_CAMERA
            || snap->tested_output == TDC_OUTPUT_MICROPHONE);
    dialog->running_output = snap->tested_output;
    dialog->running_token = snap->test_token;

    receiver_sync_output(dialog, &dialog->outputs[TDC_OUTPUT_CAMERA],
                         snap, pres);
    receiver_sync_output(dialog, &dialog->outputs[TDC_OUTPUT_MICROPHONE],
                         snap, pres);

    gtk_widget_set_visible(dialog->cancel, dialog->running);
    gtk_widget_set_sensitive(dialog->cancel,
                             dialog->running
                             && !dialog->shutting_down
                             && dialog->running_token.test_rev
                                != TDC_REVISION_NONE);

    if (dialog->running) {
        receiver_set_label(dialog->progress,
                           dialog->running_output == TDC_OUTPUT_CAMERA
                           ? "Testing TuxDroid Camera…"
                           : "Testing TuxDroid Microphone…");
        tdc_ui_set_tone(GTK_WIDGET(dialog->progress), TDC_TONE_INFO);
    } else if (!pres->can_test_camera && !pres->can_test_microphone) {
        receiver_set_label(dialog->progress,
                           "No PipeWire output is currently testable.");
        tdc_ui_set_tone(GTK_WIDGET(dialog->progress), TDC_TONE_WARNING);
    } else {
        receiver_set_label(dialog->progress,
                           "Receiving application · Local test client");
        tdc_ui_set_tone(GTK_WIDGET(dialog->progress), TDC_TONE_NEUTRAL);
    }

    dialog->updating = false;
}
