#include "ui_internal.h"

#include <math.h>
#include <string.h>

typedef struct CapturePage {
    TdcUiApp *app;
    GtkWidget *workspace;

    GtkWidget *camera_toggle;
    GtkWidget *screen_toggle;
    GtkWidget *profile_controls;
    GtkWidget *camera_group;
    GtkWidget *display_group;
    GtkWidget *orientation_group;
    GtkWidget *privacy;
    GtkWidget *custom;
    GtkWidget *dimensions;
    GtkWidget *automatic_size;
    GtkWidget *width;
    GtkWidget *height;
    GtkWidget *zoom_group;
    GtkWidget *audio_details;
    GtkWidget *mute_hint;
    GtkWidget *meter;
    GtkLabel *meter_text;
    GtkWidget *restart_badge;
    GtkWidget *next_badge;
    GtkWidget *invalid_badge;
    GtkWidget *save_footer;
    GtkLabel *save_status;
    GtkWidget *save;
    GtkWidget *fields[TDC_SETTING_COUNT];

    TdcCameraRef cameras[TDC_MAX_CAMERAS + 2u];
    guint camera_count;
    uint32_t displays[TDC_MAX_DISPLAYS + 1u];
    guint display_count;
    TdcVideoCodec codecs[5];
    guint codec_count;
    char encoders[TDC_MAX_ENCODERS + 2u][TDC_ENCODER_NAME_MAX];
    guint encoder_count;

    TdcSize last_size;
    TdcVideoSource last_source;
    TdcTransportSelection last_device;
    bool initialized;
    double displayed_peak;
    gint64 peak_hold_until;
    gint64 meter_updated;
    uint64_t last_sample;
    bool meter_valid;
} CapturePage;

static const char *const capture_presets[] = {
    "Auto", "720p30", "1080p30", "1080p60", "4K30", "Custom", NULL
};

static const char *const capture_orientations[] = {
    "Follow phone", "0°", "90°", "180°", "270°", NULL
};

static const char *const capture_audio_sources[] = {
    "Off", "Phone microphone", NULL
};

static const char *const capture_rotations[] = {
    "0°", "90°", "180°", "270°", NULL
};

static const char *const capture_framings[] = {
    "Fit", "Fill", NULL
};

static const TdcRotation capture_rotation_values[] = {
    TDC_ROTATION_0, TDC_ROTATION_90, TDC_ROTATION_180, TDC_ROTATION_270
};

static const char *const capture_codec_names[] = {
    "Auto", "H.264", "H.265", "AV1"
};

static GtkWidget *capture_label(const char *text)
{
    GtkWidget *label = gtk_label_new(text);

    gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
    return label;
}

static GtkWidget *capture_note(const char *text)
{
    GtkWidget *label = capture_label(text);

    gtk_label_set_wrap(GTK_LABEL(label), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(label), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_max_width_chars(GTK_LABEL(label), 36);
    gtk_widget_add_css_class(label, "td-hint");
    return label;
}

static GtkWidget *capture_heading(const char *text)
{
    GtkWidget *label = capture_label(text);

    gtk_widget_add_css_class(label, "td-section-title");
    return label;
}

static void capture_separator(GtkWidget *box)
{
    gtk_box_append(GTK_BOX(box),
                   gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
}

static GtkWidget *capture_badge(const char *text, TdcStatusTone tone)
{
    GtkWidget *label = capture_label(text);

    gtk_widget_add_css_class(label, "td-timing");
    gtk_label_set_single_line_mode(GTK_LABEL(label), TRUE);
    tdc_ui_set_tone(label, tone);
    return label;
}

static GtkWidget *capture_status_banner(const char *text, TdcStatusTone tone)
{
    GtkWidget *label = capture_label(text);

    gtk_widget_add_css_class(label, "td-hint");
    gtk_label_set_wrap(GTK_LABEL(label), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(label), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_max_width_chars(GTK_LABEL(label), 36);
    tdc_ui_set_tone(label, tone);
    return label;
}

static GtkWidget *capture_timing_label(TdcSetting setting)
{
    switch (tdc_setting_timing(setting)) {
    case TDC_TIMING_LIVE:
        return capture_badge("Live", TDC_TONE_INFO);
    case TDC_TIMING_RESTART:
        return capture_badge("Restart", TDC_TONE_WARNING);
    case TDC_TIMING_NEXT_START:
        return capture_badge("Next start", TDC_TONE_NEUTRAL);
    default:
        return NULL;
    }
}

static GtkWidget *capture_field(GtkWidget *parent,
                                const char *name,
                                GtkWidget *control,
                                TdcSetting setting)
{
    GtkWidget *group = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
    GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *label = capture_label(name);
    GtkWidget *timing = capture_timing_label(setting);

    gtk_widget_set_hexpand(label, TRUE);
    gtk_box_append(GTK_BOX(header), label);
    if (timing != NULL) {
        gtk_box_append(GTK_BOX(header), timing);
    }

    gtk_widget_set_hexpand(control, TRUE);
    tdc_ui_set_accessible_name(control, name);
    gtk_box_append(GTK_BOX(group), header);
    gtk_box_append(GTK_BOX(group), control);
    gtk_box_append(GTK_BOX(parent), group);
    return group;
}

static GtkWidget *capture_check_row(GtkWidget *parent,
                                    GtkWidget *check,
                                    TdcSetting setting)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *timing = capture_timing_label(setting);

    gtk_widget_set_hexpand(check, TRUE);
    gtk_box_append(GTK_BOX(box), check);
    if (timing != NULL) {
        gtk_box_append(GTK_BOX(box), timing);
    }
    gtk_box_append(GTK_BOX(parent), box);
    return box;
}

static TdcError capture_patch(CapturePage *page,
                              TdcSetting setting,
                              TdcSettingValue value)
{
    TdcCommand cmd = {0};
    TdcError error;

    if (page->app->syncing || page->app->closing) {
        return TDC_ERR_INVALID_STATE;
    }

    cmd.kind = TDC_CMD_PATCH_SETTING;
    cmd.issued_at_us = (uint64_t)g_get_monotonic_time();
    cmd.data.patch.setting = setting;
    cmd.data.patch.value = value;
    error = tdc_ui_dispatch(page->app, &cmd);

    if (error != TDC_OK) {
        tdc_ui_notice(page->app, tdc_ui_error_label(error), TDC_TONE_ERROR);
    }
    return error;
}

static void capture_source_toggled(GtkToggleButton *button, gpointer data)
{
    CapturePage *page = data;
    TdcSettingValue value = {0};

    if (page->app->syncing || page->app->closing
        || !gtk_toggle_button_get_active(button)) {
        return;
    }

    value.video_source = GTK_WIDGET(button) == page->screen_toggle
        ? TDC_SOURCE_SCREEN : TDC_SOURCE_CAMERA;
    (void)capture_patch(page, TDC_SETTING_VIDEO_SOURCE, value);
}

static void capture_dropdown_changed(GObject *object,
                                     GParamSpec *spec,
                                     gpointer data)
{
    CapturePage *page = data;
    TdcSetting setting;
    TdcSettingValue value = {0};
    guint selected;

    (void)spec;

    if (page->app->syncing || page->app->closing) {
        return;
    }

    setting = (TdcSetting)GPOINTER_TO_UINT(
        g_object_get_data(object, "td-setting"));
    selected = gtk_drop_down_get_selected(GTK_DROP_DOWN(object));
    if (selected == GTK_INVALID_LIST_POSITION) {
        return;
    }

    switch (setting) {
    case TDC_SETTING_CAMERA:
        if (selected >= page->camera_count) {
            return;
        }
        value.camera = page->cameras[selected];

        if (value.camera.kind == TDC_CAMERA_PHYSICAL) {
            const TdcStateSnapshot *snap =
                tdc_controller_snapshot(page->app->controller);
            const TdcCaptureProfile *profile = &snap->profiles.draft.value;
            bool reset = profile->kind == TDC_SOURCE_CAMERA
                && profile->source.camera.hardware_zoom > 0.0
                && profile->source.camera.hardware_zoom != 1.0;

            if (reset) {
                TdcSettingValue zoom = {0};

                zoom.hardware_zoom = 1.0;
                if (capture_patch(page, TDC_SETTING_HARDWARE_ZOOM, zoom)
                    != TDC_OK) {
                    return;
                }
            }
        }
        break;

    case TDC_SETTING_DISPLAY:
        if (selected >= page->display_count) {
            return;
        }
        value.display_id = page->displays[selected];
        break;

    case TDC_SETTING_PROFILE:
        if (selected > TDC_PROFILE_CUSTOM) {
            return;
        }
        value.profile = (TdcProfilePreset)selected;
        break;

    case TDC_SETTING_ORIENTATION:
        if (selected > TDC_ORIENTATION_270) {
            return;
        }
        value.orientation = (TdcOrientation)selected;
        break;

    case TDC_SETTING_CODEC:
        if (selected >= page->codec_count) {
            return;
        }
        value.codec = page->codecs[selected];
        break;

    case TDC_SETTING_ENCODER:
        if (selected >= page->encoder_count) {
            return;
        }
        g_strlcpy(value.encoder, page->encoders[selected],
                  sizeof value.encoder);
        break;

    case TDC_SETTING_AUDIO_SOURCE:
        if (selected > TDC_AUDIO_PHONE_MIC) {
            return;
        }
        value.audio_source = (TdcAudioSource)selected;
        break;

    case TDC_SETTING_OUTPUT_ROTATION:
        if (selected >= G_N_ELEMENTS(capture_rotation_values)) {
            return;
        }
        value.rotation = capture_rotation_values[selected];
        break;

    case TDC_SETTING_FRAMING:
        if (selected > TDC_FRAMING_FILL) {
            return;
        }
        value.framing = (TdcFraming)selected;
        break;

    default:
        return;
    }

    (void)capture_patch(page, setting, value);
}

static void capture_size_changed(CapturePage *page)
{
    TdcSettingValue value = {0};

    if (page->app->syncing || page->app->closing) {
        return;
    }

    if (!gtk_check_button_get_active(
            GTK_CHECK_BUTTON(page->automatic_size))) {
        value.size.width = (uint32_t)gtk_spin_button_get_value_as_int(
            GTK_SPIN_BUTTON(page->width));
        value.size.height = (uint32_t)gtk_spin_button_get_value_as_int(
            GTK_SPIN_BUTTON(page->height));
        page->last_size = value.size;
    }

    (void)capture_patch(page, TDC_SETTING_SIZE, value);
}

static void capture_spin_changed(GtkSpinButton *spin, gpointer data)
{
    CapturePage *page = data;
    TdcSetting setting;
    TdcSettingValue value = {0};

    if (page->app->syncing || page->app->closing) {
        return;
    }

    setting = (TdcSetting)GPOINTER_TO_UINT(
        g_object_get_data(G_OBJECT(spin), "td-setting"));

    switch (setting) {
    case TDC_SETTING_SIZE:
        capture_size_changed(page);
        return;

    case TDC_SETTING_FPS:
        value.fps = (uint32_t)gtk_spin_button_get_value_as_int(spin);
        break;

    case TDC_SETTING_HARDWARE_ZOOM:
        value.hardware_zoom = gtk_spin_button_get_value(spin);
        break;

    case TDC_SETTING_BITRATE: {
        double bps = gtk_spin_button_get_value(spin) * 1000000.0;

        value.bitrate_bps = bps >= (double)UINT32_MAX
            ? UINT32_MAX : (uint32_t)(bps + 0.5);
        break;
    }

    default:
        return;
    }

    (void)capture_patch(page, setting, value);
}

static void capture_check_changed(GtkCheckButton *check, gpointer data)
{
    CapturePage *page = data;
    TdcSetting setting;
    TdcSettingValue value = {0};

    if (page->app->syncing || page->app->closing) {
        return;
    }

    if (GTK_WIDGET(check) == page->automatic_size) {
        capture_size_changed(page);
        return;
    }

    setting = (TdcSetting)GPOINTER_TO_UINT(
        g_object_get_data(G_OBJECT(check), "td-setting"));
    if (setting != TDC_SETTING_MIRROR
        && setting != TDC_SETTING_MUTE_OUTPUT) {
        return;
    }

    value.bool_value = gtk_check_button_get_active(check);
    (void)capture_patch(page, setting, value);
}

static void capture_action_clicked(GtkButton *button, gpointer data)
{
    CapturePage *page = data;
    TdcCommand cmd = {0};
    TdcError error;

    if (page->app->syncing || page->app->closing) {
        return;
    }

    cmd.kind = (TdcCommandKind)GPOINTER_TO_UINT(
        g_object_get_data(G_OBJECT(button), "td-command"));
    cmd.issued_at_us = (uint64_t)g_get_monotonic_time();
    error = tdc_ui_dispatch(page->app, &cmd);

    if (error != TDC_OK) {
        tdc_ui_notice(page->app, tdc_ui_error_label(error), TDC_TONE_ERROR);
    }
}

static GtkWidget *capture_dropdown(CapturePage *page,
                                   TdcSetting setting,
                                   const char *const *strings)
{
    GtkStringList *model = gtk_string_list_new(strings);
    GtkWidget *drop = gtk_drop_down_new(G_LIST_MODEL(model), NULL);

    tdc_ui_dropdown_set_ellipsized(GTK_DROP_DOWN(drop), 26);
    page->fields[setting] = drop;
    g_object_set_data(G_OBJECT(drop), "td-setting",
                      GUINT_TO_POINTER((guint)setting));
    g_signal_connect(drop, "notify::selected",
                     G_CALLBACK(capture_dropdown_changed), page);
    return drop;
}

static GtkWidget *capture_spin(CapturePage *page,
                               TdcSetting setting,
                               double minimum,
                               double maximum,
                               double step,
                               guint digits)
{
    GtkWidget *spin = gtk_spin_button_new_with_range(minimum, maximum, step);

    if (setting != TDC_SETTING_SIZE) {
        page->fields[setting] = spin;
    }

    gtk_spin_button_set_numeric(GTK_SPIN_BUTTON(spin), TRUE);
    gtk_spin_button_set_digits(GTK_SPIN_BUTTON(spin), digits);
    gtk_spin_button_set_update_policy(GTK_SPIN_BUTTON(spin),
                                      GTK_UPDATE_IF_VALID);
    gtk_editable_set_width_chars(GTK_EDITABLE(spin), 5);
    gtk_editable_set_max_width_chars(GTK_EDITABLE(spin), 10);
    g_object_set_data(G_OBJECT(spin), "td-setting",
                      GUINT_TO_POINTER((guint)setting));
    g_signal_connect(spin, "value-changed",
                     G_CALLBACK(capture_spin_changed), page);
    return spin;
}

static GtkWidget *capture_check(CapturePage *page,
                                TdcSetting setting,
                                const char *text)
{
    GtkWidget *check = gtk_check_button_new_with_label(text);

    page->fields[setting] = check;
    g_object_set_data(G_OBJECT(check), "td-setting",
                      GUINT_TO_POINTER((guint)setting));
    g_signal_connect(check, "toggled",
                     G_CALLBACK(capture_check_changed), page);
    return check;
}

static GtkWidget *capture_action(CapturePage *page,
                                 TdcCommandKind kind,
                                 const char *text,
                                 const char *icon)
{
    GtkWidget *button = icon != NULL
        ? gtk_button_new_from_icon_name(icon)
        : gtk_button_new_with_label(text);

    gtk_widget_set_tooltip_text(button, text);
    tdc_ui_set_accessible_name(button, text);
    g_object_set_data(G_OBJECT(button), "td-command",
                      GUINT_TO_POINTER((guint)kind));
    g_signal_connect(button, "clicked",
                     G_CALLBACK(capture_action_clicked), page);
    return button;
}

static void capture_build_custom(CapturePage *page, GtkWidget *parent)
{
    GtkWidget *custom = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    GtkWidget *dimensions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *fps;

    page->custom = custom;
    page->dimensions = dimensions;
    gtk_widget_add_css_class(dimensions, "td-dimensions");
    page->automatic_size = gtk_check_button_new_with_label("Automatic size");
    page->width = capture_spin(page, TDC_SETTING_SIZE,
                               TDC_CONFIG_WIDTH_MIN, TDC_CONFIG_WIDTH_MAX,
                               1.0, 0);
    page->height = capture_spin(page, TDC_SETTING_SIZE,
                                TDC_CONFIG_HEIGHT_MIN, TDC_CONFIG_HEIGHT_MAX,
                                1.0, 0);

    gtk_box_set_homogeneous(GTK_BOX(dimensions), TRUE);
    capture_field(dimensions, "Width", page->width, TDC_SETTING_NONE);
    capture_field(dimensions, "Height", page->height, TDC_SETTING_NONE);

    gtk_box_append(GTK_BOX(custom), page->automatic_size);
    gtk_box_append(GTK_BOX(custom), dimensions);

    fps = capture_spin(page, TDC_SETTING_FPS, 0.0,
                       TDC_CONFIG_FPS_MAX, 1.0, 0);
    capture_field(custom, "Frame rate (FPS)", fps, TDC_SETTING_FPS);
    gtk_widget_set_tooltip_text(fps, "Use 0 for automatic frame rate.");
    gtk_box_append(GTK_BOX(custom),
                   capture_note("A frame rate of 0 uses automatic negotiation."));

    g_signal_connect(page->automatic_size, "toggled",
                     G_CALLBACK(capture_check_changed), page);
    gtk_widget_set_visible(custom, FALSE);
    gtk_box_append(GTK_BOX(parent), custom);
}

static void capture_build_source(CapturePage *page, GtkWidget *inspector)
{
    GtkWidget *source = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GtkWidget *camera;
    GtkWidget *display;
    GtkWidget *profile;
    GtkWidget *orientation;

    page->profile_controls = source;
    gtk_box_append(GTK_BOX(inspector), capture_heading("Source settings"));

    page->restart_badge = capture_status_banner("Applying changes…",
                                                TDC_TONE_WARNING);
    page->next_badge = capture_status_banner("Changes apply at next start",
                                             TDC_TONE_NEUTRAL);
    page->invalid_badge = capture_status_banner("Invalid profile",
                                                TDC_TONE_ERROR);

    gtk_widget_set_visible(page->restart_badge, FALSE);
    gtk_widget_set_visible(page->next_badge, FALSE);
    gtk_widget_set_visible(page->invalid_badge, FALSE);
    gtk_box_append(GTK_BOX(inspector), page->restart_badge);
    gtk_box_append(GTK_BOX(inspector), page->next_badge);
    gtk_box_append(GTK_BOX(inspector), page->invalid_badge);
    gtk_box_append(GTK_BOX(inspector), source);

    camera = capture_dropdown(page, TDC_SETTING_CAMERA, NULL);
    display = capture_dropdown(page, TDC_SETTING_DISPLAY, NULL);
    profile = capture_dropdown(page, TDC_SETTING_PROFILE, capture_presets);
    orientation = capture_dropdown(page, TDC_SETTING_ORIENTATION,
                                   capture_orientations);

    page->camera_group = capture_field(source, "Camera", camera,
                                        TDC_SETTING_CAMERA);
    page->display_group = capture_field(source, "Display", display,
                                         TDC_SETTING_DISPLAY);
    page->privacy = capture_note(
        "The entire phone display, including notifications, can be captured.");
    gtk_box_append(GTK_BOX(source), page->privacy);
    capture_field(source, "Profile", profile, TDC_SETTING_PROFILE);
    capture_build_custom(page, source);
    page->orientation_group = capture_field(source, "Orientation",
                                            orientation,
                                            TDC_SETTING_ORIENTATION);

    gtk_widget_set_visible(page->display_group, FALSE);
    gtk_widget_set_visible(page->orientation_group, FALSE);
    gtk_widget_set_visible(page->privacy, FALSE);
}

static void capture_build_audio(CapturePage *page, GtkWidget *inspector)
{
    GtkWidget *source;
    GtkWidget *details = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GtkWidget *level = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *mute;

    capture_separator(inspector);
    gtk_box_append(GTK_BOX(inspector), capture_heading("Audio"));

    source = capture_dropdown(page, TDC_SETTING_AUDIO_SOURCE,
                              capture_audio_sources);
    capture_field(inspector, "Source", source, TDC_SETTING_AUDIO_SOURCE);

    page->audio_details = details;
    page->meter = gtk_level_bar_new_for_interval(0.0, 60.0);
    page->meter_text = GTK_LABEL(capture_label("—"));
    gtk_widget_set_hexpand(page->meter, TRUE);
    gtk_widget_set_valign(page->meter, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(GTK_WIDGET(page->meter_text), "td-meter-value");
    gtk_label_set_xalign(page->meter_text, 1.0f);
    gtk_level_bar_add_offset_value(GTK_LEVEL_BAR(page->meter),
                                   GTK_LEVEL_BAR_OFFSET_LOW, 48.0);
    gtk_level_bar_add_offset_value(GTK_LEVEL_BAR(page->meter),
                                   GTK_LEVEL_BAR_OFFSET_HIGH, 57.0);
    gtk_level_bar_add_offset_value(GTK_LEVEL_BAR(page->meter),
                                   GTK_LEVEL_BAR_OFFSET_FULL, 60.0);
    gtk_widget_add_css_class(page->meter, "td-audio-meter");
    tdc_ui_set_accessible_name(page->meter,
                               "Phone microphone input level before mute");

    gtk_box_append(GTK_BOX(details), capture_label("Input level"));
    gtk_box_append(GTK_BOX(level), page->meter);
    gtk_box_append(GTK_BOX(level), GTK_WIDGET(page->meter_text));
    gtk_box_append(GTK_BOX(details), level);

    mute = capture_check(page, TDC_SETTING_MUTE_OUTPUT, "Mute output");
    capture_check_row(details, mute, TDC_SETTING_MUTE_OUTPUT);
    page->mute_hint = capture_note("Phone microphone is still active.");
    gtk_box_append(GTK_BOX(details), page->mute_hint);
    gtk_widget_set_visible(details, FALSE);
    gtk_box_append(GTK_BOX(inspector), details);
}

static void capture_build_transform(CapturePage *page, GtkWidget *inspector)
{
    GtkWidget *rotation;
    GtkWidget *framing;
    GtkWidget *mirror;
    GtkWidget *reset;

    capture_separator(inspector);
    gtk_box_append(GTK_BOX(inspector), capture_heading("Live Transform"));

    rotation = capture_dropdown(page, TDC_SETTING_OUTPUT_ROTATION,
                                capture_rotations);
    framing = capture_dropdown(page, TDC_SETTING_FRAMING, capture_framings);
    mirror = capture_check(page, TDC_SETTING_MIRROR, "Horizontal Mirror");

    capture_field(inspector, "Rotation", rotation, TDC_SETTING_OUTPUT_ROTATION);
    capture_field(inspector, "Framing", framing, TDC_SETTING_FRAMING);
    capture_check_row(inspector, mirror, TDC_SETTING_MIRROR);

    gtk_widget_set_tooltip_text(framing,
                                "Fit preserves all content. Fill crops to "
                                "cover the output canvas.");
    reset = capture_action(page, TDC_CMD_RESET_VIEW, "Reset View", NULL);
    gtk_widget_set_halign(reset, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(inspector), reset);
}

static void capture_build_advanced(CapturePage *page, GtkWidget *inspector)
{
    GtkWidget *expander = gtk_expander_new("Advanced");
    GtkWidget *advanced = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    GtkWidget *codec = capture_dropdown(page, TDC_SETTING_CODEC, NULL);
    GtkWidget *bitrate = capture_spin(page, TDC_SETTING_BITRATE, 0.0,
                                     (double)UINT32_MAX / 1000000.0,
                                     0.25, 3);
    GtkWidget *encoder = capture_dropdown(page, TDC_SETTING_ENCODER, NULL);
    GtkWidget *zoom = capture_spin(page, TDC_SETTING_HARDWARE_ZOOM,
                                  1.0, 2.0, 0.05, 2);

    capture_separator(inspector);
    gtk_widget_set_margin_top(advanced, 10);
    capture_field(advanced, "Video codec", codec, TDC_SETTING_CODEC);
    capture_field(advanced, "Video bitrate (Mbps)", bitrate,
                  TDC_SETTING_BITRATE);
    gtk_widget_set_tooltip_text(bitrate, "Use 0 for automatic bitrate.");
    capture_field(advanced, "Encoder", encoder, TDC_SETTING_ENCODER);
    page->zoom_group = capture_field(advanced, "Camera zoom", zoom,
                                     TDC_SETTING_HARDWARE_ZOOM);
    gtk_widget_set_tooltip_text(
        zoom, "Changes the phone camera's zoom before encoding.");
    gtk_widget_set_visible(page->zoom_group, FALSE);
    gtk_expander_set_child(GTK_EXPANDER(expander), advanced);
    gtk_box_append(GTK_BOX(inspector), expander);
}

static GtkWidget *capture_build_toolbar(CapturePage *page)
{
    TdcUiApp *app = page->app;
    GtkWidget *toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *toggle = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    GtkWidget *refresh;

    gtk_widget_add_css_class(toolbar, "td-toolbar");
    gtk_widget_add_css_class(toggle, "linked");
    gtk_widget_add_css_class(toggle, "td-source-toggle");

    page->camera_toggle = gtk_toggle_button_new_with_label("Camera");
    page->screen_toggle = gtk_toggle_button_new_with_label("Screen");
    gtk_toggle_button_set_group(GTK_TOGGLE_BUTTON(page->screen_toggle),
                                GTK_TOGGLE_BUTTON(page->camera_toggle));
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(page->camera_toggle),
                                 TRUE);
    gtk_box_append(GTK_BOX(toggle), page->camera_toggle);
    gtk_box_append(GTK_BOX(toggle), page->screen_toggle);
    app->video_source = toggle;
    app->video_source_camera = page->camera_toggle;
    app->video_source_screen = page->screen_toggle;
    tdc_ui_set_accessible_name(toggle, "Video source");
    tdc_ui_set_accessible_name(page->camera_toggle, "Phone camera");
    tdc_ui_set_accessible_name(page->screen_toggle, "Phone screen");
    gtk_widget_set_tooltip_text(
        page->screen_toggle,
        "The entire phone display, including notifications, can be captured.");

    g_signal_connect(page->camera_toggle, "toggled",
                     G_CALLBACK(capture_source_toggled), page);
    g_signal_connect(page->screen_toggle, "toggled",
                     G_CALLBACK(capture_source_toggled), page);

    refresh = capture_action(page, TDC_CMD_REFRESH_DEVICES,
                             "Refresh devices", "view-refresh-symbolic");
    gtk_button_set_has_frame(GTK_BUTTON(refresh), FALSE);
    gtk_widget_add_css_class(refresh, "flat");
    gtk_widget_add_css_class(refresh, "td-refresh");

    gtk_box_append(GTK_BOX(toolbar), capture_label("Device"));
    gtk_box_append(GTK_BOX(toolbar), app->device_chooser);
    gtk_box_append(GTK_BOX(toolbar), refresh);
    gtk_box_append(GTK_BOX(toolbar), capture_label("Source"));
    gtk_box_append(GTK_BOX(toolbar), toggle);

    return toolbar;
}

static void capture_save_clicked(GtkButton *button, gpointer user_data)
{
    CapturePage *page = user_data;

    (void)button;
    tdc_ui_save_settings(page->app);
}

/* The Settings page footer, shown below the inspector while a change is unsaved.
 * Only the inspector scroller gives up height, so the preview never moves. */
static GtkWidget *capture_build_save(CapturePage *page)
{
    GtkWidget *footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget *status = capture_label("");

    gtk_widget_add_css_class(footer, "td-page-footer");
    gtk_widget_set_vexpand(footer, FALSE);
    gtk_widget_set_visible(footer, FALSE);

    gtk_widget_set_hexpand(status, TRUE);
    gtk_label_set_ellipsize(GTK_LABEL(status), PANGO_ELLIPSIZE_END);
    page->save_footer = footer;
    page->save_status = GTK_LABEL(status);

    page->save = gtk_button_new_with_label("Save settings");
    gtk_widget_add_css_class(page->save, "suggested-action");
    gtk_widget_set_valign(page->save, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(
        page->save, "Keep these settings for the next time you open the app.");
    g_signal_connect(page->save, "clicked",
                     G_CALLBACK(capture_save_clicked), page);

    gtk_box_append(GTK_BOX(footer), status);
    gtk_box_append(GTK_BOX(footer), page->save);
    return footer;
}

/*
 * Responsive Capture workspace container:
 *  - Preview visible: allocates inspector = clamp(round(w*0.30/8)*8, 288, 360)
 *    on the right and gives all remaining width to the preview on the left.
 *  - Preview hidden: collapses the preview into a compact top strip and
 *    reclaims the workspace below for a centered width-capped inspector.
 */
typedef struct TdcCaptureWorkspace {
    GtkWidget parent_instance;
    GtkWidget *preview;
    GtkWidget *inspector;
    bool preview_hidden;
} TdcCaptureWorkspace;

typedef struct TdcCaptureWorkspaceClass {
    GtkWidgetClass parent_class;
} TdcCaptureWorkspaceClass;

G_DEFINE_TYPE(TdcCaptureWorkspace, tdc_capture_workspace, GTK_TYPE_WIDGET)

static GtkSizeRequestMode workspace_request_mode(GtkWidget *widget)
{
    (void)widget;
    return GTK_SIZE_REQUEST_HEIGHT_FOR_WIDTH;
}

static void workspace_measure(GtkWidget *widget,
                              GtkOrientation orientation,
                              int for_size,
                              int *minimum,
                              int *natural,
                              int *minimum_baseline,
                              int *natural_baseline)
{
    TdcCaptureWorkspace *ws = (TdcCaptureWorkspace *)widget;

    if (orientation == GTK_ORIENTATION_HORIZONTAL) {
        if (ws->preview_hidden) {
            *minimum = 288;
            *natural = 720;
        } else {
            *minimum = 280 + 8 + 260;
            *natural = 756 + 12 + 328;
        }
    } else {
        if (ws->preview_hidden) {
            int ph_min = 36, ph_nat = 36;
            if (ws->preview != NULL && gtk_widget_should_layout(ws->preview)) {
                gtk_widget_measure(ws->preview, GTK_ORIENTATION_VERTICAL,
                                   for_size, &ph_min, &ph_nat, NULL, NULL);
            }
            *minimum = ph_min + 8 + 140;
            *natural = MAX(*minimum, ph_nat + 8 + 420);
        } else {
            *minimum = 180;
            *natural = 480;
        }
    }

    if (minimum_baseline != NULL) {
        *minimum_baseline = -1;
    }
    if (natural_baseline != NULL) {
        *natural_baseline = -1;
    }
}

static void workspace_allocate(GtkWidget *widget,
                               int width,
                               int height,
                               int baseline)
{
    TdcCaptureWorkspace *ws = (TdcCaptureWorkspace *)widget;

    (void)baseline;

    if (ws->preview_hidden) {
        int ph_min = 36, ph_nat = 36;
        int prev_h;
        int insp_w;
        int insp_x;
        int insp_y;
        int insp_h;

        if (ws->preview != NULL && gtk_widget_should_layout(ws->preview)) {
            gtk_widget_measure(ws->preview, GTK_ORIENTATION_VERTICAL,
                               width, &ph_min, &ph_nat, NULL, NULL);
            prev_h = MAX(ph_min, MIN(ph_nat, 48));
            GtkAllocation pa = { 0, 0, MAX(width, 1), MAX(prev_h, 1) };
            gtk_widget_size_allocate(ws->preview, &pa, -1);
        } else {
            prev_h = 0;
        }

        if (ws->inspector != NULL && gtk_widget_should_layout(ws->inspector)) {
            insp_y = prev_h > 0 ? prev_h + 8 : 0;
            insp_h = MAX(1, height - insp_y);
            insp_w = MIN(width, 720);
            insp_x = (width - insp_w) / 2;
            GtkAllocation ia = { insp_x, insp_y, MAX(insp_w, 1), insp_h };
            gtk_widget_size_allocate(ws->inspector, &ia, -1);
        }
        return;
    }

    int gap = width < 860 ? 8 : 12;
    int insp_w = (int)lround(((double)width * 0.30) / 8.0) * 8;
    insp_w = CLAMP(insp_w, 288, 360);
    if (width - gap - insp_w < 280) {
        insp_w = MAX(240, width - gap - 280);
    }
    int prev_w = MAX(1, width - gap - insp_w);

    if (ws->preview != NULL && gtk_widget_should_layout(ws->preview)) {
        GtkAllocation pa = { 0, 0, prev_w, MAX(height, 1) };
        gtk_widget_size_allocate(ws->preview, &pa, -1);
    }
    if (ws->inspector != NULL && gtk_widget_should_layout(ws->inspector)) {
        GtkAllocation ia = { prev_w + gap, 0, MAX(insp_w, 1), MAX(height, 1) };
        gtk_widget_size_allocate(ws->inspector, &ia, -1);
    }
}

static void workspace_dispose(GObject *object)
{
    TdcCaptureWorkspace *ws = (TdcCaptureWorkspace *)object;

    if (ws->preview != NULL) {
        gtk_widget_unparent(ws->preview);
        ws->preview = NULL;
    }
    if (ws->inspector != NULL) {
        gtk_widget_unparent(ws->inspector);
        ws->inspector = NULL;
    }

    G_OBJECT_CLASS(tdc_capture_workspace_parent_class)->dispose(object);
}

static void tdc_capture_workspace_class_init(TdcCaptureWorkspaceClass *klass)
{
    GtkWidgetClass *widget_class = GTK_WIDGET_CLASS(klass);

    widget_class->get_request_mode = workspace_request_mode;
    widget_class->measure = workspace_measure;
    widget_class->size_allocate = workspace_allocate;
    G_OBJECT_CLASS(klass)->dispose = workspace_dispose;
}

static void tdc_capture_workspace_init(TdcCaptureWorkspace *ws)
{
    gtk_widget_add_css_class(GTK_WIDGET(ws), "td-workspace");
    gtk_widget_set_hexpand(GTK_WIDGET(ws), TRUE);
    gtk_widget_set_vexpand(GTK_WIDGET(ws), TRUE);
}

void tdc_ui_capture_set_preview_hidden(TdcUiApp *app, bool hidden)
{
    CapturePage *page;
    TdcCaptureWorkspace *ws;

    if (app == NULL || app->capture_page == NULL) {
        return;
    }
    page = g_object_get_data(G_OBJECT(app->capture_page), "td-capture-page");
    if (page == NULL || page->workspace == NULL) {
        return;
    }
    ws = (TdcCaptureWorkspace *)page->workspace;
    if (ws->preview_hidden != hidden) {
        ws->preview_hidden = hidden;
        gtk_widget_queue_resize(page->workspace);
    }
}

GtkWidget *tdc_ui_capture_page_create(TdcUiApp *app)
{
    CapturePage *page = g_new0(CapturePage, 1);
    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    TdcCaptureWorkspace *ws =
        g_object_new(tdc_capture_workspace_get_type(), NULL);
    GtkWidget *scroll = gtk_scrolled_window_new();
    GtkWidget *inspector = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    GtkWidget *column = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

    page->app = app;
    page->workspace = GTK_WIDGET(ws);
    page->last_size = (TdcSize){1920u, 1080u};
    page->displayed_peak = -60.0;
    g_object_set_data_full(G_OBJECT(root), "td-capture-page", page, g_free);

    gtk_widget_add_css_class(root, "td-page");
    gtk_widget_add_css_class(root, "td-capture-page");
    gtk_widget_set_hexpand(root, TRUE);
    gtk_widget_set_vexpand(root, TRUE);

    gtk_box_append(GTK_BOX(root), capture_build_toolbar(page));

    gtk_widget_add_css_class(scroll, "td-inspector");
    gtk_widget_set_hexpand(scroll, FALSE);
    gtk_widget_set_vexpand(scroll, TRUE);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_width(
        GTK_SCROLLED_WINDOW(scroll), FALSE);
    gtk_scrolled_window_set_propagate_natural_height(
        GTK_SCROLLED_WINDOW(scroll), FALSE);
    gtk_scrolled_window_set_overlay_scrolling(GTK_SCROLLED_WINDOW(scroll),
                                              FALSE);
    gtk_widget_set_margin_end(inspector, 8);
    gtk_widget_set_valign(inspector, GTK_ALIGN_START);
    gtk_widget_set_vexpand(inspector, FALSE);

    capture_build_source(page, inspector);
    capture_build_audio(page, inspector);
    capture_build_transform(page, inspector);
    capture_build_advanced(page, inspector);

    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), inspector);

    gtk_box_append(GTK_BOX(column), scroll);
    gtk_box_append(GTK_BOX(column), capture_build_save(page));

    ws->preview = app->preview_widget;
    ws->inspector = column;
    gtk_widget_set_parent(ws->preview, GTK_WIDGET(ws));
    gtk_widget_set_parent(ws->inspector, GTK_WIDGET(ws));

    gtk_box_append(GTK_BOX(root), GTK_WIDGET(ws));

    return root;
}

static GtkStringList *capture_model(GtkWidget *drop)
{
    return GTK_STRING_LIST(gtk_drop_down_get_model(GTK_DROP_DOWN(drop)));
}

static void capture_model_item(GtkStringList *model,
                               guint index,
                               const char *text)
{
    guint count = g_list_model_get_n_items(G_LIST_MODEL(model));

    if (index == count) {
        gtk_string_list_append(model, text);
    } else if (index < count
               && g_strcmp0(gtk_string_list_get_string(model, index),
                            text) != 0) {
        const char *replacement[] = {text, NULL};

        gtk_string_list_splice(model, index, 1, replacement);
    }
}

static void capture_model_finish(GtkWidget *drop, guint count, guint selected)
{
    GtkStringList *model = capture_model(drop);
    guint old_count = g_list_model_get_n_items(G_LIST_MODEL(model));

    if (old_count > count) {
        gtk_string_list_splice(model, count, old_count - count, NULL);
    }
    gtk_drop_down_set_selected(GTK_DROP_DOWN(drop), selected);
}

static const TdcCapabilities *capture_capabilities(
    const TdcStateSnapshot *snap)
{
    if (!snap->has_selection || !snap->has_capabilities
        || snap->capabilities.token.transport_key
           != snap->selected.transport_key
        || snap->capabilities.token.transport_incarnation
           != snap->selected.transport_incarnation) {
        return NULL;
    }
    return &snap->capabilities;
}

static void capture_sync_cameras(CapturePage *page,
                                 const TdcCaptureProfile *profile,
                                 const TdcCapabilities *caps)
{
    GtkWidget *drop = page->fields[TDC_SETTING_CAMERA];
    GtkStringList *model = capture_model(drop);
    const TdcCameraRef *requested = &profile->source.camera.camera;
    const TdcCameraInfo *selected_info = NULL;
    guint selected = GTK_INVALID_LIST_POSITION;
    guint count = 0;

    page->cameras[count] = (TdcCameraRef){.kind = TDC_CAMERA_AUTO};
    capture_model_item(model, count, "Automatic");
    if (requested->kind == TDC_CAMERA_AUTO) {
        selected = count;
    }
    ++count;

    if (caps != NULL) {
        for (size_t i = 0; i < caps->camera_count; ++i) {
            const TdcCameraInfo *info = &caps->cameras[i];
            char label[TDC_LABEL_MAX] = {0};
            char *fallback = NULL;

            if (info->camera.kind == TDC_CAMERA_AUTO) {
                if (requested->kind == TDC_CAMERA_AUTO) {
                    selected_info = info;
                }
                continue;
            }

            if (info->camera.kind == TDC_CAMERA_PHYSICAL
                && (!caps->physical_camera_extension
                    || !info->physical_binding_supported)) {
                continue;
            }

            if (tdc_device_profile_camera_label(info, label) != TDC_OK
                || label[0] == '\0') {
                if (info->camera.kind == TDC_CAMERA_PHYSICAL) {
                    fallback = g_strdup_printf(
                        "Camera %s · Physical ID %s",
                        info->camera.camera_id, info->camera.physical_id);
                } else {
                    fallback = g_strdup_printf("Camera · ID %s",
                                               info->camera.camera_id);
                }
            }

            page->cameras[count] = info->camera;
            capture_model_item(model, count,
                               fallback != NULL ? fallback : label);
            if (tdc_camera_ref_equal(requested, &info->camera)) {
                selected = count;
                selected_info = info;
            }
            ++count;
            g_free(fallback);
        }
    }

    page->camera_count = count;
    if (selected == GTK_INVALID_LIST_POSITION) {
        char *unavailable;

        if (requested->kind == TDC_CAMERA_PHYSICAL) {
            unavailable = g_strdup_printf("Unavailable · %s / %s",
                                           requested->camera_id,
                                           requested->physical_id);
        } else {
            unavailable = g_strdup_printf("Unavailable · ID %s",
                                           requested->camera_id);
        }
        selected = count;
        capture_model_item(model, count++, unavailable);
        g_free(unavailable);
    }

    capture_model_finish(drop, count, selected);
    gtk_widget_set_sensitive(drop, count > 1);

    if (selected_info != NULL
        && selected_info->camera.kind != TDC_CAMERA_PHYSICAL
        && selected_info->has_zoom_range
        && isfinite(selected_info->min_zoom)
        && isfinite(selected_info->max_zoom)
        && selected_info->min_zoom > 0.0
        && selected_info->max_zoom > selected_info->min_zoom) {
        GtkSpinButton *zoom = GTK_SPIN_BUTTON(
            page->fields[TDC_SETTING_HARDWARE_ZOOM]);
        double requested_zoom = profile->source.camera.hardware_zoom;

        gtk_spin_button_set_range(zoom, selected_info->min_zoom,
                                  selected_info->max_zoom);
        gtk_spin_button_set_value(zoom, CLAMP(
            requested_zoom > 0.0 ? requested_zoom : 1.0,
            selected_info->min_zoom, selected_info->max_zoom));
        gtk_widget_set_visible(page->zoom_group, TRUE);
    } else {
        gtk_widget_set_visible(page->zoom_group, FALSE);
    }
}

static void capture_sync_displays(CapturePage *page,
                                  const TdcCaptureProfile *profile,
                                  const TdcCapabilities *caps)
{
    GtkWidget *drop = page->fields[TDC_SETTING_DISPLAY];
    GtkStringList *model = capture_model(drop);
    uint32_t requested = profile->source.screen.display_id;
    guint selected = GTK_INVALID_LIST_POSITION;
    guint count = 0;

    if (caps != NULL) {
        for (size_t i = 0; i < caps->display_count; ++i) {
            const TdcDisplayInfo *info = &caps->displays[i];
            const char *name = info->name[0] != '\0'
                ? info->name : "Display";
            char *label;

            if (info->native_size.width != 0
                && info->native_size.height != 0) {
                label = g_strdup_printf("%s · ID %u · %u × %u", name,
                                        (unsigned)info->display_id,
                                        (unsigned)info->native_size.width,
                                        (unsigned)info->native_size.height);
            } else {
                label = g_strdup_printf("%s · ID %u", name,
                                        (unsigned)info->display_id);
            }

            page->displays[count] = info->display_id;
            capture_model_item(model, count, label);
            if (requested == info->display_id) {
                selected = count;
            }
            ++count;
            g_free(label);
        }
    }

    page->display_count = count;
    if (selected == GTK_INVALID_LIST_POSITION) {
        char *label = g_strdup_printf(
            caps != NULL ? "Unavailable · ID %u" : "Display · ID %u",
            (unsigned)requested);

        selected = count;
        capture_model_item(model, count++, label);
        g_free(label);
    }

    capture_model_finish(drop, count, selected);
    gtk_widget_set_sensitive(drop, page->display_count != 0);
}

static void capture_sync_encoding(CapturePage *page,
                                  const TdcCaptureProfile *profile,
                                  const TdcCapabilities *caps)
{
    GtkWidget *codec = page->fields[TDC_SETTING_CODEC];
    GtkWidget *encoder = page->fields[TDC_SETTING_ENCODER];
    GtkStringList *codec_model = capture_model(codec);
    GtkStringList *encoder_model = capture_model(encoder);
    bool available[G_N_ELEMENTS(capture_codec_names)] = {false};
    guint codec_selected = GTK_INVALID_LIST_POSITION;
    guint encoder_selected = GTK_INVALID_LIST_POSITION;
    guint count = 0;

    available[TDC_VIDEO_CODEC_AUTO] = true;
    if (caps != NULL && caps->encoder_count != 0) {
        for (size_t i = 0; i < caps->encoder_count; ++i) {
            guint index = (guint)caps->encoders[i].codec;

            if (index < G_N_ELEMENTS(available)) {
                available[index] = true;
            }
        }
    } else {
        for (guint i = 1; i < G_N_ELEMENTS(available); ++i) {
            available[i] = true;
        }
    }

    for (guint i = 0; i < G_N_ELEMENTS(available); ++i) {
        if (!available[i]) {
            continue;
        }
        page->codecs[count] = (TdcVideoCodec)i;
        capture_model_item(codec_model, count, capture_codec_names[i]);
        if ((guint)profile->codec == i) {
            codec_selected = count;
        }
        ++count;
    }

    page->codec_count = count;
    if (codec_selected == GTK_INVALID_LIST_POSITION) {
        const char *name = (guint)profile->codec
                                < G_N_ELEMENTS(capture_codec_names)
            ? capture_codec_names[(guint)profile->codec] : "Codec";
        char *label = g_strdup_printf("%s · Unavailable", name);

        codec_selected = count;
        capture_model_item(codec_model, count++, label);
        g_free(label);
    }
    capture_model_finish(codec, count, codec_selected);

    count = 0;
    page->encoders[count][0] = '\0';
    capture_model_item(encoder_model, count, "Automatic");
    if (profile->encoder[0] == '\0') {
        encoder_selected = count;
    }
    ++count;

    if (caps != NULL) {
        for (size_t i = 0; i < caps->encoder_count; ++i) {
            const TdcEncoderInfo *info = &caps->encoders[i];
            bool duplicate = false;

            if (info->name[0] == '\0'
                || (profile->codec != TDC_VIDEO_CODEC_AUTO
                    && info->codec != profile->codec)) {
                continue;
            }

            for (guint j = 1; j < count; ++j) {
                if (strcmp(page->encoders[j], info->name) == 0) {
                    duplicate = true;
                    break;
                }
            }
            if (duplicate) {
                continue;
            }

            g_strlcpy(page->encoders[count], info->name,
                      sizeof page->encoders[count]);
            capture_model_item(encoder_model, count, info->name);
            if (strcmp(profile->encoder, info->name) == 0) {
                encoder_selected = count;
            }
            ++count;
        }
    }

    page->encoder_count = count;
    if (encoder_selected == GTK_INVALID_LIST_POSITION) {
        char *label = g_strdup_printf("%s · Unavailable", profile->encoder);

        encoder_selected = count;
        capture_model_item(encoder_model, count++, label);
        g_free(label);
    }
    capture_model_finish(encoder, count, encoder_selected);

    gtk_widget_set_sensitive(encoder, count > 1);
    gtk_widget_set_tooltip_text(
        encoder, profile->encoder[0] != '\0'
            ? profile->encoder : "Choose a compatible phone encoder.");
    gtk_spin_button_set_value(
        GTK_SPIN_BUTTON(page->fields[TDC_SETTING_BITRATE]),
        (double)profile->bitrate_bps / 1000000.0);
}

static void capture_sync_meter(CapturePage *page,
                               const TdcMicMeter *meter,
                               bool enabled)
{
    gint64 now = g_get_monotonic_time();
    bool valid = enabled && meter->has_pcm
        && !isnan(meter->pre_mute_peak_dbfs);
    double peak;
    double elapsed;
    char *text;

    if (!valid) {
        if (page->meter_valid || page->meter_updated == 0) {
            gtk_level_bar_set_value(GTK_LEVEL_BAR(page->meter), 0.0);
            gtk_label_set_text(page->meter_text, "—");
            tdc_ui_set_tone(GTK_WIDGET(page->meter_text), TDC_TONE_NEUTRAL);
        }

        page->meter_valid = false;
        page->meter_updated = now;
        page->peak_hold_until = 0;
        page->last_sample = 0;
        page->displayed_peak = -60.0;
        return;
    }

    if (gtk_widget_get_root(page->meter) != NULL
        && !gtk_widget_get_mapped(page->meter)) {
        if (page->meter_valid) {
            gtk_level_bar_set_value(GTK_LEVEL_BAR(page->meter), 0.0);
            gtk_label_set_text(page->meter_text, "—");
            tdc_ui_set_tone(GTK_WIDGET(page->meter_text), TDC_TONE_NEUTRAL);
        }
        page->meter_valid = false;
        return;
    }

    if (page->meter_valid && now - page->meter_updated < 35000) {
        return;
    }

    peak = CLAMP(meter->pre_mute_peak_dbfs, -60.0, 0.0);

    if (!page->meter_valid || peak >= page->displayed_peak) {
        if (!page->meter_valid || meter->sampled_at_us != page->last_sample) {
            page->peak_hold_until = now + 750000;
        }
        page->displayed_peak = peak;
    } else if (now > page->peak_hold_until) {
        gint64 start = MAX(page->meter_updated, page->peak_hold_until);

        elapsed = (double)(now - start) / 1000000.0;
        page->displayed_peak = MAX(peak,
                                    page->displayed_peak - 24.0 * elapsed);
    }

    page->meter_valid = true;
    page->meter_updated = now;
    page->last_sample = meter->sampled_at_us;
    gtk_level_bar_set_value(GTK_LEVEL_BAR(page->meter),
                            page->displayed_peak + 60.0);

    if (meter->pre_mute_peak_dbfs <= -60.0) {
        text = g_strdup("≤ −60 dBFS");
    } else {
        text = g_strdup_printf("%.0f dBFS", peak);
    }

    gtk_label_set_text(page->meter_text, text);
    g_free(text);
    tdc_ui_set_tone(GTK_WIDGET(page->meter_text),
                    peak > -3.0 ? TDC_TONE_ERROR
                    : peak >= -12.0 ? TDC_TONE_WARNING
                                    : TDC_TONE_NEUTRAL);
}

static void capture_sync_save(CapturePage *page,
                              const TdcStateSnapshot *snap,
                              const TdcPresentation *pres)
{
    const TdcConfigState *config = &snap->config_state;
    bool visible = config->dirty || config->save_in_progress;
    TdcStatusTone tone;
    const char *text = tdc_ui_save_status(snap, pres, &tone);

    if (visible && g_strcmp0(gtk_label_get_text(page->save_status), text) != 0) {
        gtk_label_set_text(page->save_status, text);
        gtk_widget_set_tooltip_text(GTK_WIDGET(page->save_status), text);
    }
    tdc_ui_set_tone(GTK_WIDGET(page->save_status), tone);

    if (!visible && gtk_widget_has_focus(page->save)) {
        /* Hiding the focused button would drop keyboard focus. */
        gtk_widget_grab_focus(page->app->device_chooser);
    }
    gtk_widget_set_sensitive(page->save, !pres->config_write_protected
                             && !config->save_in_progress);
    gtk_widget_set_visible(page->save_footer, visible);
}

static const char *capture_field_name(TdcSetting setting)
{
    switch (setting) {
    case TDC_SETTING_CAMERA:
        return "Camera";
    case TDC_SETTING_DISPLAY:
        return "Display";
    case TDC_SETTING_SIZE:
        return "Dimensions";
    case TDC_SETTING_FPS:
        return "Frame rate";
    case TDC_SETTING_ORIENTATION:
        return "Orientation";
    case TDC_SETTING_CODEC:
        return "Video codec";
    case TDC_SETTING_BITRATE:
        return "Video bitrate";
    case TDC_SETTING_ENCODER:
        return "Encoder";
    case TDC_SETTING_HARDWARE_ZOOM:
        return "Camera zoom";
    case TDC_SETTING_AUDIO_SOURCE:
        return "Audio source";
    default:
        return "Profile";
    }
}

void tdc_ui_capture_page_sync(TdcUiApp *app,
                              const TdcStateSnapshot *snap,
                              const TdcPresentation *pres)
{
    CapturePage *page;
    const TdcCaptureProfile *profile;
    const TdcCapabilities *caps;
    TdcCaptureProfile defaults;
    bool was_syncing;
    bool camera;
    bool automatic_size;
    bool audio;
    guint rotation = GTK_INVALID_LIST_POSITION;

    if (app->capture_page == NULL) {
        return;
    }

    page = g_object_get_data(G_OBJECT(app->capture_page), "td-capture-page");
    if (page == NULL) {
        return;
    }

    was_syncing = app->syncing;
    app->syncing = true;

    camera = snap->video_source == TDC_SOURCE_CAMERA;
    profile = &snap->profiles.draft.value;
    if (profile->kind != snap->video_source) {
        tdc_capture_profile_defaults(snap->video_source, &defaults);
        profile = &defaults;
    }
    caps = capture_capabilities(snap);

    if (!page->initialized
        || page->last_source != snap->video_source
        || page->last_device.transport_key != snap->selected.transport_key
        || page->last_device.transport_incarnation
           != snap->selected.transport_incarnation) {
        page->last_size = (TdcSize){1920u, 1080u};
        page->last_source = snap->video_source;
        page->last_device = snap->selected;
        page->initialized = true;
        page->meter_valid = false;
    }

    gtk_toggle_button_set_active(
        GTK_TOGGLE_BUTTON(camera ? page->camera_toggle : page->screen_toggle),
        TRUE);
    gtk_widget_set_sensitive(app->video_source,
                             pres->can_change_video_source);
    gtk_widget_set_tooltip_text(
        app->video_source,
        pres->can_change_video_source
            ? "Choose the phone camera or screen."
            : "Stop capture to change the device or video source.");

    gtk_widget_set_sensitive(page->profile_controls, pres->can_edit_profile);
    gtk_widget_set_visible(page->camera_group, camera);
    gtk_widget_set_visible(page->display_group, !camera);
    gtk_widget_set_visible(page->orientation_group, !camera);
    gtk_widget_set_visible(page->privacy, !camera);

    if (camera) {
        capture_sync_cameras(page, profile, caps);
    } else {
        capture_sync_displays(page, profile, caps);
        gtk_widget_set_visible(page->zoom_group, FALSE);
    }

    gtk_drop_down_set_selected(
        GTK_DROP_DOWN(page->fields[TDC_SETTING_PROFILE]),
        (guint)profile->preset);
    gtk_drop_down_set_selected(
        GTK_DROP_DOWN(page->fields[TDC_SETTING_ORIENTATION]),
        (guint)profile->orientation);
    gtk_widget_set_visible(page->custom,
                           profile->preset == TDC_PROFILE_CUSTOM);

    automatic_size = profile->size.width == 0 && profile->size.height == 0;
    if (!automatic_size) {
        page->last_size = profile->size;
    }
    gtk_check_button_set_label(GTK_CHECK_BUTTON(page->automatic_size),
                               camera ? "Automatic size"
                                      : "Use native display size");
    gtk_check_button_set_active(GTK_CHECK_BUTTON(page->automatic_size),
                                automatic_size);
    gtk_widget_set_sensitive(page->dimensions, !automatic_size);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(page->width),
                              (double)page->last_size.width);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(page->height),
                              (double)page->last_size.height);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(page->fields[TDC_SETTING_FPS]),
                              (double)profile->fps);

    capture_sync_encoding(page, profile, caps);
    gtk_widget_set_sensitive(page->fields[TDC_SETTING_CODEC],
                             pres->can_edit_profile);
    gtk_widget_set_sensitive(page->fields[TDC_SETTING_BITRATE],
                             pres->can_edit_profile);
    gtk_widget_set_sensitive(page->fields[TDC_SETTING_ENCODER],
                             pres->can_edit_profile
                             && (page->encoder_count > 1
                                 || profile->encoder[0] != '\0'));
    gtk_widget_set_sensitive(page->fields[TDC_SETTING_HARDWARE_ZOOM],
                             pres->can_edit_profile);

    audio = profile->audio_source == TDC_AUDIO_PHONE_MIC;
    gtk_drop_down_set_selected(
        GTK_DROP_DOWN(page->fields[TDC_SETTING_AUDIO_SOURCE]),
        (guint)profile->audio_source);
    gtk_widget_set_sensitive(
        page->fields[TDC_SETTING_AUDIO_SOURCE],
        pres->can_edit_profile
        && (caps == NULL || caps->phone_mic_supported || audio));
    gtk_widget_set_tooltip_text(
        page->fields[TDC_SETTING_AUDIO_SOURCE],
        caps != NULL && !caps->phone_mic_supported
            ? "Phone microphone capture is unavailable on this transport."
            : NULL);
    gtk_widget_set_visible(page->audio_details, audio);
    gtk_check_button_set_active(
        GTK_CHECK_BUTTON(page->fields[TDC_SETTING_MUTE_OUTPUT]),
        snap->publication.muted);
    gtk_widget_set_sensitive(page->fields[TDC_SETTING_MUTE_OUTPUT],
                             pres->can_mute);
    gtk_widget_set_visible(page->mute_hint,
                           audio && snap->publication.muted
                           && snap->publication.audio_enabled);
    capture_sync_meter(page, &snap->mic_meter, audio);

    for (guint i = 0; i < G_N_ELEMENTS(capture_rotation_values); ++i) {
        if (capture_rotation_values[i] == snap->composition.transform.rotation) {
            rotation = i;
            break;
        }
    }

    gtk_drop_down_set_selected(
        GTK_DROP_DOWN(page->fields[TDC_SETTING_OUTPUT_ROTATION]), rotation);
    gtk_drop_down_set_selected(
        GTK_DROP_DOWN(page->fields[TDC_SETTING_FRAMING]),
        (guint)snap->composition.transform.framing);
    gtk_check_button_set_active(
        GTK_CHECK_BUTTON(page->fields[TDC_SETTING_MIRROR]),
        snap->composition.transform.mirror);

    gtk_widget_set_visible(page->restart_badge, pres->restart_pending);
    gtk_widget_set_visible(page->next_badge, pres->next_start_changes);
    gtk_widget_set_visible(page->invalid_badge, pres->profile_invalid);

    if (pres->profile_invalid) {
        TdcError error = snap->profiles.validation_issue.error;
        char *message = g_strdup_printf(
            "Invalid profile · %s\n%s",
            capture_field_name(pres->invalid_setting),
            tdc_ui_error_label(error == TDC_OK
                               ? TDC_ERR_INVALID_PROFILE : error));

        gtk_label_set_text(GTK_LABEL(page->invalid_badge), message);
        g_free(message);
    }

    for (guint i = 1; i < (guint)TDC_SETTING_COUNT; ++i) {
        GtkWidget *field = page->fields[i];

        if (field == NULL) {
            continue;
        }
        if (pres->profile_invalid && (guint)pres->invalid_setting == i) {
            gtk_widget_add_css_class(field, "error");
        } else {
            gtk_widget_remove_css_class(field, "error");
        }
    }

    if (pres->profile_invalid && pres->invalid_setting == TDC_SETTING_SIZE) {
        gtk_widget_add_css_class(page->dimensions, "error");
    } else {
        gtk_widget_remove_css_class(page->dimensions, "error");
    }

    capture_sync_save(page, snap, pres);

    app->syncing = was_syncing;
}
