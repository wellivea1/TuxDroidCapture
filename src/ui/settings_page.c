#include "ui_internal.h"
#include "tdc/outputs.h"

#include <string.h>

#define SETTINGS_DATA_KEY "tdc-settings-page"

typedef struct SettingsPage SettingsPage;

typedef struct DependencyEditor {
    SettingsPage *page;
    TdcSetting setting;
    GtkDropDown *mode;
    GtkWidget *path;
    bool pending;
} DependencyEditor;

struct SettingsPage {
    TdcUiApp *app;
    GtkWidget *root;
    GtkWidget *controls[TDC_SETTING_COUNT];
    GtkSizeGroup *caption_group;
    GtkSizeGroup *timing_group;

    GtkLabel *node_status[2];
    GtkWidget *retry[2];

    GtkWidget *device_entry;
    GtkWidget *device_set;
    GtkLabel *device_note;
    GtkLabel *loopback_status;
    GtkLabel *loopback_runtime;
    GtkWidget *probe_button;
    GtkWidget *copy_command;
    TdcV4l2Inventory inventory;
    TdcError probe_error;
    bool probing;
    bool inventory_valid;
    bool device_pending;
    char configured_device[TDC_V4L2_DEVICE_MAX];

    GtkLabel *active_options;
    GtkStringList *format_model;
    TdcPreferredOutputFormat extra_format;
    bool has_extra_format;

    GtkWidget *dependency_box;
    DependencyEditor dependencies[2];
    GtkLabel *dependency_status;
    GtkWidget *apply;
    GtkWidget *discard;

    GtkWidget *protection;
    GtkLabel *save_status;
    GtkWidget *save;

    bool updating;
    bool can_apply;
    bool dependency_changes;
    bool dependency_locked;
    bool write_protected;
    bool saving;
    bool shutting_down;
};

static const TdcPreferredOutputFormat output_formats[] = {
    { 1280u, 720u, 30u },
    { 1920u, 1080u, 30u },
    { 1920u, 1080u, 60u },
    { 3840u, 2160u, 30u }
};

static const char *const scaler_names[] = {
    "EWA Lanczos Sharp",
    "Lanczos 3",
    "Bilinear",
    "Nearest",
    NULL
};

static const char *const pacing_names[] = {
    "Smooth",
    "Minimum latency",
    NULL
};

static const char *const appearance_names[] = {
    "System",
    "Light",
    "Dark",
    NULL
};

static const char *const dependency_modes[] = {
    "Default",
    "Custom",
    NULL
};

static bool settings_interactive(const SettingsPage *page)
{
    return !page->updating
        && !page->app->syncing
        && !page->app->closing
        && !page->shutting_down;
}

static TdcError settings_dispatch(SettingsPage *page, TdcCommand *cmd)
{
    if (!settings_interactive(page)) {
        return TDC_ERR_INVALID_STATE;
    }

    cmd->issued_at_us = (uint64_t)g_get_monotonic_time();
    return tdc_ui_dispatch(page->app, cmd);
}

static void settings_set_label(GtkLabel *label, const char *text)
{
    if (g_strcmp0(gtk_label_get_text(label), text) != 0) {
        gtk_label_set_text(label, text);
    }
}

static GtkWidget *settings_label(const char *text)
{
    GtkWidget *label = gtk_label_new(text);

    gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
    gtk_label_set_single_line_mode(GTK_LABEL(label), TRUE);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    gtk_widget_set_valign(label, GTK_ALIGN_CENTER);
    return label;
}

static GtkWidget *settings_wrap_label(const char *text)
{
    GtkWidget *label = gtk_label_new(text);

    gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
    gtk_label_set_wrap(GTK_LABEL(label), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(label), PANGO_WRAP_WORD_CHAR);
    gtk_widget_set_valign(label, GTK_ALIGN_CENTER);
    return label;
}

static GtkWidget *settings_note(GtkWidget *parent, const char *text)
{
    GtkWidget *label = settings_wrap_label(text);

    gtk_widget_add_css_class(label, "td-hint");
    gtk_box_append(GTK_BOX(parent), label);
    return label;
}

static GtkWidget *settings_section(GtkWidget *parent, const char *title)
{
    GtkWidget *section = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    GtkWidget *heading = settings_label(title);

    gtk_widget_add_css_class(section, "td-section");
    gtk_widget_add_css_class(heading, "td-section-title");

    gtk_box_append(GTK_BOX(section), heading);
    gtk_box_append(GTK_BOX(parent), section);

    return section;
}

static GtkWidget *settings_row(SettingsPage *page,
                               GtkWidget *parent,
                               const char *caption)
{
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);

    gtk_widget_add_css_class(row, "td-field-row");
    if (caption != NULL) {
        GtkWidget *label = settings_label(caption);

        gtk_widget_set_size_request(label, 168, -1);
        if (page != NULL && page->caption_group != NULL) {
            gtk_size_group_add_widget(page->caption_group, label);
        }
        gtk_box_append(GTK_BOX(row), label);
    }

    gtk_box_append(GTK_BOX(parent), row);
    return row;
}

static GtkWidget *settings_spacer(void)
{
    GtkWidget *spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);

    gtk_widget_set_hexpand(spacer, TRUE);
    return spacer;
}

static void settings_timing(SettingsPage *page,
                            GtkWidget *row,
                            TdcSetting setting)
{
    const char *text = tdc_setting_timing(setting) == TDC_TIMING_LIVE
        ? "Live" : "Next start";
    GtkWidget *label = gtk_label_new(text);

    gtk_widget_add_css_class(label, "td-timing");
    gtk_label_set_single_line_mode(GTK_LABEL(label), TRUE);
    gtk_label_set_xalign(GTK_LABEL(label), 1.0f);
    if (page != NULL && page->timing_group != NULL) {
        gtk_size_group_add_widget(page->timing_group, label);
    }
    gtk_box_append(GTK_BOX(row), label);
}

static GtkWidget *settings_dropdown(const char *const *choices)
{
    GtkStringList *model = gtk_string_list_new(choices);
    GtkWidget *drop = gtk_drop_down_new(G_LIST_MODEL(model), NULL);

    tdc_ui_dropdown_set_ellipsized(GTK_DROP_DOWN(drop), 28);
    gtk_widget_set_size_request(drop, 230, -1);
    return drop;
}

static char *settings_format_text(TdcPreferredOutputFormat format)
{
    return g_strdup_printf("%u × %u / %u fps",
                           (unsigned)format.width,
                           (unsigned)format.height,
                           (unsigned)format.fps);
}

static bool settings_format_equal(TdcPreferredOutputFormat a,
                                  TdcPreferredOutputFormat b)
{
    return a.width == b.width
        && a.height == b.height
        && a.fps == b.fps;
}

static void settings_update_buttons(SettingsPage *page)
{
    bool pending = page->dependencies[0].pending
        || page->dependencies[1].pending;

    gtk_widget_set_sensitive(page->apply,
                             page->can_apply
                             && !pending
                             && !page->dependency_locked
                             && !page->shutting_down);
    gtk_widget_set_sensitive(page->discard,
                             (page->dependency_changes || pending)
                             && !page->dependency_locked
                             && !page->shutting_down);
    gtk_widget_set_sensitive(page->device_set,
                             page->device_pending
                             && !page->shutting_down);
    gtk_widget_set_sensitive(page->save,
                             !page->write_protected
                             && !page->saving
                             && !page->device_pending
                             && !page->shutting_down);
    if (page->probe_button != NULL) {
        gtk_widget_set_sensitive(page->probe_button,
                                 !page->probing && !page->shutting_down);
    }
    if (page->copy_command != NULL) {
        gtk_widget_set_sensitive(page->copy_command,
                                 !page->shutting_down
                                 && !page->probing
                                 && page->inventory_valid
                                 && !page->inventory.module_loaded
                                 && page->inventory.suggested_modprobe[0] != '\0');
    }
}

static void settings_control_changed(GObject *object,
                                     GParamSpec *pspec,
                                     gpointer user_data)
{
    SettingsPage *page = user_data;
    TdcSetting setting;
    TdcCommand cmd = { .kind = TDC_CMD_PATCH_SETTING };
    guint selected = GTK_INVALID_LIST_POSITION;

    (void)pspec;

    if (!settings_interactive(page)) {
        return;
    }

    setting = (TdcSetting)GPOINTER_TO_INT(
        g_object_get_data(object, "tdc-setting"));

    cmd.data.patch.setting = setting;

    if (GTK_IS_DROP_DOWN(object)) {
        selected = gtk_drop_down_get_selected(GTK_DROP_DOWN(object));
        if (selected == GTK_INVALID_LIST_POSITION) {
            return;
        }
    }

    switch (setting) {
    case TDC_SETTING_PREFERRED_OUTPUT_FORMAT:
        if (selected < G_N_ELEMENTS(output_formats)) {
            cmd.data.patch.value.preferred_output =
                output_formats[selected];
        } else if (page->has_extra_format
                   && selected == G_N_ELEMENTS(output_formats)) {
            cmd.data.patch.value.preferred_output = page->extra_format;
        } else {
            return;
        }
        break;

    case TDC_SETTING_PRESENTATION_PACING:
        if (selected > (guint)TDC_PACING_MINIMUM) {
            return;
        }
        cmd.data.patch.value.pacing = (TdcPacing)selected;
        break;

    case TDC_SETTING_PREVIEW_SCALER:
    case TDC_SETTING_OUTPUT_SCALER:
        if (selected > (guint)TDC_SCALER_NEAREST) {
            return;
        }
        cmd.data.patch.value.scaler = (TdcScaler)selected;
        break;

    case TDC_SETTING_APPEARANCE:
        if (selected > (guint)TDC_COLOR_DARK) {
            return;
        }
        cmd.data.patch.value.color_scheme = (TdcColorScheme)selected;
        break;

    case TDC_SETTING_V4L2_ENABLED:
        cmd.data.patch.value.bool_value =
            gtk_switch_get_active(GTK_SWITCH(object));
        break;

    case TDC_SETTING_AUTO_SELECT:
    case TDC_SETTING_SELECT_AFTER_CONNECT:
    case TDC_SETTING_BOUNDED_RECONNECT:
        cmd.data.patch.value.bool_value =
            gtk_check_button_get_active(GTK_CHECK_BUTTON(object));
        break;

    default:
        return;
    }

    if (settings_dispatch(page, &cmd) != TDC_OK) {
        tdc_ui_refresh_all(page->app);
    }
}

static void settings_bind_control(SettingsPage *page,
                                  GtkWidget *widget,
                                  TdcSetting setting,
                                  const char *signal,
                                  const char *name)
{
    page->controls[setting] = widget;
    g_object_set_data(G_OBJECT(widget), "tdc-setting",
                      GINT_TO_POINTER((int)setting));
    tdc_ui_set_accessible_name(widget, name);
    g_signal_connect(widget, signal,
                     G_CALLBACK(settings_control_changed), page);
}

static void settings_add_dropdown(SettingsPage *page,
                                  GtkWidget *parent,
                                  const char *caption,
                                  TdcSetting setting,
                                  const char *const *choices)
{
    GtkWidget *row = settings_row(page, parent, caption);
    GtkWidget *dropdown = settings_dropdown(choices);

    gtk_widget_set_hexpand(dropdown, FALSE);
    gtk_widget_set_halign(dropdown, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(row), dropdown);
    gtk_box_append(GTK_BOX(row), settings_spacer());
    settings_timing(page, row, setting);
    settings_bind_control(page, dropdown, setting,
                          "notify::selected", caption);
}

static void settings_add_check(SettingsPage *page,
                               GtkWidget *parent,
                               const char *caption,
                               TdcSetting setting)
{
    GtkWidget *row = settings_row(page, parent, NULL);
    GtkWidget *check = gtk_check_button_new_with_label(caption);

    gtk_widget_set_hexpand(check, TRUE);
    gtk_box_append(GTK_BOX(row), check);
    settings_timing(page, row, setting);
    settings_bind_control(page, check, setting,
                          "notify::active", caption);
}

static void settings_retry_clicked(GtkButton *button, gpointer user_data)
{
    SettingsPage *page = user_data;
    TdcCommand cmd = { .kind = TDC_CMD_RETRY_OUTPUT };

    if (!settings_interactive(page)) {
        return;
    }

    cmd.data.retry_output =
        GTK_WIDGET(button) == page->retry[TDC_OUTPUT_MICROPHONE]
        ? TDC_OUTPUT_MICROPHONE : TDC_OUTPUT_CAMERA;

    (void)settings_dispatch(page, &cmd);
}

static void settings_add_node(SettingsPage *page,
                              GtkWidget *parent,
                              TdcOutputKind output,
                              const char *name,
                              const char *node_name)
{
    GtkWidget *row = settings_row(page, parent, NULL);
    GtkWidget *description = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    GtkWidget *title = settings_label(name);
    GtkWidget *identifier = settings_label(node_name);
    GtkWidget *status = settings_wrap_label("Unknown");
    GtkWidget *retry = gtk_button_new_with_label("Retry output");
    char *accessible = g_strdup_printf("Retry %s output", name);

    gtk_widget_add_css_class(title, "td-section-title");
    gtk_widget_add_css_class(identifier, "td-secondary");
    gtk_widget_add_css_class(status, "td-status-value");
    gtk_label_set_selectable(GTK_LABEL(identifier), TRUE);
    gtk_label_set_selectable(GTK_LABEL(status), TRUE);
    /* Prevent Tab/page-switch auto-focus from blue-highlighting static labels */
    gtk_widget_set_focusable(identifier, FALSE);
    gtk_widget_set_focusable(status, FALSE);
    gtk_label_set_xalign(GTK_LABEL(status), 1.0f);
    gtk_label_set_width_chars(GTK_LABEL(status), 22);
    gtk_label_set_max_width_chars(GTK_LABEL(status), 44);

    gtk_widget_set_hexpand(description, TRUE);
    gtk_widget_set_valign(retry, GTK_ALIGN_CENTER);

    gtk_box_append(GTK_BOX(description), title);
    gtk_box_append(GTK_BOX(description), identifier);
    gtk_box_append(GTK_BOX(row), description);
    gtk_box_append(GTK_BOX(row), status);
    gtk_box_append(GTK_BOX(row), retry);

    page->node_status[output] = GTK_LABEL(status);
    page->retry[output] = retry;
    tdc_ui_set_accessible_name(retry, accessible);
    g_free(accessible);

    g_signal_connect(retry, "clicked",
                     G_CALLBACK(settings_retry_clicked), page);
}

static void settings_sync_node(SettingsPage *page,
                               TdcOutputKind output,
                               const TdcPwNodeReport *node,
                               const char *status,
                               TdcStatusTone tone)
{
    GString *text = g_string_new(status);

    if (node->registration == TDC_PW_REG_REGISTERED
        && node->node_id != TDC_NODE_ID_INVALID) {
        g_string_append_printf(text, " · Node %u",
                               (unsigned)node->node_id);
    } else {
        g_string_append(text, " · Node ID unavailable");
    }

    if (node->error != TDC_OK) {
        g_string_append_printf(text, "\n%s",
                               tdc_ui_error_label(node->error));
    }

    settings_set_label(page->node_status[output], text->str);
    tdc_ui_set_tone(GTK_WIDGET(page->node_status[output]), tone);
    gtk_widget_set_sensitive(
        page->retry[output],
        !page->shutting_down
        && node->registration != TDC_PW_REG_REGISTERING
        && node->registration != TDC_PW_REG_REGISTERED);

    g_string_free(text, TRUE);
}

static const char *settings_loopback_runtime(TdcV4l2State state)
{
    switch (state) {
    case TDC_V4L2_DISABLED:
        return "Off";
    case TDC_V4L2_OPENING:
        return "Opening…";
    case TDC_V4L2_READY:
        return "Available";
    case TDC_V4L2_STREAMING:
        return "Streaming";
    case TDC_V4L2_BUSY:
        return "Device busy";
    case TDC_V4L2_UNAVAILABLE:
        return "Unavailable";
    case TDC_V4L2_FAILED:
        return "Output failed";
    default:
        return "Unknown";
    }
}

static bool settings_command_available(const SettingsPage *page)
{
    const TdcV4l2Inventory *inventory = &page->inventory;

    if (page->probing || !page->inventory_valid
        || inventory->module_loaded
        || inventory->suggested_modprobe[0] == '\0') {
        return false;
    }

    for (size_t i = 0; i < inventory->count
         && i < TDC_MAX_V4L2_DEVICES; ++i) {
        if (inventory->devices[i].video_nr
            == inventory->suggested_video_nr) {
            return false;
        }
    }

    return true;
}

static void settings_render_inventory(SettingsPage *page)
{
    const TdcV4l2Inventory *inventory = &page->inventory;
    const char *path = gtk_editable_get_text(
        GTK_EDITABLE(page->device_entry));
    const TdcV4l2DeviceInfo *selected = NULL;
    GString *text = g_string_new(NULL);
    TdcStatusTone tone = TDC_TONE_NEUTRAL;

    if (page->probing) {
        g_string_append(text, "Checking v4l2loopback…");
    } else if (!page->inventory_valid) {
        g_string_append_printf(text, "Probe unavailable · %s",
                               tdc_ui_error_label(page->probe_error));
        tone = TDC_TONE_WARNING;
    } else if (!inventory->module_loaded) {
        g_string_append(text, inventory->module_available
                        ? "Module not loaded" : "Module unavailable");
        tone = TDC_TONE_WARNING;
    } else {
        g_string_append(text, "Module loaded");

        for (size_t i = 0; i < inventory->count
             && i < TDC_MAX_V4L2_DEVICES; ++i) {
            const TdcV4l2DeviceInfo *device = &inventory->devices[i];

            if (g_strcmp0(device->path, path) == 0) {
                selected = device;
                break;
            }
        }

        if (inventory->count == 0u) {
            g_string_append(text, " · No compatible device");
            tone = TDC_TONE_WARNING;
        } else if (selected != NULL) {
            if (selected->busy) {
                g_string_append(text, " · Device busy");
                tone = TDC_TONE_WARNING;
            } else if (!selected->writable) {
                g_string_append(text, " · Permission denied");
                tone = TDC_TONE_WARNING;
            } else {
                g_string_append(text, " · Available");
                tone = TDC_TONE_SUCCESS;
            }

            if (selected->card_label[0] != '\0') {
                g_string_append_printf(text, " · %s",
                                       selected->card_label);
            }
        } else if (path[0] != '\0') {
            g_string_append(text, " · Selected device unavailable");
            tone = TDC_TONE_WARNING;
        } else {
            g_string_append(text, " · Select a loopback device");
        }

        for (size_t i = 0; i < inventory->count
             && i < TDC_MAX_V4L2_DEVICES; ++i) {
            const TdcV4l2DeviceInfo *device = &inventory->devices[i];

            g_string_append_printf(text, "\n%s · %s",
                                   device->path,
                                   device->busy ? "Device busy"
                                   : device->writable ? "Available"
                                   : "Permission denied");
        }

        g_string_append(text,
                        "\nExisting module settings must be changed "
                        "separately.");
    }

    settings_set_label(page->loopback_status, text->str);
    tdc_ui_set_tone(GTK_WIDGET(page->loopback_status), tone);
    gtk_widget_set_sensitive(page->probe_button,
                             !page->probing && !page->shutting_down);
    gtk_widget_set_sensitive(page->copy_command,
                             settings_command_available(page)
                             && !page->shutting_down);
    gtk_widget_set_tooltip_text(
        page->copy_command,
        settings_command_available(page)
        ? inventory->suggested_modprobe
        : "No unused setup command is available from the current probe.");

    g_string_free(text, TRUE);
}

static void settings_probe_worker(GTask *task,
                                  gpointer source_object,
                                  gpointer task_data,
                                  GCancellable *cancellable)
{
    TdcV4l2Inventory *inventory = task_data;
    TdcError error;

    (void)source_object;
    (void)cancellable;

    error = tdc_v4l2_probe_inventory(inventory);
    g_task_return_int(task, (gssize)error);
}

static void settings_probe_finished(GObject *source,
                                    GAsyncResult *result,
                                    gpointer user_data)
{
    GWeakRef *weak = user_data;
    GtkWidget *root = g_weak_ref_get(weak);
    GTask *task = G_TASK(result);
    TdcError error = (TdcError)g_task_propagate_int(task, NULL);

    (void)source;

    g_weak_ref_clear(weak);
    g_free(weak);

    if (root != NULL) {
        SettingsPage *page = g_object_get_data(G_OBJECT(root),
                                               SETTINGS_DATA_KEY);

        if (page != NULL) {
            page->probing = false;
            page->probe_error = error;
            page->inventory_valid = error == TDC_OK;

            if (page->inventory_valid) {
                const TdcV4l2Inventory *inventory =
                    g_task_get_task_data(task);
                page->inventory = *inventory;
            }

            settings_render_inventory(page);
        }

        g_object_unref(root);
    }
}

static void settings_probe_start(SettingsPage *page)
{
    GWeakRef *weak;
    GTask *task;

    if (page->probing || page->shutting_down) {
        return;
    }

    page->probing = true;
    settings_render_inventory(page);

    weak = g_new0(GWeakRef, 1);
    g_weak_ref_init(weak, G_OBJECT(page->root));

    task = g_task_new(NULL, NULL, settings_probe_finished, weak);
    g_task_set_task_data(task, g_new0(TdcV4l2Inventory, 1), g_free);
    g_task_run_in_thread(task, settings_probe_worker);
    g_object_unref(task);
}

static void settings_probe_clicked(GtkButton *button, gpointer user_data)
{
    SettingsPage *page = user_data;

    (void)button;

    if (settings_interactive(page)) {
        settings_probe_start(page);
    }
}

static void settings_copy_command(GtkButton *button, gpointer user_data)
{
    SettingsPage *page = user_data;

    if (!settings_interactive(page)
        || !settings_command_available(page)) {
        return;
    }

    gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(button)),
                           page->inventory.suggested_modprobe);
    tdc_ui_notice(page->app, "Setup command copied to the clipboard.",
                  TDC_TONE_SUCCESS);
}

static void settings_device_changed(GtkEditable *editable,
                                    gpointer user_data)
{
    SettingsPage *page = user_data;
    const char *path;

    if (!settings_interactive(page)) {
        return;
    }

    path = gtk_editable_get_text(editable);
    page->device_pending =
        g_strcmp0(path, page->configured_device) != 0;

    settings_set_label(page->device_note,
                       page->device_pending
                       ? "Press Enter or choose Set device to use this path."
                       : "");
    gtk_widget_set_visible(GTK_WIDGET(page->device_note),
                           page->device_pending);
    settings_update_buttons(page);
    settings_render_inventory(page);
}

static void settings_commit_device(SettingsPage *page)
{
    TdcCommand cmd = { .kind = TDC_CMD_PATCH_SETTING };
    const char *path;
    size_t length;

    if (!settings_interactive(page) || !page->device_pending) {
        return;
    }

    path = gtk_editable_get_text(GTK_EDITABLE(page->device_entry));
    length = strlen(path);

    if (length >= sizeof(cmd.data.patch.value.v4l2_device)) {
        settings_set_label(page->device_note,
                           "The device path is too long.");
        return;
    }

    cmd.data.patch.setting = TDC_SETTING_V4L2_DEVICE;
    memcpy(cmd.data.patch.value.v4l2_device, path, length + 1u);

    if (settings_dispatch(page, &cmd) != TDC_OK) {
        settings_set_label(page->device_note,
                           "The device path could not be applied.");
    }
}

static void settings_device_activate(GtkEntry *entry, gpointer user_data)
{
    (void)entry;
    settings_commit_device(user_data);
}

static void settings_device_clicked(GtkButton *button, gpointer user_data)
{
    (void)button;
    settings_commit_device(user_data);
}

static void settings_build_outputs(SettingsPage *page, GtkWidget *parent)
{
    GtkWidget *section = settings_section(parent, "Outputs");
    GtkWidget *row;
    GtkWidget *toggle;
    GtkWidget *label;

    settings_add_node(page, section, TDC_OUTPUT_CAMERA,
                      TDC_PW_CAMERA_DESC, TDC_PW_CAMERA_NODE_NAME);
    settings_add_node(page, section, TDC_OUTPUT_MICROPHONE,
                      TDC_PW_MIC_DESC, TDC_PW_MIC_NODE_NAME);

    gtk_box_append(GTK_BOX(section),
                   gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));

    row = settings_row(page, section, "Enable v4l2loopback");
    toggle = gtk_switch_new();
    gtk_widget_set_valign(toggle, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(row), toggle);
    gtk_box_append(GTK_BOX(row), settings_spacer());
    settings_timing(page, row, TDC_SETTING_V4L2_ENABLED);
    settings_bind_control(page, toggle, TDC_SETTING_V4L2_ENABLED,
                          "notify::active", "Enable v4l2loopback");

    settings_note(section,
                  "Optional compatibility output for applications that "
                  "require a V4L2 webcam. PipeWire remains available "
                  "independently.");

    row = settings_row(page, section, "Device path");
    page->device_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(page->device_entry),
                                   "/dev/video10");
    gtk_widget_set_hexpand(page->device_entry, TRUE);
    tdc_ui_set_accessible_name(page->device_entry,
                               "V4L2 loopback device path");
    gtk_box_append(GTK_BOX(row), page->device_entry);

    page->device_set = gtk_button_new_with_label("Set device");
    gtk_box_append(GTK_BOX(row), page->device_set);
    settings_timing(page, row, TDC_SETTING_V4L2_DEVICE);

    page->device_note = GTK_LABEL(settings_note(section, ""));
    gtk_widget_set_visible(GTK_WIDGET(page->device_note), FALSE);

    row = settings_row(page, section, "Current output");
    label = settings_label("Unknown");
    page->loopback_runtime = GTK_LABEL(label);
    gtk_widget_set_hexpand(label, TRUE);
    gtk_box_append(GTK_BOX(row), label);

    {
        GtkWidget *inv_expander = gtk_expander_new("Loopback inventory");
        GtkWidget *inv_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);

        gtk_widget_set_margin_top(inv_box, 6);
        label = settings_wrap_label("Checking…");
        gtk_label_set_selectable(GTK_LABEL(label), TRUE);
        gtk_widget_set_hexpand(label, TRUE);
        page->loopback_status = GTK_LABEL(label);
        gtk_box_append(GTK_BOX(inv_box), label);

        row = settings_row(page, inv_box, NULL);
        page->copy_command = gtk_button_new_with_label("Copy modprobe command");
        page->probe_button = gtk_button_new_with_label("Check again");
        gtk_box_append(GTK_BOX(row), page->copy_command);
        gtk_box_append(GTK_BOX(row), page->probe_button);

        settings_note(inv_box,
                      "The setup command is copied only. TuxDroid never "
                      "runs it or unloads a kernel module.");
        gtk_expander_set_child(GTK_EXPANDER(inv_expander), inv_box);
        gtk_box_append(GTK_BOX(section), inv_expander);
    }

    g_signal_connect(page->device_entry, "changed",
                     G_CALLBACK(settings_device_changed), page);
    g_signal_connect(page->device_entry, "activate",
                     G_CALLBACK(settings_device_activate), page);
    g_signal_connect(page->device_set, "clicked",
                     G_CALLBACK(settings_device_clicked), page);
    g_signal_connect(page->probe_button, "clicked",
                     G_CALLBACK(settings_probe_clicked), page);
    g_signal_connect(page->copy_command, "clicked",
                     G_CALLBACK(settings_copy_command), page);
}

static void settings_build_video(SettingsPage *page, GtkWidget *parent)
{
    GtkWidget *section = settings_section(parent, "Video");
    GtkWidget *row = settings_row(page, section, "Preferred output format");
    GtkWidget *dropdown;

    page->format_model = gtk_string_list_new(NULL);

    for (size_t i = 0; i < G_N_ELEMENTS(output_formats); ++i) {
        char *text = settings_format_text(output_formats[i]);

        gtk_string_list_append(page->format_model, text);
        g_free(text);
    }

    /* GtkDropDown takes ownership of the model reference. */
    dropdown = gtk_drop_down_new(G_LIST_MODEL(page->format_model), NULL);
    tdc_ui_dropdown_set_ellipsized(GTK_DROP_DOWN(dropdown), 28);
    gtk_widget_set_size_request(dropdown, 230, -1);
    gtk_widget_set_hexpand(dropdown, FALSE);
    gtk_widget_set_halign(dropdown, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(row), dropdown);
    gtk_box_append(GTK_BOX(row), settings_spacer());
    settings_timing(page, row, TDC_SETTING_PREFERRED_OUTPUT_FORMAT);
    settings_bind_control(page, dropdown,
                          TDC_SETTING_PREFERRED_OUTPUT_FORMAT,
                          "notify::selected",
                          "Preferred output width, height and frame rate");

    settings_add_dropdown(page, section, "Presentation pacing",
                          TDC_SETTING_PRESENTATION_PACING, pacing_names);

    page->active_options = GTK_LABEL(settings_note(section, ""));
    gtk_widget_set_visible(GTK_WIDGET(page->active_options), FALSE);

    settings_note(section,
                  "Smooth buffers one frame before presentation. "
                  "Minimum latency presents frames on arrival.");

    settings_add_dropdown(page, section, "Preview scaler",
                          TDC_SETTING_PREVIEW_SCALER, scaler_names);
    settings_add_dropdown(page, section, "Output scaler",
                          TDC_SETTING_OUTPUT_SCALER, scaler_names);

    settings_note(section,
                  "Preview and output scaling are independent. Receiving "
                  "applications negotiate their own supported format.");
}

static void settings_build_appearance(SettingsPage *page, GtkWidget *parent)
{
    GtkWidget *section = settings_section(parent, "Appearance");

    settings_add_dropdown(page, section, "Color scheme",
                          TDC_SETTING_APPEARANCE, appearance_names);
    settings_note(section,
                  "System follows the desktop color preference. Desktop "
                  "font, text scaling and keyboard focus preferences apply.");
}

static void settings_build_session(SettingsPage *page, GtkWidget *parent)
{
    GtkWidget *section = settings_section(parent, "Session");

    settings_add_check(page, section, "Auto-select single device",
                       TDC_SETTING_AUTO_SELECT);
    settings_add_check(page, section, "Select after wireless connect",
                       TDC_SETTING_SELECT_AFTER_CONNECT);
    settings_add_check(page, section, "Bounded reconnect",
                       TDC_SETTING_BOUNDED_RECONNECT);

    settings_note(section,
                  "Reconnect retries the same verified device and "
                  "transport. Capture always starts through an explicit "
                  "Start capture action.");
}

static void settings_dependency_edit(DependencyEditor *editor)
{
    SettingsPage *page = editor->page;
    TdcCommand cmd = { .kind = TDC_CMD_PATCH_SETTING };
    TdcDependencyOverride *value = &cmd.data.patch.value.dependency;
    guint mode;
    const char *path;
    size_t length;

    if (!settings_interactive(page) || page->dependency_locked) {
        return;
    }

    mode = gtk_drop_down_get_selected(editor->mode);
    if (mode > (guint)TDC_DEPENDENCY_CUSTOM) {
        return;
    }

    editor->pending = true;
    gtk_widget_set_sensitive(editor->path,
                             mode == (guint)TDC_DEPENDENCY_CUSTOM);
    settings_update_buttons(page);

    cmd.data.patch.setting = editor->setting;
    value->mode = (TdcDependencyMode)mode;

    if (value->mode == TDC_DEPENDENCY_CUSTOM) {
        path = gtk_editable_get_text(GTK_EDITABLE(editor->path));
        length = strlen(path);

        if (length == 0u || length >= sizeof(value->path)) {
            settings_set_label(page->dependency_status,
                               length == 0u
                               ? "Enter a custom executable path."
                               : "The executable path is too long.");
            tdc_ui_set_tone(GTK_WIDGET(page->dependency_status),
                            TDC_TONE_WARNING);
            return;
        }

        memcpy(value->path, path, length + 1u);
    }

    if (settings_dispatch(page, &cmd) != TDC_OK) {
        settings_set_label(page->dependency_status,
                           "Check the custom executable path.");
        tdc_ui_set_tone(GTK_WIDGET(page->dependency_status),
                        TDC_TONE_WARNING);
    }
}

static void settings_dependency_mode_changed(GObject *object,
                                             GParamSpec *pspec,
                                             gpointer user_data)
{
    (void)object;
    (void)pspec;
    settings_dependency_edit(user_data);
}

static void settings_dependency_path_changed(GtkEditable *editable,
                                             gpointer user_data)
{
    DependencyEditor *editor = user_data;

    (void)editable;

    if (gtk_drop_down_get_selected(editor->mode)
        == (guint)TDC_DEPENDENCY_CUSTOM) {
        settings_dependency_edit(editor);
    }
}

static void settings_add_dependency(SettingsPage *page,
                                    unsigned index,
                                    TdcSetting setting,
                                    const char *name,
                                    const char *placeholder)
{
    DependencyEditor *editor = &page->dependencies[index];
    GtkWidget *row = settings_row(page, page->dependency_box, name);
    GtkWidget *dropdown = settings_dropdown(dependency_modes);
    char *mode_name = g_strdup_printf("%s source", name);
    char *path_name = g_strdup_printf("%s executable path", name);

    gtk_widget_set_size_request(dropdown, 110, -1);
    editor->page = page;
    editor->setting = setting;
    editor->mode = GTK_DROP_DOWN(dropdown);
    editor->path = gtk_entry_new();

    gtk_entry_set_placeholder_text(GTK_ENTRY(editor->path), placeholder);
    gtk_widget_set_hexpand(editor->path, TRUE);
    gtk_widget_set_sensitive(editor->path, FALSE);
    gtk_box_append(GTK_BOX(row), dropdown);
    gtk_box_append(GTK_BOX(row), editor->path);

    tdc_ui_set_accessible_name(dropdown, mode_name);
    tdc_ui_set_accessible_name(editor->path, path_name);
    g_free(mode_name);
    g_free(path_name);

    g_signal_connect(dropdown, "notify::selected",
                     G_CALLBACK(settings_dependency_mode_changed), editor);
    g_signal_connect(editor->path, "changed",
                     G_CALLBACK(settings_dependency_path_changed), editor);
}

static void settings_apply_clicked(GtkButton *button, gpointer user_data)
{
    SettingsPage *page = user_data;
    TdcCommand cmd = { .kind = TDC_CMD_APPLY_DEPENDENCIES };

    (void)button;

    if (!settings_interactive(page) || !page->can_apply
        || page->dependency_locked
        || page->dependencies[0].pending
        || page->dependencies[1].pending) {
        return;
    }

    (void)settings_dispatch(page, &cmd);
}

static void settings_discard_clicked(GtkButton *button, gpointer user_data)
{
    SettingsPage *page = user_data;
    TdcCommand cmd = { .kind = TDC_CMD_DISCARD_DEPENDENCY_EDITS };

    (void)button;

    if (!settings_interactive(page) || page->dependency_locked) {
        return;
    }

    page->dependencies[0].pending = false;
    page->dependencies[1].pending = false;

    (void)settings_dispatch(page, &cmd);
    tdc_ui_refresh_all(page->app);
}

static void settings_save_clicked(GtkButton *button, gpointer user_data)
{
    SettingsPage *page = user_data;
    TdcCommand cmd = { .kind = TDC_CMD_SAVE_CONFIG };

    (void)button;

    if (!settings_interactive(page) || page->write_protected
        || page->saving || page->device_pending) {
        return;
    }

    (void)settings_dispatch(page, &cmd);
}

static void settings_build_dependencies(SettingsPage *page,
                                        GtkWidget *parent)
{
    GtkWidget *section = settings_section(parent, "Dependencies");
    GtkWidget *row;

    page->dependency_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_box_append(GTK_BOX(section), page->dependency_box);

    settings_add_dependency(page, 0u, TDC_SETTING_ADB_OVERRIDE,
                            "ADB", "Automatic ADB selection");
    settings_add_dependency(page, 1u, TDC_SETTING_SCRCPY_OVERRIDE,
                            "scrcpy-tdc", "Managed capture client");

    page->dependency_status = GTK_LABEL(settings_wrap_label(""));
    gtk_box_append(GTK_BOX(section),
                   GTK_WIDGET(page->dependency_status));

    row = settings_row(page, section, NULL);
    page->apply = gtk_button_new_with_label("Apply");
    page->discard = gtk_button_new_with_label("Discard");

    gtk_box_append(GTK_BOX(row), page->apply);
    gtk_box_append(GTK_BOX(row), page->discard);

    settings_note(section,
                  "Apply validates both executable selections before "
                  "replacing the working configuration.");

    g_signal_connect(page->apply, "clicked",
                     G_CALLBACK(settings_apply_clicked), page);
    g_signal_connect(page->discard, "clicked",
                     G_CALLBACK(settings_discard_clicked), page);
}

static void settings_page_free(gpointer data)
{
    SettingsPage *page = data;

    g_clear_object(&page->caption_group);
    g_clear_object(&page->timing_group);
    g_free(page);
}

GtkWidget *tdc_ui_settings_page_create(TdcUiApp *app)
{
    SettingsPage *page;
    GtkWidget *root;
    GtkWidget *scroll;
    GtkWidget *content;
    GtkWidget *clamped;
    GtkWidget *footer;

    g_return_val_if_fail(app != NULL, NULL);

    page = g_new0(SettingsPage, 1);
    root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    scroll = gtk_scrolled_window_new();
    content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);

    page->app = app;
    page->root = root;
    page->caption_group = gtk_size_group_new(GTK_SIZE_GROUP_HORIZONTAL);
    page->timing_group = gtk_size_group_new(GTK_SIZE_GROUP_HORIZONTAL);
    page->updating = true;

    g_object_set_data_full(G_OBJECT(root), SETTINGS_DATA_KEY,
                           page, settings_page_free);

    gtk_widget_add_css_class(root, "td-settings-page");
    gtk_widget_set_hexpand(root, TRUE);
    gtk_widget_set_vexpand(root, TRUE);

    gtk_widget_add_css_class(scroll, "td-page");
    gtk_widget_set_hexpand(scroll, TRUE);
    gtk_widget_set_vexpand(scroll, TRUE);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                   GTK_POLICY_NEVER,
                                   GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_width(
        GTK_SCROLLED_WINDOW(scroll), FALSE);
    gtk_scrolled_window_set_propagate_natural_height(
        GTK_SCROLLED_WINDOW(scroll), FALSE);

    gtk_widget_set_valign(content, GTK_ALIGN_START);
    gtk_widget_set_vexpand(content, FALSE);

    page->protection = settings_wrap_label(
        "The configuration is write-protected. Changes cannot be saved "
        "until the configuration problem is resolved.");
    gtk_widget_add_css_class(page->protection, "td-banner");
    tdc_ui_set_tone(page->protection, TDC_TONE_WARNING);
    gtk_widget_set_visible(page->protection, FALSE);
    gtk_box_append(GTK_BOX(content), page->protection);

    settings_build_outputs(page, content);
    settings_build_video(page, content);
    settings_build_appearance(page, content);
    settings_build_session(page, content);
    settings_build_dependencies(page, content);

    clamped = tdc_ui_width_clamp_new(content, 860);
    gtk_widget_set_valign(clamped, GTK_ALIGN_START);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), clamped);

    /* Persistent Save footer outside scroller */
    gtk_widget_add_css_class(footer, "td-page-footer");
    gtk_widget_set_hexpand(footer, TRUE);
    gtk_widget_set_vexpand(footer, FALSE);
    page->save_status = GTK_LABEL(settings_label(""));
    gtk_widget_set_hexpand(GTK_WIDGET(page->save_status), TRUE);
    gtk_box_append(GTK_BOX(footer), GTK_WIDGET(page->save_status));

    page->save = gtk_button_new_with_label("Save settings");
    gtk_widget_add_css_class(page->save, "suggested-action");
    gtk_widget_set_valign(page->save, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(footer), page->save);
    g_signal_connect(page->save, "clicked",
                     G_CALLBACK(settings_save_clicked), page);

    gtk_box_append(GTK_BOX(root), scroll);
    gtk_box_append(GTK_BOX(root), footer);

    page->updating = false;
    settings_update_buttons(page);
    settings_probe_start(page);

    return root;
}

static void settings_sync_dropdown(SettingsPage *page,
                                   TdcSetting setting,
                                   guint selected)
{
    GtkDropDown *dropdown = GTK_DROP_DOWN(page->controls[setting]);

    if (gtk_drop_down_get_selected(dropdown) != selected) {
        gtk_drop_down_set_selected(dropdown, selected);
    }
}

static void settings_sync_format(SettingsPage *page,
                                 const TdcVideoConfig *video)
{
    TdcPreferredOutputFormat format = {
        .width = video->preferred_width,
        .height = video->preferred_height,
        .fps = video->preferred_fps
    };
    guint selected = GTK_INVALID_LIST_POSITION;

    for (guint i = 0; i < G_N_ELEMENTS(output_formats); ++i) {
        if (settings_format_equal(format, output_formats[i])) {
            selected = i;
            break;
        }
    }

    /* Preserve a valid non-preset preference loaded from configuration. */
    if (selected == GTK_INVALID_LIST_POSITION
        && format.width != 0u
        && format.height != 0u
        && format.fps != 0u) {
        if (!page->has_extra_format
            || !settings_format_equal(page->extra_format, format)) {
            char *text = settings_format_text(format);

            if (page->has_extra_format) {
                gtk_string_list_remove(page->format_model,
                                       G_N_ELEMENTS(output_formats));
            }

            gtk_string_list_append(page->format_model, text);
            page->extra_format = format;
            page->has_extra_format = true;
            g_free(text);
        }

        selected = G_N_ELEMENTS(output_formats);
    } else if (page->has_extra_format) {
        gtk_string_list_remove(page->format_model,
                               G_N_ELEMENTS(output_formats));
        page->has_extra_format = false;
    }

    settings_sync_dropdown(page, TDC_SETTING_PREFERRED_OUTPUT_FORMAT,
                           selected);
}

static void settings_sync_dependency(DependencyEditor *editor,
                                     const TdcDependencyOverride *value)
{
    GtkEditable *editable = GTK_EDITABLE(editor->path);
    const char *path = value->mode == TDC_DEPENDENCY_CUSTOM
        ? value->path : "";
    guint selected = gtk_drop_down_get_selected(editor->mode);

    if (editor->pending) {
        bool matches = selected == (guint)value->mode
            && (value->mode == TDC_DEPENDENCY_DEFAULT
                || g_strcmp0(gtk_editable_get_text(editable), path) == 0);

        if (!matches) {
            return;
        }

        editor->pending = false;
    }

    if (selected != (guint)value->mode) {
        gtk_drop_down_set_selected(editor->mode, (guint)value->mode);
    }

    if (g_strcmp0(gtk_editable_get_text(editable), path) != 0) {
        gtk_editable_set_text(editable, path);
    }

    gtk_widget_set_sensitive(editor->path,
                             value->mode == TDC_DEPENDENCY_CUSTOM);
}

static void settings_sync_dependencies(SettingsPage *page,
                                       const TdcStateSnapshot *snap,
                                       const TdcPresentation *pres)
{
    const TdcDependencyState *state = &snap->dependencies;
    const TdcDependenciesConfig *values = state->draft_changed
        ? &state->draft : &snap->config.dependencies;
    bool active = snap->explicit_start_active
        || snap->has_active_plan
        || snap->session == TDC_SESSION_STARTING
        || snap->session == TDC_SESSION_LIVE
        || snap->session == TDC_SESSION_WAITING
        || snap->session == TDC_SESSION_RECONFIGURING
        || snap->session == TDC_SESSION_RECONNECTING
        || snap->session == TDC_SESSION_STOPPING;
    TdcStatusTone tone = TDC_TONE_NEUTRAL;
    const char *message;

    page->can_apply = pres->can_apply_dependencies;
    page->dependency_changes = state->draft_changed;
    page->dependency_locked = active || state->applying;

    settings_sync_dependency(&page->dependencies[0], &values->adb);
    settings_sync_dependency(&page->dependencies[1], &values->scrcpy);

    gtk_widget_set_sensitive(page->dependency_box,
                             !page->dependency_locked
                             && !page->shutting_down);

    if (active) {
        message = "Stop capture to change dependencies.";
        tone = TDC_TONE_INFO;
    } else if (state->applying) {
        message = "Validating dependencies…";
        tone = TDC_TONE_INFO;
    } else if (page->dependencies[0].pending
               || page->dependencies[1].pending) {
        message = "Complete the custom executable path or discard the edit.";
        tone = TDC_TONE_WARNING;
    } else if (state->error != TDC_OK) {
        message = tdc_ui_error_label(state->error);
        tone = TDC_TONE_ERROR;
    } else if (state->draft_changed) {
        message = "Dependency edits are waiting for validation.";
        tone = TDC_TONE_INFO;
    } else if (state->adb_verified
               && state->managed_client_verified
               && state->server_verified) {
        message = "ADB, managed capture client and server verified.";
        tone = TDC_TONE_SUCCESS;
    } else {
        message = "Dependency verification is incomplete.";
    }

    settings_set_label(page->dependency_status, message);
    tdc_ui_set_tone(GTK_WIDGET(page->dependency_status), tone);
}

void tdc_ui_settings_page_sync(TdcUiApp *app,
                               const TdcStateSnapshot *snap,
                               const TdcPresentation *pres)
{
    SettingsPage *page;
    const TdcConfig *config;
    const TdcConfigState *config_state;
    GtkEditable *device;
    bool device_changed;
    const char *runtime;
    char *runtime_text;

    g_return_if_fail(app != NULL);
    g_return_if_fail(snap != NULL);
    g_return_if_fail(pres != NULL);

    if (app->settings_page == NULL) {
        return;
    }

    page = g_object_get_data(G_OBJECT(app->settings_page),
                             SETTINGS_DATA_KEY);
    if (page == NULL) {
        return;
    }

    page->updating = true;
    page->shutting_down = snap->shutting_down;
    page->write_protected = pres->config_write_protected;
    page->saving = snap->config_state.save_in_progress;
    config = &snap->config;
    config_state = &snap->config_state;

    gtk_widget_set_visible(page->protection, page->write_protected);

    settings_sync_node(page, TDC_OUTPUT_CAMERA, &snap->camera,
                       tdc_ui_camera_label(pres->camera),
                       pres->camera_tone);
    settings_sync_node(page, TDC_OUTPUT_MICROPHONE, &snap->microphone,
                       tdc_ui_mic_label(pres->mic), pres->mic_tone);

    gtk_switch_set_active(
        GTK_SWITCH(page->controls[TDC_SETTING_V4L2_ENABLED]),
        config->outputs.v4l2_enabled);

    device = GTK_EDITABLE(page->device_entry);
    device_changed = g_strcmp0(page->configured_device,
                               config->outputs.v4l2_device) != 0;

    g_strlcpy(page->configured_device, config->outputs.v4l2_device,
              sizeof(page->configured_device));

    if (page->device_pending
        && g_strcmp0(gtk_editable_get_text(device),
                     page->configured_device) == 0) {
        page->device_pending = false;
    }

    if (!page->device_pending) {
        if (g_strcmp0(gtk_editable_get_text(device),
                      page->configured_device) != 0) {
            gtk_editable_set_text(device, page->configured_device);
        }
        gtk_widget_set_visible(GTK_WIDGET(page->device_note), FALSE);
    }

    if (device_changed) {
        settings_render_inventory(page);
    }

    runtime = settings_loopback_runtime(snap->v4l2.state);
    runtime_text = snap->v4l2.error == TDC_OK
        ? g_strdup(runtime)
        : g_strdup_printf("%s · %s", runtime,
                          tdc_ui_error_label(snap->v4l2.error));

    settings_set_label(page->loopback_runtime, runtime_text);
    tdc_ui_set_tone(GTK_WIDGET(page->loopback_runtime),
                    snap->v4l2.error != TDC_OK
                    || snap->v4l2.state == TDC_V4L2_FAILED
                    || snap->v4l2.state == TDC_V4L2_BUSY
                    || snap->v4l2.state == TDC_V4L2_UNAVAILABLE
                    ? TDC_TONE_WARNING : TDC_TONE_NEUTRAL);
    g_free(runtime_text);

    settings_sync_format(page, &config->video);
    settings_sync_dropdown(page, TDC_SETTING_PRESENTATION_PACING,
                           (guint)config->video.pacing);
    settings_sync_dropdown(page, TDC_SETTING_PREVIEW_SCALER,
                           (guint)config->video.preview_scaler);
    settings_sync_dropdown(page, TDC_SETTING_OUTPUT_SCALER,
                           (guint)config->video.output_scaler);
    settings_sync_dropdown(page, TDC_SETTING_APPEARANCE,
                           (guint)config->appearance.color_scheme);

    if (pres->next_start_changes && snap->has_active_plan) {
        const TdcStartOptions *active = &snap->active_plan.start_options;
        const char *pacing = active->pacing == TDC_PACING_SMOOTH
            ? "Smooth"
            : active->pacing == TDC_PACING_MINIMUM
            ? "Minimum latency" : "Unknown";
        char *format = settings_format_text(active->preferred_output);
        char *text = g_strdup_printf(
            "Active session uses %s · %s · V4L2 %s.",
            format, pacing, active->v4l2_enabled ? "on" : "off");

        settings_set_label(page->active_options, text);
        gtk_widget_set_visible(GTK_WIDGET(page->active_options), TRUE);
        g_free(text);
        g_free(format);
    } else {
        gtk_widget_set_visible(GTK_WIDGET(page->active_options), FALSE);
    }

    gtk_check_button_set_active(
        GTK_CHECK_BUTTON(page->controls[TDC_SETTING_AUTO_SELECT]),
        config->session.auto_select);
    gtk_check_button_set_active(
        GTK_CHECK_BUTTON(page->controls[TDC_SETTING_SELECT_AFTER_CONNECT]),
        config->session.select_after_connect);
    gtk_check_button_set_active(
        GTK_CHECK_BUTTON(page->controls[TDC_SETTING_BOUNDED_RECONNECT]),
        config->session.bounded_reconnect);

    settings_sync_dependencies(page, snap, pres);

    if (page->write_protected) {
        settings_set_label(page->save_status,
                           "Configuration is write-protected.");
        tdc_ui_set_tone(GTK_WIDGET(page->save_status), TDC_TONE_WARNING);
    } else if (config_state->save_in_progress) {
        settings_set_label(page->save_status, "Saving settings…");
        tdc_ui_set_tone(GTK_WIDGET(page->save_status), TDC_TONE_INFO);
    } else if (config_state->save_error != TDC_OK) {
        settings_set_label(page->save_status,
                           tdc_ui_error_label(config_state->save_error));
        tdc_ui_set_tone(GTK_WIDGET(page->save_status), TDC_TONE_ERROR);
    } else {
        settings_set_label(page->save_status,
                           config_state->dirty ? "Unsaved changes" : "");
        tdc_ui_set_tone(GTK_WIDGET(page->save_status), TDC_TONE_NEUTRAL);
    }

    settings_update_buttons(page);
    page->updating = false;
}
