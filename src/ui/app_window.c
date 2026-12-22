#include "ui_internal.h"

#include <string.h>

enum {
    UI_STATUS_COUNT = 4,
    UI_REGION_COUNT = 4
};

struct TdcUiShell {
    TdcUiApp *app;

    GtkWidget *pages[TDC_UI_PAGE_COUNT];
    GWeakRef page_focus[TDC_UI_PAGE_COUNT];

    GtkWidget *output_grid;
    GtkLabel *camera_name;
    GtkLabel *mic_name;
    GtkLabel *v4l2_name;
    GtkWidget *v4l2_box;
    GtkWidget *v4l2_dot;
    GtkWidget *v4l2_caption;
    GtkWidget *v4l2_copy;
    GtkLabel *v4l2_status;
    GtkLabel *test_result;

    GMainContext *context;
    GMutex notification_lock;
    GSource *notification_source;
    bool state_pending;
    bool preview_pending;
    bool notifications_stopped;

    guint notice_source;
    guint compact_source;
    bool pending_compact;
    bool compact_active;
    char *notice;
    TdcStatusTone notice_tone;

    int saved_width;
    int saved_height;
    bool saved_maximized;

    TdcUiPage current_page;
    TdcCaptureStatus last_capture;
    TdcAdbStatus last_adb;
    TdcMicStatus last_mic;
    TdcPairStage last_pairing;

    bool initialized;
    bool refreshing;
    bool refresh_again;
    bool shutdown_sent;
    bool window_closed;

    GtkWindow *save_prompt;
    bool saving_config;
    bool close_after_save;
    bool close_confirmed;
    guint close_source;
};

static const char *const page_names[TDC_UI_PAGE_COUNT] = {
    "capture", "mixer", "devices", "settings", "diagnostics"
};

static const char *const page_titles[TDC_UI_PAGE_COUNT] = {
    "Capture", "Mixer", "Devices", "Settings", "Diagnostics"
};

static const char *lookup_label(const char *const *labels,
                                size_t count,
                                unsigned value)
{
    if ((size_t)value >= count || labels[value] == NULL) {
        return "Unknown";
    }

    return labels[value];
}

const char *tdc_ui_adb_label(TdcAdbStatus status)
{
    static const char *const labels[] = {
        [TDC_ADB_STATUS_UNKNOWN] = "Not checked",
        [TDC_ADB_STATUS_CHECKING] = "Checking",
        [TDC_ADB_STATUS_READY] = "Ready",
        [TDC_ADB_STATUS_NO_DEVICE] = "No device",
        [TDC_ADB_STATUS_CONNECTED] = "Connected",
        [TDC_ADB_STATUS_UNAUTHORIZED] = "Unauthorized",
        [TDC_ADB_STATUS_OFFLINE] = "Offline",
        [TDC_ADB_STATUS_NO_PERMISSIONS] = "No permissions",
        [TDC_ADB_STATUS_CONFLICT] = "Conflict",
        [TDC_ADB_STATUS_UNAVAILABLE] = "Unavailable",
        [TDC_ADB_STATUS_FAILED] = "Failed"
    };

    return lookup_label(labels, G_N_ELEMENTS(labels), (unsigned)status);
}

const char *tdc_ui_capture_label(TdcCaptureStatus status)
{
    static const char *const labels[] = {
        [TDC_CAPTURE_STATUS_STOPPED] = "Stopped",
        [TDC_CAPTURE_STATUS_PROBING] = "Probing",
        [TDC_CAPTURE_STATUS_READY] = "Ready",
        [TDC_CAPTURE_STATUS_STARTING] = "Starting",
        [TDC_CAPTURE_STATUS_LIVE] = "Live",
        [TDC_CAPTURE_STATUS_WAITING] = "Waiting",
        [TDC_CAPTURE_STATUS_RECONFIGURING] = "Reconfiguring",
        [TDC_CAPTURE_STATUS_RECONNECTING] = "Reconnecting",
        [TDC_CAPTURE_STATUS_STOPPING] = "Stopping",
        [TDC_CAPTURE_STATUS_FAILED] = "Failed"
    };

    return lookup_label(labels, G_N_ELEMENTS(labels), (unsigned)status);
}

const char *tdc_ui_camera_label(TdcCameraStatus status)
{
    static const char *const labels[] = {
        [TDC_CAMERA_STATUS_UNAVAILABLE] = "Unavailable",
        [TDC_CAMERA_STATUS_REGISTERING] = "Registering",
        [TDC_CAMERA_STATUS_READY] = "Available",
        [TDC_CAMERA_STATUS_IDLE] = "Idle",
        [TDC_CAMERA_STATUS_NEGOTIATING] = "Negotiating",
        [TDC_CAMERA_STATUS_STREAMING] = "Streaming",
        [TDC_CAMERA_STATUS_SLATE] = "Idle slate",
        [TDC_CAMERA_STATUS_RECONFIGURING] = "Reconfiguring",
        [TDC_CAMERA_STATUS_LIVE] = "Live",
        [TDC_CAMERA_STATUS_STALE] = "Stale",
        [TDC_CAMERA_STATUS_FAILED] = "Failed"
    };

    return lookup_label(labels, G_N_ELEMENTS(labels), (unsigned)status);
}

const char *tdc_ui_mic_label(TdcMicStatus status)
{
    static const char *const labels[] = {
        [TDC_MIC_STATUS_UNAVAILABLE] = "Unavailable",
        [TDC_MIC_STATUS_REGISTERING] = "Registering",
        [TDC_MIC_STATUS_READY] = "Available",
        [TDC_MIC_STATUS_IDLE] = "Idle",
        [TDC_MIC_STATUS_NEGOTIATING] = "Negotiating",
        [TDC_MIC_STATUS_OFF] = "Off",
        [TDC_MIC_STATUS_WAITING] = "Waiting",
        [TDC_MIC_STATUS_LIVE] = "Forwarding",
        [TDC_MIC_STATUS_MUTED] = "Muted",
        [TDC_MIC_STATUS_SILENCE] = "Silence",
        [TDC_MIC_STATUS_STALE] = "Stale",
        [TDC_MIC_STATUS_FAILED] = "Failed"
    };

    return lookup_label(labels, G_N_ELEMENTS(labels), (unsigned)status);
}

const char *tdc_ui_tone_class(TdcStatusTone tone)
{
    switch (tone) {
    case TDC_TONE_INFO:
        return "td-tone-info";
    case TDC_TONE_SUCCESS:
        return "td-tone-success";
    case TDC_TONE_WARNING:
        return "td-tone-warning";
    case TDC_TONE_ERROR:
        return "td-tone-error";
    case TDC_TONE_NEUTRAL:
    default:
        return "td-tone-neutral";
    }
}

const char *tdc_ui_error_label(TdcError error)
{
    static const char *const labels[] = {
        [TDC_OK] = "Ready.",
        [TDC_ERR_INVALID_ARGUMENT] = "Check the supplied value.",
        [TDC_ERR_INVALID_STATE] = "This action is unavailable right now.",
        [TDC_ERR_INVALID_UTF8] = "The text contains invalid characters.",
        [TDC_ERR_OUT_OF_RANGE] = "The value is outside the supported range.",
        [TDC_ERR_CAPACITY] = "The supported capacity was exceeded.",
        [TDC_ERR_TRUNCATED] = "The supplied information is incomplete.",
        [TDC_ERR_MALFORMED] = "The supplied information is malformed.",
        [TDC_ERR_UNSUPPORTED] = "This feature is unsupported.",
        [TDC_ERR_NOT_FOUND] = "The requested item could not be found.",
        [TDC_ERR_AMBIGUOUS] = "Choose the intended device or endpoint.",
        [TDC_ERR_BUSY] = "Another operation is still in progress.",
        [TDC_ERR_STALE] = "The selection changed. Try again.",
        [TDC_ERR_CANCELED] = "The operation was canceled.",
        [TDC_ERR_TIMEOUT] = "The operation timed out.",
        [TDC_ERR_NO_MEMORY] = "There is insufficient memory.",
        [TDC_ERR_IO] = "An input or output operation failed.",
        [TDC_ERR_PERMISSION] = "Permission was denied.",
        [TDC_ERR_DEPENDENCY] = "A required dependency is unavailable.",
        [TDC_ERR_ADB_MISSING] = "Install ADB or select its executable.",
        [TDC_ERR_ADB_CONFLICT] = "Another ADB server is incompatible.",
        [TDC_ERR_ADB_PROTOCOL] = "The ADB protocol is incompatible.",
        [TDC_ERR_ADB_UNAVAILABLE] = "ADB is unavailable.",
        [TDC_ERR_DEVICE_NOT_SELECTED] = "Choose an Android device.",
        [TDC_ERR_DEVICE_UNAUTHORIZED] = "Authorize this computer on the phone.",
        [TDC_ERR_DEVICE_OFFLINE] = "The selected device is offline.",
        [TDC_ERR_DEVICE_NO_PERMISSIONS] = "Check USB device permissions.",
        [TDC_ERR_DEVICE_DISCONNECTED] = "The selected device disconnected.",
        [TDC_ERR_IDENTITY_MISMATCH] = "The device identity could not be verified.",
        [TDC_ERR_ENDPOINT_EXPIRED] = "The wireless endpoint expired.",
        [TDC_ERR_PAIR_FAILED] = "Wireless pairing failed.",
        [TDC_ERR_CONNECT_FAILED] = "The device connection failed.",
        [TDC_ERR_PROBE_FAILED] = "Device capabilities could not be read.",
        [TDC_ERR_INVALID_PROFILE] = "Review the selected capture settings.",
        [TDC_ERR_PHYSICAL_CAMERA_UNAVAILABLE] = "The selected physical lens is unavailable.",
        [TDC_ERR_PHYSICAL_CAMERA_UNCONFIRMED] = "The selected lens could not be confirmed.",
        [TDC_ERR_SERVER_UNAVAILABLE] = "The capture server is unavailable.",
        [TDC_ERR_SERVER_MISMATCH] = "The capture server version is incompatible.",
        [TDC_ERR_LAUNCH_FAILED] = "The capture process could not start.",
        [TDC_ERR_EXPORT_PROTOCOL] = "The capture stream protocol is invalid.",
        [TDC_ERR_FIRST_FRAME_TIMEOUT] = "The first video frame did not arrive.",
        [TDC_ERR_CONTENT_STALE] = "The source stopped providing fresh content.",
        [TDC_ERR_DECODE] = "Video decoding failed.",
        [TDC_ERR_RENDER] = "Video rendering failed.",
        [TDC_ERR_FORMAT] = "The requested media format is unavailable.",
        [TDC_ERR_PIPEWIRE] = "The PipeWire output failed.",
        [TDC_ERR_V4L2] = "The V4L2 output failed.",
        [TDC_ERR_CONFIG_CORRUPT] = "The configuration is damaged and protected.",
        [TDC_ERR_CONFIG_FUTURE] = "A newer application version saved these settings.",
        [TDC_ERR_CONFIG_MIGRATION] = "The settings could not be migrated.",
        [TDC_ERR_CONFIG_READ_ONLY] = "The configuration is read-only.",
        [TDC_ERR_INTERNAL] = "An internal error occurred."
    };

    if ((unsigned)error >= G_N_ELEMENTS(labels)
        || labels[(unsigned)error] == NULL) {
        return "An unexpected error occurred.";
    }

    return labels[(unsigned)error];
}

void tdc_ui_set_tone(GtkWidget *widget, TdcStatusTone tone)
{
    static const char *const classes[] = {
        "td-tone-neutral",
        "td-tone-info",
        "td-tone-success",
        "td-tone-warning",
        "td-tone-error"
    };
    const char *selected;

    if (widget == NULL) {
        return;
    }

    selected = tdc_ui_tone_class(tone);

    for (size_t i = 0; i < G_N_ELEMENTS(classes); ++i) {
        if (g_str_equal(classes[i], selected)) {
            if (!gtk_widget_has_css_class(widget, classes[i])) {
                gtk_widget_add_css_class(widget, classes[i]);
            }
        } else if (gtk_widget_has_css_class(widget, classes[i])) {
            gtk_widget_remove_css_class(widget, classes[i]);
        }
    }
}

void tdc_ui_set_accessible_name(GtkWidget *widget, const char *name)
{
    if (widget != NULL && name != NULL) {
        gtk_accessible_update_property(GTK_ACCESSIBLE(widget),
                                       GTK_ACCESSIBLE_PROPERTY_LABEL,
                                       name,
                                       -1);
    }
}

void tdc_ui_set_compact_layout(TdcUiApp *app, bool compact)
{
    if (app == NULL || app->root == NULL || app->shell == NULL) {
        return;
    }

    if (app->shell->compact_active == compact) {
        return;
    }

    app->shell->compact_active = compact;
    if (compact) {
        gtk_widget_add_css_class(app->root, "td-compact-layout");
    } else {
        gtk_widget_remove_css_class(app->root, "td-compact-layout");
    }
}

/*
 * Centered maximum-width wrapper for form pages and hidden-preview inspector.
 */
typedef struct TdcWidthClamp {
    GtkWidget parent_instance;
    GtkWidget *child;
    int max_width;
} TdcWidthClamp;

typedef struct TdcWidthClampClass {
    GtkWidgetClass parent_class;
} TdcWidthClampClass;

G_DEFINE_TYPE(TdcWidthClamp, tdc_width_clamp, GTK_TYPE_WIDGET)

static GtkSizeRequestMode clamp_request_mode(GtkWidget *widget)
{
    (void)widget;
    return GTK_SIZE_REQUEST_HEIGHT_FOR_WIDTH;
}

static void clamp_measure(GtkWidget *widget,
                          GtkOrientation orientation,
                          int for_size,
                          int *minimum,
                          int *natural,
                          int *minimum_baseline,
                          int *natural_baseline)
{
    TdcWidthClamp *clamp = (TdcWidthClamp *)widget;
    int child_min = 0;
    int child_nat = 0;

    if (clamp->child != NULL && gtk_widget_should_layout(clamp->child)) {
        if (orientation == GTK_ORIENTATION_HORIZONTAL) {
            gtk_widget_measure(clamp->child, orientation, for_size,
                               &child_min, &child_nat, NULL, NULL);
            if (clamp->max_width > 0) {
                child_nat = MIN(MAX(child_min, child_nat),
                                MAX(child_min, clamp->max_width));
            }
        } else {
            int eff = for_size;
            if (eff > 0 && clamp->max_width > 0 && eff > clamp->max_width) {
                eff = clamp->max_width;
            }
            gtk_widget_measure(clamp->child, orientation, eff,
                               &child_min, &child_nat, NULL, NULL);
        }
    }

    *minimum = child_min;
    *natural = MAX(child_min, child_nat);
    if (minimum_baseline != NULL) {
        *minimum_baseline = -1;
    }
    if (natural_baseline != NULL) {
        *natural_baseline = -1;
    }
}

static void clamp_allocate(GtkWidget *widget,
                           int width,
                           int height,
                           int baseline)
{
    TdcWidthClamp *clamp = (TdcWidthClamp *)widget;

    (void)baseline;

    if (clamp->child == NULL || !gtk_widget_should_layout(clamp->child)) {
        return;
    }

    int alloc_w = (clamp->max_width > 0 && width > clamp->max_width)
        ? clamp->max_width : width;
    int x = (width - alloc_w) / 2;
    GtkAllocation alloc = {
        .x = x,
        .y = 0,
        .width = MAX(alloc_w, 1),
        .height = MAX(height, 1)
    };

    gtk_widget_size_allocate(clamp->child, &alloc, -1);
}

static void clamp_dispose(GObject *object)
{
    TdcWidthClamp *clamp = (TdcWidthClamp *)object;

    if (clamp->child != NULL) {
        gtk_widget_unparent(clamp->child);
        clamp->child = NULL;
    }

    G_OBJECT_CLASS(tdc_width_clamp_parent_class)->dispose(object);
}

static void tdc_width_clamp_class_init(TdcWidthClampClass *klass)
{
    GtkWidgetClass *widget_class = GTK_WIDGET_CLASS(klass);

    widget_class->get_request_mode = clamp_request_mode;
    widget_class->measure = clamp_measure;
    widget_class->size_allocate = clamp_allocate;
    G_OBJECT_CLASS(klass)->dispose = clamp_dispose;
}

static void tdc_width_clamp_init(TdcWidthClamp *clamp)
{
    (void)clamp;
}

GtkWidget *tdc_ui_width_clamp_new(GtkWidget *child, int max_width)
{
    TdcWidthClamp *clamp = g_object_new(tdc_width_clamp_get_type(), NULL);

    clamp->max_width = max_width;
    clamp->child = child;
    gtk_widget_set_hexpand(GTK_WIDGET(clamp), TRUE);
    if (child != NULL) {
        gtk_widget_set_parent(child, GTK_WIDGET(clamp));
    }
    return GTK_WIDGET(clamp);
}

static void dropdown_closed_setup(GtkSignalListItemFactory *factory,
                                  GtkListItem *item,
                                  gpointer user_data)
{
    int max_chars = GPOINTER_TO_INT(user_data);
    GtkWidget *label = gtk_label_new("");

    (void)factory;

    gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
    gtk_label_set_single_line_mode(GTK_LABEL(label), TRUE);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    if (max_chars > 0) {
        gtk_label_set_max_width_chars(GTK_LABEL(label), max_chars);
    }
    gtk_widget_set_hexpand(label, TRUE);
    gtk_list_item_set_child(item, label);
}

static void dropdown_popup_setup(GtkSignalListItemFactory *factory,
                                 GtkListItem *item,
                                 gpointer user_data)
{
    GtkWidget *label = gtk_label_new("");

    (void)factory;
    (void)user_data;

    gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
    gtk_label_set_wrap(GTK_LABEL(label), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(label), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_max_width_chars(GTK_LABEL(label), 44);
    gtk_list_item_set_child(item, label);
}

static void dropdown_item_bind(GtkSignalListItemFactory *factory,
                               GtkListItem *item,
                               gpointer user_data)
{
    GtkWidget *label = gtk_list_item_get_child(item);
    GObject *obj = gtk_list_item_get_item(item);
    const char *text = "";

    (void)factory;
    (void)user_data;

    if (GTK_IS_STRING_OBJECT(obj)) {
        text = gtk_string_object_get_string(GTK_STRING_OBJECT(obj));
    }
    if (GTK_IS_LABEL(label)) {
        gtk_label_set_text(GTK_LABEL(label), text != NULL ? text : "");
    }
}

void tdc_ui_dropdown_set_ellipsized(GtkDropDown *drop, int max_chars)
{
    GtkListItemFactory *closed_factory;
    GtkListItemFactory *list_factory;

    g_return_if_fail(GTK_IS_DROP_DOWN(drop));

    closed_factory = gtk_signal_list_item_factory_new();
    g_signal_connect(closed_factory, "setup",
                     G_CALLBACK(dropdown_closed_setup),
                     GINT_TO_POINTER(max_chars));
    g_signal_connect(closed_factory, "bind",
                     G_CALLBACK(dropdown_item_bind), NULL);

    list_factory = gtk_signal_list_item_factory_new();
    g_signal_connect(list_factory, "setup",
                     G_CALLBACK(dropdown_popup_setup), NULL);
    g_signal_connect(list_factory, "bind",
                     G_CALLBACK(dropdown_item_bind), NULL);

    gtk_drop_down_set_factory(drop, closed_factory);
    gtk_drop_down_set_list_factory(drop, list_factory);

    g_object_unref(closed_factory);
    g_object_unref(list_factory);
}

/*
 * The navigation widget measures actual font-dependent child sizes.
 * Its height-for-width allocation supports a single status line,
 * a two-column status grid and a separate status band.
 */
typedef struct TdcNavigation {
    GtkWidget parent_instance;
    TdcUiApp *app;
    GtkWidget *tabs;
    GtkWidget *status[UI_STATUS_COUNT];
} TdcNavigation;

typedef struct TdcNavigationClass {
    GtkWidgetClass parent_class;
} TdcNavigationClass;

typedef struct NavLayout {
    int tabs_width;
    int tabs_height;
    int widths[UI_STATUS_COUNT];
    int heights[UI_STATUS_COUNT];
    int column[2];
    int row[2];
    int one_width;
    int two_width;
    int status_height;
    int height;
    bool one_line;
    bool below;
} NavLayout;

G_DEFINE_TYPE(TdcNavigation, tdc_navigation, GTK_TYPE_WIDGET)

static int measure_natural(GtkWidget *widget, GtkOrientation orientation)
{
    int natural = 0;

    gtk_widget_measure(widget, orientation, -1,
                       NULL, &natural, NULL, NULL);

    return natural;
}

static NavLayout navigation_layout(TdcNavigation *nav, int width)
{
    NavLayout layout = { 0 };
    int one_height = 0;

    layout.tabs_width = measure_natural(nav->tabs,
                                        GTK_ORIENTATION_HORIZONTAL);
    layout.tabs_height = measure_natural(nav->tabs,
                                         GTK_ORIENTATION_VERTICAL);

    for (int i = 0; i < UI_STATUS_COUNT; ++i) {
        int column = i % 2;
        int row = i / 2;

        layout.widths[i] =
            measure_natural(nav->status[i], GTK_ORIENTATION_HORIZONTAL);
        layout.heights[i] =
            measure_natural(nav->status[i], GTK_ORIENTATION_VERTICAL);

        layout.column[column] =
            MAX(layout.column[column], layout.widths[i]);
        layout.row[row] =
            MAX(layout.row[row], layout.heights[i]);

        layout.one_width += layout.widths[i];
        one_height = MAX(one_height, layout.heights[i]);
    }

    layout.one_width += 36;
    layout.two_width = layout.column[0] + layout.column[1] + 12;

    layout.below = width >= 0
        && width < layout.tabs_width + 12 + layout.two_width;

    layout.one_line = width < 0
        || (layout.below
            ? width >= layout.one_width
            : width >= layout.tabs_width + 12 + layout.one_width);

    layout.status_height = layout.one_line
        ? one_height
        : layout.row[0] + layout.row[1] + 2;

    layout.height = layout.below
        ? layout.tabs_height + 6 + layout.status_height + 8
        : MAX(layout.tabs_height + 6, layout.status_height + 10);

    return layout;
}

static GtkSizeRequestMode navigation_request_mode(GtkWidget *widget)
{
    (void)widget;
    return GTK_SIZE_REQUEST_HEIGHT_FOR_WIDTH;
}

static void navigation_measure(GtkWidget *widget,
                               GtkOrientation orientation,
                               int for_size,
                               int *minimum,
                               int *natural,
                               int *minimum_baseline,
                               int *natural_baseline)
{
    TdcNavigation *nav = (TdcNavigation *)widget;
    NavLayout layout = navigation_layout(nav, for_size);

    if (orientation == GTK_ORIENTATION_HORIZONTAL) {
        *minimum = MAX(layout.tabs_width, layout.two_width);
        *natural = layout.tabs_width + 12 + layout.one_width;
    } else {
        *minimum = layout.height;
        *natural = layout.height;
    }

    if (minimum_baseline != NULL) {
        *minimum_baseline = -1;
    }

    if (natural_baseline != NULL) {
        *natural_baseline = -1;
    }
}

static void allocate_child(GtkWidget *child,
                           int x,
                           int y,
                           int width,
                           int height)
{
    GtkAllocation allocation = {
        .x = x,
        .y = y,
        .width = MAX(width, 1),
        .height = MAX(height, 1)
    };

    gtk_widget_size_allocate(child, &allocation, -1);
}

static gboolean apply_pending_compact(gpointer user_data)
{
    TdcUiApp *app = user_data;

    if (app != NULL && app->shell != NULL) {
        app->shell->compact_source = 0u;
        if (!app->closing) {
            tdc_ui_set_compact_layout(app, app->shell->pending_compact);
        }
    }
    return G_SOURCE_REMOVE;
}

static void navigation_allocate(GtkWidget *widget,
                                int width,
                                int height,
                                int baseline)
{
    TdcNavigation *nav = (TdcNavigation *)widget;
    NavLayout layout = navigation_layout(nav, width);
    int status_width = layout.one_line
        ? layout.one_width : layout.two_width;
    int start_x;
    int start_y;
    int tabs_y;
    int x;

    (void)baseline;

    if (nav->app != NULL && nav->app->shell != NULL && !nav->app->closing) {
        bool want_compact = width > 0 && width < 900;
        if (want_compact != nav->app->shell->compact_active
            && (nav->app->shell->compact_source == 0u
                || nav->app->shell->pending_compact != want_compact)) {
            nav->app->shell->pending_compact = want_compact;
            if (nav->app->shell->compact_source == 0u) {
                nav->app->shell->compact_source =
                    g_idle_add(apply_pending_compact, nav->app);
            }
        }
    }

    if (layout.below) {
        tabs_y = 4;
        start_x = 0;
        start_y = layout.tabs_height + 8;
    } else {
        tabs_y = MAX(0, height - layout.tabs_height);
        start_x = MAX(layout.tabs_width + 12, width - status_width);
        start_y = MAX(0, (height - layout.status_height) / 2);
    }

    allocate_child(nav->tabs, 0, tabs_y,
                   layout.tabs_width, layout.tabs_height);

    x = start_x;

    for (int i = 0; i < UI_STATUS_COUNT; ++i) {
        int row = i / 2;
        int column = i % 2;
        int y;

        if (layout.one_line) {
            y = start_y
                + (layout.status_height - layout.heights[i]) / 2;
        } else {
            x = start_x + (column == 0 ? 0 : layout.column[0] + 12);
            y = start_y + (row == 0 ? 0 : layout.row[0] + 2);
            y += (layout.row[row] - layout.heights[i]) / 2;
        }

        allocate_child(nav->status[i], x, y,
                       layout.widths[i], layout.heights[i]);

        if (layout.one_line) {
            x += layout.widths[i] + 12;
        }
    }
}

static void navigation_dispose(GObject *object)
{
    GtkWidget *widget = GTK_WIDGET(object);
    GtkWidget *child;

    while ((child = gtk_widget_get_first_child(widget)) != NULL) {
        gtk_widget_unparent(child);
    }

    G_OBJECT_CLASS(tdc_navigation_parent_class)->dispose(object);
}

static void tdc_navigation_class_init(TdcNavigationClass *klass)
{
    GtkWidgetClass *widget_class = GTK_WIDGET_CLASS(klass);

    widget_class->get_request_mode = navigation_request_mode;
    widget_class->measure = navigation_measure;
    widget_class->size_allocate = navigation_allocate;

    G_OBJECT_CLASS(klass)->dispose = navigation_dispose;

    gtk_widget_class_set_css_name(widget_class, "tdnavigation");
    gtk_widget_class_set_accessible_role(widget_class,
                                         GTK_ACCESSIBLE_ROLE_GROUP);
}

static void tdc_navigation_init(TdcNavigation *nav)
{
    gtk_widget_add_css_class(GTK_WIDGET(nav), "td-navigation");
}

static void on_status_clicked(GtkButton *button, gpointer user_data)
{
    TdcUiApp *app = user_data;
    TdcUiStatus *status =
        g_object_get_data(G_OBJECT(button), "td-status");

    if (status != NULL) {
        tdc_ui_show_diagnostics(app, status->stage);
    }
}

static GtkWidget *make_status(TdcUiApp *app,
                              TdcUiStatus *status,
                              const char *category,
                              TdcDiagnosticStage stage)
{
    GtkWidget *button = gtk_button_new();
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    GtkWidget *dot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    GtkWidget *name = gtk_label_new(category);
    GtkWidget *value = gtk_label_new("Not checked");

    status->button = button;
    status->dot = dot;
    status->category = GTK_LABEL(name);
    status->value = GTK_LABEL(value);
    status->stage = stage;

    gtk_widget_add_css_class(button, "td-status");
    gtk_widget_add_css_class(dot, "td-status-dot");
    gtk_widget_add_css_class(name, "td-status-category");
    gtk_widget_add_css_class(value, "td-status-value");

    gtk_widget_set_size_request(dot, 6, 6);
    gtk_widget_set_halign(dot, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(dot, GTK_ALIGN_CENTER);
    gtk_widget_set_can_target(dot, FALSE);

    gtk_accessible_update_state(GTK_ACCESSIBLE(dot),
                                GTK_ACCESSIBLE_STATE_HIDDEN,
                                TRUE,
                                -1);

    gtk_box_append(GTK_BOX(box), dot);
    gtk_box_append(GTK_BOX(box), name);
    gtk_box_append(GTK_BOX(box), value);

    gtk_button_set_child(GTK_BUTTON(button), box);
    gtk_widget_set_halign(button, GTK_ALIGN_START);

    g_object_set_data(G_OBJECT(button), "td-status", status);
    g_signal_connect(button, "clicked", G_CALLBACK(on_status_clicked), app);

    return button;
}

static void sync_status(TdcUiStatus *status,
                        const char *value,
                        TdcStatusTone tone)
{
    const char *category = gtk_label_get_text(status->category);
    char *phrase;
    char *tooltip;

    if (g_strcmp0(gtk_label_get_text(status->value), value) != 0) {
        gtk_label_set_text(status->value, value);
    }

    tdc_ui_set_tone(status->dot, tone);
    tdc_ui_set_tone(GTK_WIDGET(status->value), tone);

    phrase = g_strdup_printf("%s %s.",
                             g_str_equal(category, "Mic")
                                 ? "Virtual microphone"
                                 : g_str_equal(category, "Camera")
                                     ? "Virtual camera" : category,
                             value);

    tooltip = g_strdup_printf("%s View diagnostics.", phrase);

    tdc_ui_set_accessible_name(status->button, phrase);
    gtk_widget_set_tooltip_text(status->button, tooltip);

    g_free(tooltip);
    g_free(phrase);
}

static GtkWidget *build_navigation(TdcUiApp *app)
{
    TdcNavigation *nav =
        g_object_new(tdc_navigation_get_type(), NULL);
    GtkWidget *tabs = gtk_stack_switcher_new();

    nav->app = app;
    app->page_switcher = GTK_STACK_SWITCHER(tabs);

    gtk_widget_set_hexpand(GTK_WIDGET(nav), TRUE);
    gtk_widget_set_vexpand(GTK_WIDGET(nav), FALSE);

    gtk_stack_switcher_set_stack(app->page_switcher, app->page_stack);
    gtk_widget_add_css_class(tabs, "td-tabs");
    tdc_ui_set_accessible_name(tabs, "Main pages");

    nav->tabs = tabs;
    nav->status[0] = make_status(app, &app->adb_status,
                                 "ADB", TDC_STAGE_ADB);
    nav->status[1] = make_status(app, &app->capture_status,
                                 "Capture", TDC_STAGE_VIDEO_RECEIVE);
    nav->status[2] = make_status(app, &app->camera_status,
                                 "Camera", TDC_STAGE_CAMERA_OUTPUT);
    nav->status[3] = make_status(app, &app->mic_status,
                                 "Mic", TDC_STAGE_MIC_OUTPUT);

    gtk_widget_set_parent(tabs, GTK_WIDGET(nav));

    for (int i = 0; i < UI_STATUS_COUNT; ++i) {
        gtk_widget_set_parent(nav->status[i], GTK_WIDGET(nav));
    }

    return GTK_WIDGET(nav);
}

static GtkWidget *selectable_label(const char *text)
{
    GtkWidget *label = gtk_label_new(text);

    gtk_label_set_selectable(GTK_LABEL(label), TRUE);
    gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
    gtk_label_set_single_line_mode(GTK_LABEL(label), TRUE);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(label), 28);
    gtk_widget_set_hexpand(label, FALSE);
    gtk_widget_set_halign(label, GTK_ALIGN_START);
    gtk_widget_set_valign(label, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(label, text);
    gtk_widget_add_css_class(label, "td-output-name");

    return label;
}

static void on_copy_output(GtkButton *button, gpointer user_data)
{
    TdcUiApp *app = user_data;
    GtkLabel *label = g_object_get_data(G_OBJECT(button), "td-copy-label");
    const char *text;

    if (app->closing || label == NULL) {
        return;
    }

    text = gtk_label_get_text(label);

    if (text == NULL || text[0] == '\0') {
        return;
    }

    gdk_clipboard_set_text(
        gtk_widget_get_clipboard(GTK_WIDGET(button)), text);

    tdc_ui_notice(app, "Output name copied.", TDC_TONE_SUCCESS);
}

static GtkWidget *copy_button(TdcUiApp *app,
                              GtkLabel *label,
                              const char *accessible_name)
{
    GtkWidget *button = gtk_button_new_with_label("Copy");

    gtk_widget_add_css_class(button, "td-copy");
    tdc_ui_set_accessible_name(button, accessible_name);
    gtk_widget_set_tooltip_text(button, accessible_name);

    g_object_set_data(G_OBJECT(button), "td-copy-label", label);
    g_signal_connect(button, "clicked", G_CALLBACK(on_copy_output), app);

    return button;
}

static void set_mute(TdcUiApp *app, bool muted)
{
    TdcPresentation pres;
    TdcCommand cmd = { .kind = TDC_CMD_PATCH_SETTING };

    if (app->syncing || app->closing) {
        return;
    }

    pres = tdc_controller_presentation(app->controller);

    if (!pres.can_mute) {
        tdc_ui_refresh_all(app);
        return;
    }

    cmd.data.patch.setting = TDC_SETTING_MUTE_OUTPUT;
    cmd.data.patch.value.bool_value = muted;

    (void)tdc_ui_dispatch(app, &cmd);
}

static void on_mute_toggled(GtkCheckButton *button, gpointer user_data)
{
    TdcUiApp *app = user_data;

    if (!app->syncing && !app->closing) {
        set_mute(app, gtk_check_button_get_active(button));
    }
}

static void on_test_input(GtkButton *button, gpointer user_data)
{
    TdcUiApp *app = user_data;
    TdcPresentation pres;
    TdcOutputKind output;

    (void)button;

    if (app->closing) {
        return;
    }

    pres = tdc_controller_presentation(app->controller);

    if (!pres.can_test_camera && !pres.can_test_microphone
        && app->receiver_dialog == NULL) {
        return;
    }

    output = pres.can_test_camera
        ? TDC_OUTPUT_CAMERA
        : TDC_OUTPUT_MICROPHONE;

    tdc_ui_receiver_dialog_present(app, output);

    if (app->receiver_dialog != NULL) {
        tdc_ui_theme_style_window(app, app->receiver_dialog);
    }
}

static GtkWidget *build_outputs(TdcUiApp *app)
{
    TdcUiShell *shell = app->shell;
    GtkWidget *strip = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    GtkWidget *heading = gtk_label_new("Outputs");
    GtkWidget *grid = gtk_grid_new();
    GtkWidget *spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget *test_group = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    GtkWidget *camera;
    GtkWidget *mic;
    GtkWidget *camera_copy;
    GtkWidget *mic_copy;
    GtkWidget *mute = gtk_check_button_new_with_label("Mute");
    GtkWidget *test = gtk_button_new_with_label("Test input");
    GtkWidget *test_result = gtk_label_new("Not checked");
    GtkWidget *v4l2_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    GtkWidget *v4l2_dot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    GtkWidget *v4l2_caption = gtk_label_new("V4L2");
    GtkWidget *v4l2_status = gtk_label_new("Off");

    shell->output_grid = grid;
    shell->camera_name = GTK_LABEL(selectable_label("TuxDroid Camera"));
    shell->mic_name = GTK_LABEL(selectable_label("TuxDroid Microphone"));
    shell->v4l2_name = GTK_LABEL(selectable_label(""));
    shell->v4l2_box = v4l2_box;
    shell->v4l2_dot = v4l2_dot;
    shell->v4l2_caption = v4l2_caption;
    shell->v4l2_status = GTK_LABEL(v4l2_status);
    shell->test_result = GTK_LABEL(test_result);

    app->mute_toggle = GTK_CHECK_BUTTON(mute);
    app->test_input_button = GTK_BUTTON(test);

    gtk_widget_add_css_class(strip, "td-output-strip");
    gtk_widget_add_css_class(heading, "td-section-title");
    gtk_widget_add_css_class(test_result, "td-secondary");
    gtk_widget_add_css_class(v4l2_dot, "td-status-dot");
    gtk_widget_add_css_class(v4l2_caption, "td-status-category");
    gtk_widget_add_css_class(v4l2_status, "td-status-value");

    gtk_widget_set_hexpand(strip, TRUE);
    gtk_widget_set_vexpand(strip, FALSE);
    gtk_widget_set_valign(heading, GTK_ALIGN_CENTER);
    gtk_widget_set_hexpand(grid, FALSE);
    gtk_widget_set_vexpand(grid, FALSE);
    gtk_widget_set_valign(grid, GTK_ALIGN_CENTER);
    gtk_widget_set_hexpand(spacer, TRUE);

    gtk_grid_set_column_spacing(GTK_GRID(grid), 10);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 2);

    camera = make_status(app, &app->output_camera_status,
                         "Camera", TDC_STAGE_CAMERA_OUTPUT);
    mic = make_status(app, &app->output_mic_status,
                      "Mic", TDC_STAGE_MIC_OUTPUT);

    camera_copy = copy_button(app, shell->camera_name,
                              "Copy virtual camera name");
    mic_copy = copy_button(app, shell->mic_name,
                           "Copy virtual microphone name");

    shell->v4l2_copy = copy_button(app, shell->v4l2_name,
                                   "Copy V4L2 device path");

    gtk_widget_set_valign(camera, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(mic, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(camera_copy, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(mic_copy, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(shell->v4l2_copy, GTK_ALIGN_CENTER);

    gtk_grid_attach(GTK_GRID(grid), camera, 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), GTK_WIDGET(shell->camera_name),
                    1, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), camera_copy, 2, 0, 1, 1);

    gtk_grid_attach(GTK_GRID(grid), mic, 0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), GTK_WIDGET(shell->mic_name),
                    1, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), mic_copy, 2, 1, 1, 1);

    gtk_widget_set_size_request(v4l2_dot, 6, 6);
    gtk_widget_set_halign(v4l2_dot, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(v4l2_dot, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(v4l2_box, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_start(v4l2_box, 12);
    gtk_box_append(GTK_BOX(v4l2_box), v4l2_dot);
    gtk_box_append(GTK_BOX(v4l2_box), v4l2_caption);
    gtk_box_append(GTK_BOX(v4l2_box), v4l2_status);

    gtk_grid_attach(GTK_GRID(grid), v4l2_box, 3, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), GTK_WIDGET(shell->v4l2_name),
                    4, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), shell->v4l2_copy, 5, 0, 1, 1);

    gtk_widget_set_visible(v4l2_box, FALSE);
    gtk_widget_set_visible(GTK_WIDGET(shell->v4l2_name), FALSE);
    gtk_widget_set_visible(shell->v4l2_copy, FALSE);

    gtk_label_set_xalign(GTK_LABEL(test_result), 0.5f);
    gtk_label_set_single_line_mode(GTK_LABEL(test_result), TRUE);
    gtk_label_set_ellipsize(GTK_LABEL(test_result), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(test_result), 22);

    tdc_ui_set_accessible_name(mute, "Mute virtual microphone output");
    tdc_ui_set_accessible_name(test, "Test virtual inputs");

    gtk_widget_set_tooltip_text(mute,
        "Mute the virtual microphone while phone audio capture continues.");

    gtk_widget_set_tooltip_text(test,
        "Open an independent local receiver for these virtual outputs.");

    gtk_widget_set_valign(mute, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(actions, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(test_group, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(test, "td-compact");

    gtk_box_append(GTK_BOX(test_group), test);
    gtk_box_append(GTK_BOX(test_group), test_result);
    gtk_box_append(GTK_BOX(actions), mute);
    gtk_box_append(GTK_BOX(actions), test_group);

    gtk_box_append(GTK_BOX(strip), heading);
    gtk_box_append(GTK_BOX(strip), grid);
    gtk_box_append(GTK_BOX(strip), spacer);
    gtk_box_append(GTK_BOX(strip), actions);

    g_signal_connect(mute, "toggled", G_CALLBACK(on_mute_toggled), app);
    g_signal_connect(test, "clicked", G_CALLBACK(on_test_input), app);

    return strip;
}

static const char *test_label(TdcReceiverTestState state)
{
    switch (state) {
    case TDC_TEST_RUNNING:
        return "Testing locally…";
    case TDC_TEST_PASSED:
        return "Verified locally";
    case TDC_TEST_FAILED:
        return "Local test failed";
    case TDC_TEST_INCONCLUSIVE:
        return "Inconclusive";
    case TDC_TEST_CANCELED:
        return "Test canceled";
    case TDC_TEST_NOT_REQUESTED:
    default:
        return "Not checked";
    }
}

static const char *v4l2_label(TdcV4l2State state)
{
    switch (state) {
    case TDC_V4L2_OPENING:
        return "Opening";
    case TDC_V4L2_READY:
        return "Available";
    case TDC_V4L2_STREAMING:
        return "Streaming";
    case TDC_V4L2_BUSY:
        return "Busy";
    case TDC_V4L2_UNAVAILABLE:
        return "Unavailable";
    case TDC_V4L2_FAILED:
        return "Failed";
    case TDC_V4L2_DISABLED:
    default:
        return "Off";
    }
}

static void sync_outputs(TdcUiApp *app,
                         const TdcStateSnapshot *snap,
                         const TdcPresentation *pres)
{
    TdcUiShell *shell = app->shell;
    bool compatibility = snap->config.outputs.v4l2_enabled;
    const char *device = snap->config.outputs.v4l2_device;
    TdcStatusTone test_tone = TDC_TONE_NEUTRAL;
    TdcStatusTone v4l2_tone = TDC_TONE_NEUTRAL;

    if (snap->has_active_plan) {
        compatibility = snap->active_plan.start_options.v4l2_enabled;
        device = snap->active_plan.start_options.v4l2_device;
    }

    sync_status(&app->output_camera_status,
                tdc_ui_camera_label(pres->camera), pres->camera_tone);
    sync_status(&app->output_mic_status,
                tdc_ui_mic_label(pres->mic), pres->mic_tone);

    gtk_check_button_set_active(app->mute_toggle, snap->publication.muted);
    gtk_widget_set_sensitive(GTK_WIDGET(app->mute_toggle),
                             pres->can_mute && !snap->shutting_down);

    gtk_widget_set_sensitive(GTK_WIDGET(app->test_input_button),
                             !snap->shutting_down
                             && (pres->can_test_camera
                                 || pres->can_test_microphone
                                 || app->receiver_dialog != NULL));

    switch (snap->receiver_test) {
    case TDC_TEST_RUNNING:
        test_tone = TDC_TONE_INFO;
        break;
    case TDC_TEST_PASSED:
        test_tone = TDC_TONE_SUCCESS;
        break;
    case TDC_TEST_FAILED:
        test_tone = TDC_TONE_ERROR;
        break;
    case TDC_TEST_INCONCLUSIVE:
        test_tone = TDC_TONE_WARNING;
        break;
    case TDC_TEST_CANCELED:
    case TDC_TEST_NOT_REQUESTED:
    default:
        break;
    }

    gtk_label_set_text(shell->test_result,
                       test_label(snap->receiver_test));
    tdc_ui_set_tone(GTK_WIDGET(shell->test_result), test_tone);

    gtk_widget_set_visible(shell->v4l2_box, compatibility);
    gtk_widget_set_visible(GTK_WIDGET(shell->v4l2_name), compatibility);
    gtk_widget_set_visible(shell->v4l2_copy, compatibility);

    if (compatibility) {
        if (g_strcmp0(gtk_label_get_text(shell->v4l2_name), device) != 0) {
            gtk_label_set_text(shell->v4l2_name, device);
            gtk_widget_set_tooltip_text(GTK_WIDGET(shell->v4l2_name), device);
        }

        gtk_widget_set_sensitive(shell->v4l2_copy, device[0] != '\0');

        switch (snap->v4l2.state) {
        case TDC_V4L2_READY:
        case TDC_V4L2_STREAMING:
            v4l2_tone = TDC_TONE_SUCCESS;
            break;
        case TDC_V4L2_OPENING:
            v4l2_tone = TDC_TONE_INFO;
            break;
        case TDC_V4L2_BUSY:
        case TDC_V4L2_UNAVAILABLE:
            v4l2_tone = TDC_TONE_WARNING;
            break;
        case TDC_V4L2_FAILED:
            v4l2_tone = TDC_TONE_ERROR;
            break;
        case TDC_V4L2_DISABLED:
        default:
            break;
        }

        gtk_label_set_text(shell->v4l2_status,
                           v4l2_label(snap->v4l2.state));
        tdc_ui_set_tone(shell->v4l2_dot, v4l2_tone);
        tdc_ui_set_tone(GTK_WIDGET(shell->v4l2_status), v4l2_tone);
    }
}

static gboolean expire_notice(gpointer user_data)
{
    TdcUiApp *app = user_data;
    TdcUiShell *shell = app->shell;

    shell->notice_source = 0u;
    g_clear_pointer(&shell->notice, g_free);

    if (!app->closing) {
        tdc_ui_refresh_all(app);
    }

    return G_SOURCE_REMOVE;
}

static void store_notice(TdcUiApp *app,
                         const char *message,
                         TdcStatusTone tone)
{
    TdcUiShell *shell = app->shell;

    if (shell->notice_source != 0u) {
        g_source_remove(shell->notice_source);
        shell->notice_source = 0u;
    }

    g_free(shell->notice);
    shell->notice = g_strdup(message);
    shell->notice_tone = tone;

    if (message != NULL && tone == TDC_TONE_SUCCESS) {
        shell->notice_source = g_timeout_add(4000, expire_notice, app);
    }
}

void tdc_ui_notice(TdcUiApp *app, const char *message, TdcStatusTone tone)
{
    if (app == NULL || app->shell == NULL || app->closing) {
        return;
    }

    store_notice(app, message, tone);
    tdc_ui_refresh_all(app);
}

static const char *primary_caption(const TdcStateSnapshot *snap,
                                   const TdcPresentation *pres)
{
    if (snap->shutting_down) {
        return "Closing…";
    }

    if (snap->session == TDC_SESSION_STOPPING) {
        return "Stopping…";
    }

    switch (pres->primary_action) {
    case TDC_PRIMARY_STOP_CAPTURE:
        return "Stop Capture";
    case TDC_PRIMARY_CANCEL:
        switch (snap->session) {
        case TDC_SESSION_PROBING:
            return "Cancel probe";
        case TDC_SESSION_STARTING:
            return "Cancel start";
        case TDC_SESSION_RECONNECTING:
            return "Cancel reconnect";
        default:
            return "Cancel";
        }
    case TDC_PRIMARY_RETRY:
        return "Retry";
    case TDC_PRIMARY_SELECT_DEVICE:
        return "Select device";
    case TDC_PRIMARY_NONE:
    case TDC_PRIMARY_START_CAPTURE:
    default:
        return "Start Capture";
    }
}

static bool cancellation_token(const TdcStateSnapshot *snap,
                               const TdcPresentation *pres,
                               TdcOperationToken *token)
{
    TdcOperationKind kind = TDC_OP_NONE;

    if (pres->operation.visible && pres->operation.cancelable
        && pres->operation.token.kind != TDC_OP_NONE) {
        *token = pres->operation.token;
        return true;
    }

    if (snap->foreground_operation.visible
        && snap->foreground_operation.cancelable
        && snap->foreground_operation.token.kind != TDC_OP_NONE) {
        *token = snap->foreground_operation.token;
        return true;
    }

    switch (snap->session) {
    case TDC_SESSION_PROBING:
        kind = TDC_OP_PROBE;
        break;
    case TDC_SESSION_STARTING:
        kind = TDC_OP_SESSION;
        break;
    case TDC_SESSION_RECONNECTING:
        kind = TDC_OP_RECONNECT;
        break;
    default:
        break;
    }

    if (kind != TDC_OP_NONE && snap->operations[kind].active
        && snap->operations[kind].cancelable) {
        *token = snap->operations[kind].token;
        return true;
    }

    return false;
}

static void focus_device(TdcUiApp *app)
{
    tdc_ui_show_page(app, TDC_UI_PAGE_CAPTURE);

    if (app->device_chooser != NULL) {
        gtk_widget_grab_focus(app->device_chooser);

        if (GTK_IS_MENU_BUTTON(app->device_chooser)) {
            gtk_menu_button_popup(GTK_MENU_BUTTON(app->device_chooser));
        }
    }
}

static void activate_primary(TdcUiApp *app)
{
    const TdcStateSnapshot *snap;
    TdcPresentation pres;
    TdcCommand cmd = { 0 };

    if (app->closing || app->syncing || app->dispatching) {
        return;
    }

    snap = tdc_controller_snapshot(app->controller);
    pres = tdc_controller_presentation(app->controller);

    if (snap->shutting_down || !pres.primary_enabled) {
        return;
    }

    switch (pres.primary_action) {
    case TDC_PRIMARY_START_CAPTURE:
        if (!pres.can_start) {
            return;
        }
        cmd.kind = TDC_CMD_START_CAPTURE;
        break;

    case TDC_PRIMARY_STOP_CAPTURE:
        cmd.kind = TDC_CMD_STOP_CAPTURE;
        break;

    case TDC_PRIMARY_CANCEL:
        if (!cancellation_token(snap, &pres, &cmd.data.cancel)) {
            return;
        }
        cmd.kind = TDC_CMD_CANCEL_OPERATION;
        break;

    case TDC_PRIMARY_RETRY:
        if (pres.can_start) {
            cmd.kind = TDC_CMD_START_CAPTURE;
        } else if (snap->has_selection
                   && (snap->session_error == TDC_ERR_PROBE_FAILED
                       || !snap->has_capabilities)) {
            cmd.kind = TDC_CMD_PROBE_DEVICE;
            cmd.data.probe = snap->selected;
        } else if (snap->adb.state != TDC_ADB_GUARD_COMPATIBLE) {
            cmd.kind = TDC_CMD_CHECK_ADB;
        } else {
            tdc_ui_show_diagnostics(app, TDC_STAGE_VIDEO_RECEIVE);
            return;
        }
        break;

    case TDC_PRIMARY_SELECT_DEVICE:
        focus_device(app);
        return;

    case TDC_PRIMARY_NONE:
    default:
        return;
    }

    (void)tdc_ui_dispatch(app, &cmd);
}

static void on_primary_clicked(GtkButton *button, gpointer user_data)
{
    (void)button;
    activate_primary(user_data);
}

static void on_details_clicked(GtkButton *button, gpointer user_data)
{
    TdcUiApp *app = user_data;
    const TdcStateSnapshot *snap;
    TdcDiagnosticStage stage = TDC_STAGE_VIDEO_RECEIVE;

    (void)button;

    if (app->closing) {
        return;
    }

    snap = tdc_controller_snapshot(app->controller);

    if (snap->session == TDC_SESSION_FAILED) {
        stage = TDC_STAGE_VIDEO_RECEIVE;
    } else if (snap->dependencies.error != TDC_OK
               || snap->adb.error != TDC_OK) {
        stage = TDC_STAGE_ADB;
    } else if (snap->pairing.error != TDC_OK) {
        stage = TDC_STAGE_PAIRING;
    } else if (snap->config_state.save_error != TDC_OK
               || snap->config_state.report.write_protected) {
        stage = TDC_STAGE_CONFIG;
    } else if (snap->camera.error != TDC_OK) {
        stage = TDC_STAGE_CAMERA_OUTPUT;
    } else if (snap->microphone.error != TDC_OK) {
        stage = TDC_STAGE_MIC_OUTPUT;
    }

    tdc_ui_show_diagnostics(app, stage);
}

static GtkWidget *build_action_band(TdcUiApp *app)
{
    GtkWidget *band = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    GtkWidget *message = gtk_label_new("Ready to start.");
    GtkWidget *details = gtk_button_new_with_label("Details");
    GtkWidget *primary = gtk_button_new_with_label("Start Capture");

    app->operation_label = GTK_LABEL(message);
    app->details_button = GTK_BUTTON(details);
    app->primary_button = GTK_BUTTON(primary);

    gtk_widget_add_css_class(band, "td-action-band");
    gtk_widget_add_css_class(message, "td-operation-message");
    gtk_widget_add_css_class(primary, "td-primary-action");

    gtk_widget_set_hexpand(band, TRUE);
    gtk_widget_set_vexpand(band, FALSE);

    gtk_label_set_xalign(GTK_LABEL(message), 0.0f);
    gtk_label_set_wrap(GTK_LABEL(message), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(message), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_ellipsize(GTK_LABEL(message), PANGO_ELLIPSIZE_END);
    gtk_label_set_lines(GTK_LABEL(message), 2);
    gtk_label_set_max_width_chars(GTK_LABEL(message), 88);

    gtk_widget_set_hexpand(message, TRUE);
    gtk_widget_set_valign(message, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(primary, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(details, GTK_ALIGN_CENTER);
    gtk_widget_set_visible(details, FALSE);

    tdc_ui_set_accessible_name(details, "View operation details");
    tdc_ui_set_accessible_name(primary, "Start Capture");

    gtk_box_append(GTK_BOX(band), message);
    gtk_box_append(GTK_BOX(band), details);
    gtk_box_append(GTK_BOX(band), primary);

    g_signal_connect(primary, "clicked",
                     G_CALLBACK(on_primary_clicked), app);
    g_signal_connect(details, "clicked",
                     G_CALLBACK(on_details_clicked), app);

    return band;
}

static const char *operation_message(TdcUiApp *app,
                                     const TdcStateSnapshot *snap,
                                     const TdcPresentation *pres,
                                     TdcStatusTone *tone,
                                     bool *details)
{
    TdcUiShell *shell = app->shell;

    *tone = TDC_TONE_NEUTRAL;
    *details = false;

    if (snap->shutting_down) {
        *tone = TDC_TONE_INFO;
        return "Closing TuxDroid Capture…";
    }

    if (snap->session == TDC_SESSION_FAILED) {
        *tone = TDC_TONE_ERROR;
        *details = true;
        return snap->session_error != TDC_OK
            ? tdc_ui_error_label(snap->session_error)
            : "Capture failed.";
    }

    if (snap->session == TDC_SESSION_STOPPING) {
        *tone = TDC_TONE_INFO;
        return "Stopping capture and releasing the source…";
    }

    if (snap->publication.muted && snap->publication.session_live) {
        *tone = TDC_TONE_WARNING;
        return "Mixer output is muted.";
    }

    if (pres->profile_invalid) {
        *tone = TDC_TONE_WARNING;
        *details = true;

        return snap->profiles.validation_issue.error != TDC_OK
            ? tdc_ui_error_label(snap->profiles.validation_issue.error)
            : "Review the highlighted capture settings.";
    }

    if (snap->dependencies.applying) {
        *tone = TDC_TONE_INFO;
        return "Checking the selected dependencies…";
    }

    if (snap->dependencies.error != TDC_OK) {
        *tone = TDC_TONE_ERROR;
        *details = true;
        return tdc_ui_error_label(snap->dependencies.error);
    }

    if (pres->operation.visible && pres->operation.error != TDC_OK
        && pres->operation.error != TDC_ERR_CANCELED) {
        *tone = TDC_TONE_ERROR;
        *details = true;
        return tdc_ui_error_label(pres->operation.error);
    }

    if (pres->adb == TDC_ADB_STATUS_UNAUTHORIZED) {
        *tone = TDC_TONE_WARNING;
        return "Authorize this computer on the phone.";
    }

    if (pres->adb == TDC_ADB_STATUS_NO_PERMISSIONS
        || pres->adb == TDC_ADB_STATUS_CONFLICT
        || pres->adb == TDC_ADB_STATUS_FAILED
        || pres->adb == TDC_ADB_STATUS_UNAVAILABLE) {
        *tone = pres->adb_tone;
        *details = true;

        return snap->adb.error != TDC_OK
            ? tdc_ui_error_label(snap->adb.error)
            : "Check the ADB installation and connection.";
    }

    if (pres->config_write_protected) {
        *tone = TDC_TONE_WARNING;
        *details = true;
        return "The configuration is protected. Changes cannot be saved.";
    }

    if (snap->config_state.save_error != TDC_OK) {
        *tone = TDC_TONE_ERROR;
        *details = true;
        return tdc_ui_error_label(snap->config_state.save_error);
    }

    if (snap->session == TDC_SESSION_RECONFIGURING
        || pres->restart_pending) {
        *tone = TDC_TONE_INFO;
        return "Applying source changes…";
    }

    if (snap->session == TDC_SESSION_RECONNECTING) {
        *tone = TDC_TONE_WARNING;
        return "Reconnecting to the selected device…";
    }

    if (snap->session == TDC_SESSION_STARTING
        || snap->session == TDC_SESSION_WAITING) {
        *tone = TDC_TONE_INFO;
        return "Waiting for the first source frame…";
    }

    if (snap->session == TDC_SESSION_PROBING) {
        *tone = TDC_TONE_INFO;
        return "Checking the selected source…";
    }

    switch (snap->pairing.stage) {
    case TDC_PAIR_WAITING_FOR_SERVICE:
        *tone = TDC_TONE_INFO;
        return "Waiting for the phone to scan the QR code…";
    case TDC_PAIR_PAIRING:
        *tone = TDC_TONE_INFO;
        return "Pairing with the phone…";
    case TDC_PAIR_CHECKING_AUTO_CONNECT:
    case TDC_PAIR_CONNECTING:
        *tone = TDC_TONE_INFO;
        return "Connecting to the paired phone…";
    case TDC_PAIR_CHOOSING_ENDPOINT:
        *tone = TDC_TONE_WARNING;
        return "Choose the wireless connection endpoint.";
    case TDC_PAIR_WAITING_FOR_AUTHORIZATION:
        *tone = TDC_TONE_INFO;
        return "Waiting for device authorization…";
    case TDC_PAIR_FAILED:
        *tone = TDC_TONE_ERROR;
        *details = true;
        return snap->pairing.error != TDC_OK
            ? tdc_ui_error_label(snap->pairing.error)
            : "Wireless pairing failed.";
    case TDC_PAIR_EXPIRED:
        *tone = TDC_TONE_WARNING;
        return "The pairing request expired. Generate a new request.";
    default:
        break;
    }

    if (shell->notice != NULL) {
        *tone = shell->notice_tone;
        *details = *tone == TDC_TONE_ERROR;
        return shell->notice;
    }

    if (pres->adb == TDC_ADB_STATUS_CHECKING) {
        *tone = TDC_TONE_INFO;
        return "Checking ADB…";
    }

    if (snap->session == TDC_SESSION_LIVE) {
        if (pres->camera == TDC_CAMERA_STATUS_FAILED) {
            *tone = TDC_TONE_ERROR;
            *details = true;
            return "Capture is live, but the camera output failed.";
        }

        if (pres->mic == TDC_MIC_STATUS_FAILED) {
            *tone = TDC_TONE_ERROR;
            *details = true;
            return "The requested microphone output failed.";
        }

        if (pres->next_start_changes) {
            return "Capture is live. Output changes apply at the next start.";
        }

        return "Capture is live.";
    }

    if (!pres->can_start && pres->primary_reason != TDC_OK) {
        *tone = TDC_TONE_WARNING;
        *details = pres->primary_reason != TDC_ERR_DEVICE_NOT_SELECTED;
        return tdc_ui_error_label(pres->primary_reason);
    }

    if (!snap->has_selection) {
        return "Choose a device to start capture.";
    }

    return "Ready to start.";
}

static void sync_action_band(TdcUiApp *app,
                             const TdcStateSnapshot *snap,
                             const TdcPresentation *pres)
{
    TdcStatusTone tone;
    bool details;
    const char *message = operation_message(app, snap, pres,
                                            &tone, &details);
    const char *caption = primary_caption(snap, pres);
    bool enabled = pres->primary_enabled && !snap->shutting_down
        && pres->primary_action != TDC_PRIMARY_NONE
        && snap->session != TDC_SESSION_STOPPING;

    if (g_strcmp0(gtk_label_get_text(app->operation_label), message) != 0) {
        gtk_label_set_text(app->operation_label, message);
        gtk_widget_set_tooltip_text(GTK_WIDGET(app->operation_label), message);
    }

    tdc_ui_set_tone(GTK_WIDGET(app->operation_label), tone);
    gtk_widget_set_visible(GTK_WIDGET(app->details_button), details);

    if (g_strcmp0(gtk_button_get_label(app->primary_button), caption) != 0) {
        gtk_button_set_label(app->primary_button, caption);
        tdc_ui_set_accessible_name(GTK_WIDGET(app->primary_button),
                                   caption);
    }

    gtk_widget_set_sensitive(GTK_WIDGET(app->primary_button), enabled);

    gtk_widget_set_tooltip_text(
        GTK_WIDGET(app->primary_button),
        !enabled && pres->primary_reason != TDC_OK
            ? tdc_ui_error_label(pres->primary_reason)
            : caption);
}

static void announce_changes(TdcUiApp *app,
                             const TdcStateSnapshot *snap,
                             const TdcPresentation *pres)
{
    TdcUiShell *shell = app->shell;
    const char *announcement = NULL;
    GtkAccessibleAnnouncementPriority priority =
        GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_MEDIUM;

    if (shell->initialized) {
        if (shell->last_capture != pres->capture) {
            switch (pres->capture) {
            case TDC_CAPTURE_STATUS_LIVE:
                announcement = "Capture started.";
                break;
            case TDC_CAPTURE_STATUS_STOPPED:
                announcement = "Capture stopped.";
                break;
            case TDC_CAPTURE_STATUS_RECONNECTING:
                announcement = "Reconnecting to the device.";
                break;
            case TDC_CAPTURE_STATUS_FAILED:
                announcement = "Capture failed.";
                priority = GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_HIGH;
                break;
            default:
                break;
            }
        }

        if (announcement == NULL && shell->last_mic != pres->mic) {
            if (pres->mic == TDC_MIC_STATUS_MUTED) {
                announcement = "Virtual microphone muted.";
            } else if (shell->last_mic == TDC_MIC_STATUS_MUTED
                       && pres->mic == TDC_MIC_STATUS_LIVE) {
                announcement = "Virtual microphone unmuted.";
            }
        }

        if (announcement == NULL
            && shell->last_pairing != snap->pairing.stage
            && snap->pairing.stage == TDC_PAIR_COMPLETED) {
            announcement = "Wireless pairing completed.";
            store_notice(app, announcement, TDC_TONE_SUCCESS);
        }

        if (announcement == NULL && shell->saving_config
            && !snap->config_state.save_in_progress
            && snap->config_state.save_error == TDC_OK) {
            announcement = "Settings saved.";
            store_notice(app, announcement, TDC_TONE_SUCCESS);
        }

        if (announcement == NULL && shell->last_adb != pres->adb) {
            if (pres->adb == TDC_ADB_STATUS_CONNECTED) {
                announcement = "Device connected and authorized.";
            } else if (pres->adb == TDC_ADB_STATUS_OFFLINE) {
                announcement = "Device connection lost.";
            }
        }
    }

    shell->last_capture = pres->capture;
    shell->last_adb = pres->adb;
    shell->last_mic = pres->mic;
    shell->last_pairing = snap->pairing.stage;
    shell->saving_config = snap->config_state.save_in_progress;
    shell->initialized = true;

    if (announcement != NULL) {
        gtk_accessible_announce(GTK_ACCESSIBLE(app->root),
                                announcement, priority);
    }
}

void tdc_ui_save_settings(TdcUiApp *app)
{
    TdcCommand cmd = { .kind = TDC_CMD_SAVE_CONFIG };

    (void)tdc_ui_dispatch(app, &cmd);
}

const char *tdc_ui_save_status(const TdcStateSnapshot *snap,
                               const TdcPresentation *pres,
                               TdcStatusTone *tone)
{
    const TdcConfigState *config = &snap->config_state;

    if (pres->config_write_protected) {
        *tone = TDC_TONE_WARNING;
        return "Configuration is write-protected.";
    }
    if (config->save_in_progress) {
        *tone = TDC_TONE_INFO;
        return "Saving settings…";
    }
    if (config->save_error != TDC_OK) {
        *tone = TDC_TONE_ERROR;
        return tdc_ui_error_label(config->save_error);
    }
    *tone = TDC_TONE_NEUTRAL;
    return config->dirty ? "Unsaved changes" : "";
}

static gboolean close_saved_window(gpointer user_data)
{
    TdcUiApp *app = user_data;

    app->shell->close_source = 0u;
    /* Anything edited while the save was running prompts again. */
    gtk_window_close(GTK_WINDOW(app->window));
    return G_SOURCE_REMOVE;
}

/* Finish a close that is waiting for the asynchronous configuration save. */
static void continue_close(TdcUiApp *app, const TdcStateSnapshot *snap)
{
    TdcUiShell *shell = app->shell;

    if (!shell->close_after_save || snap->config_state.save_in_progress) {
        return;
    }
    shell->close_after_save = false;
    /* A failed save keeps the window open, with the reason in the action band. */
    if (snap->config_state.save_error == TDC_OK && shell->close_source == 0u) {
        shell->close_source = g_idle_add(close_saved_window, app);
    }
}

void tdc_ui_refresh_all(TdcUiApp *app)
{
    TdcUiShell *shell;

    if (app == NULL || app->shell == NULL || app->closing) {
        return;
    }

    shell = app->shell;

    if (shell->refreshing || app->dispatching) {
        shell->refresh_again = true;
        return;
    }

    shell->refreshing = true;

    do {
        const TdcStateSnapshot *snap;
        TdcPresentation pres;

        shell->refresh_again = false;

        snap = tdc_controller_snapshot(app->controller);
        pres = tdc_controller_presentation(app->controller);

        if (snap == NULL) {
            break;
        }

        app->syncing = true;

        if (snap->publication.session_live && pres.mic != TDC_MIC_STATUS_FAILED) {
            if (snap->publication.muted) {
                pres.mic = TDC_MIC_STATUS_MUTED;
                pres.mic_tone = TDC_TONE_WARNING;
            } else if (snap->microphone.activity == TDC_PW_ACTIVITY_STREAMING) {
                pres.mic = app->mix_flowing ? TDC_MIC_STATUS_LIVE : TDC_MIC_STATUS_SILENCE;
                pres.mic_tone = app->mix_flowing ? TDC_TONE_SUCCESS : TDC_TONE_NEUTRAL;
            }
        }
        tdc_ui_theme_set_scheme(app, snap->config.appearance.color_scheme);

        sync_status(&app->adb_status,
                    tdc_ui_adb_label(pres.adb), pres.adb_tone);
        sync_status(&app->capture_status,
                    tdc_ui_capture_label(pres.capture), pres.capture_tone);
        sync_status(&app->camera_status,
                    tdc_ui_camera_label(pres.camera), pres.camera_tone);
        sync_status(&app->mic_status,
                    tdc_ui_mic_label(pres.mic), pres.mic_tone);

        announce_changes(app, snap, &pres);
        sync_outputs(app, snap, &pres);
        sync_action_band(app, snap, &pres);

        tdc_ui_device_chooser_sync(app, snap, &pres);
        tdc_ui_capture_page_sync(app, snap, &pres);
        tdc_ui_devices_page_sync(app, snap, &pres);
        tdc_ui_settings_page_sync(app, snap, &pres);
        tdc_ui_diagnostics_page_sync(app, snap, &pres);

        if (app->receiver_dialog != NULL) {
            tdc_ui_receiver_dialog_sync(app, snap, &pres);
        }

        tdc_ui_preview_widget_sync(app, snap, &pres);
        continue_close(app, snap);

        app->syncing = false;
    } while (shell->refresh_again && !app->closing);

    app->syncing = false;
    shell->refreshing = false;
}

TdcError tdc_ui_dispatch(TdcUiApp *app, const TdcCommand *cmd)
{
    TdcCommand stamped;
    TdcError result;

    if (app == NULL || app->controller == NULL || cmd == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    if (app->closing || app->dispatching || app->syncing) {
        return TDC_ERR_INVALID_STATE;
    }

    stamped = *cmd;
    if (stamped.issued_at_us == 0u) {
        stamped.issued_at_us = (uint64_t)g_get_monotonic_time();
    }

    app->dispatching = true;
    result = tdc_controller_dispatch(app->controller, &stamped);
    app->dispatching = false;

    if (stamped.kind == TDC_CMD_PAIR_AND_CONNECT) {
        stamped.data.pair.secret = NULL;
    }

    if (app->shell != NULL) {
        if (result != TDC_OK
            && result != TDC_ERR_CANCELED
            && result != TDC_ERR_STALE) {
            store_notice(app, tdc_ui_error_label(result), TDC_TONE_ERROR);
        } else if (result == TDC_OK
                   && cmd->kind != TDC_CMD_SET_PREVIEW_VISIBILITY
                   && app->shell->notice_tone == TDC_TONE_ERROR) {
            store_notice(app, NULL, TDC_TONE_NEUTRAL);
        }
    }

    tdc_ui_refresh_all(app);
    return result;
}

static gboolean process_notifications(gpointer user_data)
{
    TdcUiApp *app = user_data;
    TdcUiShell *shell = app->shell;
    GSource *source;
    bool state;
    bool preview;
    bool stopped;

    g_mutex_lock(&shell->notification_lock);

    source = shell->notification_source;
    shell->notification_source = NULL;

    state = shell->state_pending;
    preview = shell->preview_pending;
    stopped = shell->notifications_stopped;

    shell->state_pending = false;
    shell->preview_pending = false;

    g_mutex_unlock(&shell->notification_lock);

    if (source != NULL) {
        g_source_unref(source);
    }

    if (!stopped && !app->closing) {
        if (preview) {
            tdc_ui_preview_widget_notify_ready(app);
        }

        if (state) {
            tdc_ui_refresh_all(app);
        }
    }

    return G_SOURCE_REMOVE;
}

static void queue_notification(TdcUiApp *app, bool state, bool preview)
{
    TdcUiShell *shell;

    if (app == NULL || app->shell == NULL) {
        return;
    }

    shell = app->shell;

    g_mutex_lock(&shell->notification_lock);

    if (!shell->notifications_stopped) {
        shell->state_pending |= state;
        shell->preview_pending |= preview;

        if (shell->notification_source == NULL) {
            GSource *source = g_idle_source_new();

            g_source_set_priority(source,
                                  preview ? G_PRIORITY_HIGH_IDLE
                                          : G_PRIORITY_DEFAULT_IDLE);
            g_source_set_callback(source, process_notifications,
                                  app, NULL);

            shell->notification_source = source;
            g_source_attach(source, shell->context);
        } else if (preview) {
            g_source_set_priority(shell->notification_source,
                                  G_PRIORITY_HIGH_IDLE);
        }
    }

    g_mutex_unlock(&shell->notification_lock);
}

void tdc_ui_app_notify_state_changed(TdcUiApp *app)
{
    queue_notification(app, true, false);
}

void tdc_ui_app_notify_preview_ready(TdcUiApp *app)
{
    queue_notification(app, false, true);
}

static void stop_notifications(TdcUiShell *shell)
{
    g_mutex_lock(&shell->notification_lock);

    shell->notifications_stopped = true;
    shell->state_pending = false;
    shell->preview_pending = false;

    if (shell->notification_source != NULL) {
        g_source_destroy(shell->notification_source);
        g_source_unref(shell->notification_source);
        shell->notification_source = NULL;
    }

    g_mutex_unlock(&shell->notification_lock);
}

static TdcUiPage visible_page(TdcUiApp *app)
{
    GtkWidget *visible = gtk_stack_get_visible_child(app->page_stack);

    for (int i = 0; i < TDC_UI_PAGE_COUNT; ++i) {
        if (app->shell->pages[i] == visible) {
            return (TdcUiPage)i;
        }
    }

    return TDC_UI_PAGE_CAPTURE;
}

static bool widget_inside(GtkWidget *widget, GtkWidget *parent)
{
    return widget != NULL && parent != NULL
        && (widget == parent || gtk_widget_is_ancestor(widget, parent));
}

static void on_focus_changed(GObject *object,
                             GParamSpec *spec,
                             gpointer user_data)
{
    TdcUiApp *app = user_data;
    GtkWidget *focus;

    (void)object;
    (void)spec;

    if (app->closing || app->shell == NULL) {
        return;
    }

    focus = gtk_window_get_focus(GTK_WINDOW(app->window));

    if (focus == NULL) {
        return;
    }

    for (int i = 0; i < TDC_UI_PAGE_COUNT; ++i) {
        if (widget_inside(focus, app->shell->pages[i])) {
            g_weak_ref_set(&app->shell->page_focus[i], G_OBJECT(focus));
            break;
        }
    }
}

static void restore_page_focus(TdcUiApp *app, TdcUiPage page)
{
    TdcUiShell *shell = app->shell;
    GtkWidget *focus = g_weak_ref_get(&shell->page_focus[page]);
    bool restored = false;

    if (focus != NULL) {
        if (widget_inside(focus, shell->pages[page])
            && gtk_widget_is_visible(focus)
            && gtk_widget_is_sensitive(focus)) {
            restored = gtk_widget_grab_focus(focus);
        }

        g_object_unref(focus);
    }

    if (!restored && page == TDC_UI_PAGE_CAPTURE
        && app->device_chooser != NULL
        && gtk_widget_is_sensitive(app->device_chooser)) {
        restored = gtk_widget_grab_focus(app->device_chooser);
    }

    if (!restored) {
        gtk_widget_child_focus(shell->pages[page], GTK_DIR_TAB_FORWARD);
    }
}

static void on_page_changed(GObject *object,
                            GParamSpec *spec,
                            gpointer user_data)
{
    TdcUiApp *app = user_data;
    TdcUiPage page;

    (void)object;
    (void)spec;

    if (app->closing || app->shell == NULL) {
        return;
    }

    page = visible_page(app);
    app->shell->current_page = page;

    if (app->output_strip != NULL) {
        gtk_widget_set_visible(app->output_strip,
                               page == TDC_UI_PAGE_CAPTURE);
    }

    tdc_ui_preview_widget_update_visibility(app);
    tdc_ui_refresh_all(app);

    if (gtk_widget_get_mapped(GTK_WIDGET(app->window))) {
        restore_page_focus(app, page);
    }
}

void tdc_ui_show_page(TdcUiApp *app, TdcUiPage page)
{
    if (app == NULL || app->closing
        || (unsigned)page >= TDC_UI_PAGE_COUNT) {
        return;
    }

    if (visible_page(app) == page) {
        restore_page_focus(app, page);
        return;
    }

    gtk_stack_set_visible_child(app->page_stack, app->shell->pages[page]);
}

void tdc_ui_show_diagnostics(TdcUiApp *app, TdcDiagnosticStage stage)
{
    if (app == NULL || app->closing) {
        return;
    }

    app->diagnostic_stage = (unsigned)stage < TDC_STAGE_COUNT
        ? stage : TDC_STAGE_ADB;

    tdc_ui_show_page(app, TDC_UI_PAGE_DIAGNOSTICS);
    tdc_ui_refresh_all(app);
}

static void focus_region(TdcUiApp *app, bool backward)
{
    GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(app->window));
    GtkWidget *regions[UI_REGION_COUNT] = {
        app->navigation,
        gtk_stack_get_visible_child(app->page_stack),
        app->output_strip,
        app->action_band
    };
    int current = -1;
    int direction = backward ? -1 : 1;

    for (int i = 0; i < UI_REGION_COUNT; ++i) {
        if (widget_inside(focus, regions[i])) {
            current = i;
            break;
        }
    }

    if (current < 0) {
        current = backward ? 0 : UI_REGION_COUNT - 1;
    }

    for (int step = 1; step <= UI_REGION_COUNT; ++step) {
        int index = (current + direction * step + UI_REGION_COUNT * 2)
            % UI_REGION_COUNT;

        if (regions[index] != NULL
            && gtk_widget_get_visible(regions[index])
            && gtk_widget_child_focus(regions[index],
                                      backward ? GTK_DIR_TAB_BACKWARD
                                               : GTK_DIR_TAB_FORWARD)) {
            break;
        }
    }
}

static bool close_popover(GtkWidget *focus)
{
    GtkWidget *widget = focus;

    while (widget != NULL) {
        if (GTK_IS_POPOVER(widget)) {
            gtk_popover_popdown(GTK_POPOVER(widget));
            return true;
        }

        widget = gtk_widget_get_parent(widget);
    }

    return false;
}

static void refresh_observations(TdcUiApp *app)
{
    TdcCommand devices = { .kind = TDC_CMD_REFRESH_DEVICES };
    TdcCommand discovery = { .kind = TDC_CMD_REFRESH_DISCOVERY };

    (void)tdc_ui_dispatch(app, &devices);
    (void)tdc_ui_dispatch(app, &discovery);
}

static void show_help(TdcUiApp *app)
{
    GtkAlertDialog *dialog = gtk_alert_dialog_new("TuxDroid Capture");

    gtk_alert_dialog_set_detail(
        dialog,
        "Choose an authorized Android device and a video source, "
        "then activate Start Capture.\n\n"
        "Ctrl+1–4 or Alt+1–4 changes pages.\n"
        "Ctrl+M toggles microphone output mute.\n"
        "Ctrl+Shift+P shows or hides the preview.\n"
        "F5 refreshes device observations.\n\n"
        "In the preview, scroll to zoom and drag to pan. "
        "Use 0 to reset the view and Enter for precise zoom.\n\n"
        "Diagnostics shows source and output observations. "
        "Test input checks the local virtual outputs.");

    gtk_alert_dialog_show(dialog, GTK_WINDOW(app->window));
    g_object_unref(dialog);
}

static gboolean on_window_key(GtkEventControllerKey *controller,
                              guint keyval,
                              guint keycode,
                              GdkModifierType state,
                              gpointer user_data)
{
    TdcUiApp *app = user_data;
    GdkModifierType modifiers = state
        & (GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SHIFT_MASK
           | GDK_SUPER_MASK | GDK_META_MASK);
    guint key = gdk_keyval_to_lower(keyval);
    GtkWidget *focus;

    (void)controller;
    (void)keycode;

    if (app->closing) {
        return FALSE;
    }

    focus = gtk_window_get_focus(GTK_WINDOW(app->window));

    if (modifiers == GDK_ALT_MASK && visible_page(app)==TDC_UI_PAGE_MIXER
        && key >= GDK_KEY_1 && key <= GDK_KEY_9) return FALSE;
    if ((modifiers == GDK_CONTROL_MASK || modifiers == GDK_ALT_MASK)
        && key >= GDK_KEY_1 && key <= GDK_KEY_5) {
        static const TdcUiPage keys[]={TDC_UI_PAGE_CAPTURE,TDC_UI_PAGE_DEVICES,
            TDC_UI_PAGE_SETTINGS,TDC_UI_PAGE_DIAGNOSTICS,TDC_UI_PAGE_MIXER};
        tdc_ui_show_page(app, keys[key-GDK_KEY_1]);
        return TRUE;
    }

    if (modifiers == GDK_CONTROL_MASK) {
        switch (key) {
        case GDK_KEY_Page_Up:
        case GDK_KEY_Page_Down: {
            int delta = key == GDK_KEY_Page_Up ? -1 : 1;
            int page = ((int)visible_page(app) + delta
                        + TDC_UI_PAGE_COUNT) % TDC_UI_PAGE_COUNT;

            tdc_ui_show_page(app, (TdcUiPage)page);
            return TRUE;
        }

        case GDK_KEY_m: {
            const TdcStateSnapshot *snap =
                tdc_controller_snapshot(app->controller);
            TdcPresentation pres =
                tdc_controller_presentation(app->controller);

            if (pres.can_mute) {
                set_mute(app, !snap->publication.muted);
            }
            return TRUE;
        }

        case GDK_KEY_Return:
        case GDK_KEY_KP_Enter: {
            TdcPresentation pres =
                tdc_controller_presentation(app->controller);

            /*
             * Ctrl+Return can operate an existing capture. Starting a
             * source requires explicit focus on the primary action.
             */
            if (widget_inside(focus, GTK_WIDGET(app->primary_button))
                || pres.primary_action == TDC_PRIMARY_STOP_CAPTURE
                || pres.primary_action == TDC_PRIMARY_CANCEL) {
                activate_primary(app);
                return TRUE;
            }

            gtk_widget_grab_focus(GTK_WIDGET(app->primary_button));
            return TRUE;
        }

        case GDK_KEY_q:
            gtk_window_close(GTK_WINDOW(app->window));
            return TRUE;

        default:
            break;
        }
    }

    if (modifiers == (GDK_CONTROL_MASK | GDK_SHIFT_MASK)
        && key == GDK_KEY_p) {
        tdc_ui_preview_widget_toggle(app);
        return TRUE;
    }

    if (modifiers == GDK_ALT_MASK) {
        switch (key) {
        case GDK_KEY_d:
            tdc_ui_show_page(app, TDC_UI_PAGE_CAPTURE);
            if (app->device_chooser != NULL) {
                gtk_widget_grab_focus(app->device_chooser);
            }
            return TRUE;

        case GDK_KEY_v:
            tdc_ui_show_page(app, TDC_UI_PAGE_CAPTURE);
            if (app->video_source_screen != NULL
                && GTK_IS_TOGGLE_BUTTON(app->video_source_screen)
                && gtk_toggle_button_get_active(
                    GTK_TOGGLE_BUTTON(app->video_source_screen))) {
                gtk_widget_grab_focus(app->video_source_screen);
            } else if (app->video_source_camera != NULL) {
                gtk_widget_grab_focus(app->video_source_camera);
            } else if (app->video_source != NULL) {
                gtk_widget_grab_focus(app->video_source);
            }
            return TRUE;

        case GDK_KEY_a:
            gtk_widget_grab_focus(GTK_WIDGET(app->primary_button));
            return TRUE;

        default:
            break;
        }
    }

    if (key == GDK_KEY_F6
        && (modifiers == 0 || modifiers == GDK_SHIFT_MASK)) {
        focus_region(app, modifiers == GDK_SHIFT_MASK);
        return TRUE;
    }

    if (modifiers != 0) {
        return FALSE;
    }

    switch (key) {
    case GDK_KEY_F1:
        show_help(app);
        return TRUE;

    case GDK_KEY_F5:
        refresh_observations(app);
        return TRUE;

    case GDK_KEY_Escape:
        if (tdc_ui_preview_widget_cancel_drag(app)) {
            return TRUE;
        }

        if (close_popover(focus)) {
            return TRUE;
        }

        if (focus != NULL && GTK_IS_EDITABLE(focus)) {
            return FALSE;
        }

        /*
         * Escape never dispatches STOP_CAPTURE. A pairing interface
         * can consume Escape locally before this bubbling controller.
         */
        {
            const TdcStateSnapshot *snap =
                tdc_controller_snapshot(app->controller);

            switch (snap->pairing.stage) {
            case TDC_PAIR_WAITING_FOR_SERVICE:
            case TDC_PAIR_PAIRING:
            case TDC_PAIR_CHECKING_AUTO_CONNECT:
            case TDC_PAIR_CHOOSING_ENDPOINT:
            case TDC_PAIR_CONNECTING:
            case TDC_PAIR_WAITING_FOR_AUTHORIZATION: {
                TdcCommand cmd = { .kind = TDC_CMD_CANCEL_PAIRING };
                cmd.data.cancel_pair = snap->pairing.token;
                (void)tdc_ui_dispatch(app, &cmd);
                return TRUE;
            }
            default:
                break;
            }
        }
        return FALSE;

    default:
        return FALSE;
    }
}

static char *geometry_path(void)
{
    return g_build_filename(g_get_user_state_dir(),
                            "tuxdroid-capture", "window.ini", NULL);
}

static void load_geometry(TdcUiShell *shell)
{
    GKeyFile *file = g_key_file_new();
    char *path = geometry_path();

    shell->saved_width = 1120;
    shell->saved_height = 720;
    shell->saved_maximized = false;

    if (g_key_file_load_from_file(file, path, G_KEY_FILE_NONE, NULL)) {
        int width = g_key_file_get_integer(file, "Window", "Width", NULL);
        int height = g_key_file_get_integer(file, "Window", "Height", NULL);

        if (width >= 800 && width <= 16384
            && height >= 540 && height <= 16384) {
            shell->saved_width = width;
            shell->saved_height = height;
        }

        shell->saved_maximized =
            g_key_file_get_boolean(file, "Window", "Maximized", NULL);
    }

    g_free(path);
    g_key_file_unref(file);
}

static void remember_geometry(TdcUiApp *app)
{
    TdcUiShell *shell = app->shell;
    GtkWindow *window = GTK_WINDOW(app->window);
    int width;
    int height;

    shell->saved_maximized = gtk_window_is_maximized(window);

    if (shell->saved_maximized || gtk_window_is_fullscreen(window)) {
        return;
    }

    gtk_window_get_default_size(window, &width, &height);

    if (width < 800 || height < 540) {
        width = gtk_widget_get_width(GTK_WIDGET(window));
        height = gtk_widget_get_height(GTK_WIDGET(window));
    }

    if (width >= 800 && width <= 16384
        && height >= 540 && height <= 16384) {
        shell->saved_width = width;
        shell->saved_height = height;
    }
}

static void on_geometry_changed(GObject *object,
                                GParamSpec *spec,
                                gpointer user_data)
{
    TdcUiApp *app = user_data;

    (void)object;
    (void)spec;

    if (!app->closing && gtk_widget_get_mapped(GTK_WIDGET(app->window))) {
        remember_geometry(app);
    }
}

static void save_geometry(TdcUiApp *app)
{
    TdcUiShell *shell = app->shell;
    GKeyFile *file = g_key_file_new();
    char *path = geometry_path();
    char *directory = g_path_get_dirname(path);
    char *contents;
    gsize length;

    remember_geometry(app);

    g_key_file_set_integer(file, "Window", "Width", shell->saved_width);
    g_key_file_set_integer(file, "Window", "Height", shell->saved_height);
    g_key_file_set_boolean(file, "Window", "Maximized",
                           shell->saved_maximized);

    contents = g_key_file_to_data(file, &length, NULL);

    if (contents != NULL && g_mkdir_with_parents(directory, 0700) == 0) {
        (void)g_file_set_contents_full(path,
                                       contents,
                                       (gssize)length,
                                       G_FILE_SET_CONTENTS_CONSISTENT,
                                       0600,
                                       NULL);
    }

    g_free(contents);
    g_free(directory);
    g_free(path);
    g_key_file_unref(file);
}

static void close_save_prompt(TdcUiShell *shell)
{
    GtkWindow *prompt = shell->save_prompt;

    shell->save_prompt = NULL;
    if (prompt != NULL) {
        gtk_window_destroy(prompt);
    }
}

static void begin_shutdown(TdcUiApp *app)
{
    TdcUiShell *shell = app->shell;

    if (app->closing) {
        return;
    }

    save_geometry(app);

    if (!shell->shutdown_sent) {
        TdcCommand cmd = {
            .kind = TDC_CMD_SHUTDOWN,
            .issued_at_us = (uint64_t)g_get_monotonic_time()
        };

        shell->shutdown_sent = true;
        (void)tdc_ui_dispatch(app, &cmd);
    }

    app->closing = true;
    stop_notifications(shell);

    if (shell->close_source != 0u) {
        g_source_remove(shell->close_source);
        shell->close_source = 0u;
    }

    close_save_prompt(shell);

    if (shell->notice_source != 0u) {
        g_source_remove(shell->notice_source);
        shell->notice_source = 0u;
    }

    if (shell->compact_source != 0u) {
        g_source_remove(shell->compact_source);
        shell->compact_source = 0u;
    }

    tdc_ui_preview_widget_shutdown(app);

    if (app->receiver_dialog != NULL) {
        GtkWindow *dialog = app->receiver_dialog;

        app->receiver_dialog = NULL;
        gtk_window_destroy(dialog);
    }

    tdc_ui_theme_destroy(app);
}

enum { SAVE_PROMPT_CANCEL, SAVE_PROMPT_DISCARD, SAVE_PROMPT_SAVE };

static void on_save_choice(GtkButton *button, gpointer user_data)
{
    TdcUiApp *app = user_data;
    TdcUiShell *shell = app->shell;
    const TdcConfigState *config;
    int choice = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "choice"));

    close_save_prompt(shell);

    if (choice == SAVE_PROMPT_DISCARD) {
        shell->close_confirmed = true;
        gtk_window_close(GTK_WINDOW(app->window));
        return;
    }
    if (choice != SAVE_PROMPT_SAVE) {
        return;
    }

    if (app->mixer_unsaved
        && (app->save_mixer == NULL || !app->save_mixer())) {
        tdc_ui_notice(app, "The mixer scenes could not be saved.",
                      TDC_TONE_ERROR);
        return;
    }

    config = &tdc_controller_snapshot(app->controller)->config_state;
    if (config->dirty && !config->save_in_progress) {
        tdc_ui_save_settings(app);
    }
    if (config->save_in_progress) {
        shell->close_after_save = true;
    } else if (!config->dirty) {
        gtk_window_close(GTK_WINDOW(app->window));
    }
    /* Otherwise the save was refused. The action band shows why. */
}

static gboolean on_save_prompt_close(GtkWindow *window, gpointer user_data)
{
    TdcUiApp *app = user_data;

    (void)window;

    app->shell->save_prompt = NULL;
    return FALSE; /* GTK destroys it. */
}

static gboolean on_save_prompt_key(GtkEventControllerKey *keys, guint key,
                                   guint code, GdkModifierType state,
                                   gpointer user_data)
{
    (void)keys;
    (void)code;
    (void)state;

    if (key != GDK_KEY_Escape) {
        return GDK_EVENT_PROPAGATE;
    }
    gtk_window_close(GTK_WINDOW(user_data));
    return GDK_EVENT_STOP;
}

/* Built like the Test input window, so it follows the app's own theme. */
static void present_save_prompt(TdcUiApp *app, const char *heading,
                                const char *detail, bool can_save)
{
    static const char *const captions[] = { "Cancel", "Discard", "Save" };
    TdcUiShell *shell = app->shell;
    GtkWindow *window = g_object_new(GTK_TYPE_WINDOW, "accessible-role",
                                     GTK_ACCESSIBLE_ROLE_ALERT_DIALOG, NULL);
    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    GtkWidget *footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *title = gtk_label_new(heading);
    GtkWidget *text = gtk_label_new(detail);
    GtkEventController *keys = gtk_event_controller_key_new();
    GtkWidget *initial = NULL;
    int focus = can_save ? SAVE_PROMPT_SAVE : SAVE_PROMPT_CANCEL;

    gtk_widget_add_css_class(title, "td-page-title");
    gtk_label_set_xalign(GTK_LABEL(title), 0.0f);
    gtk_label_set_xalign(GTK_LABEL(text), 0.0f);
    gtk_label_set_wrap(GTK_LABEL(text), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(text), 48);
    gtk_widget_set_margin_top(content, 16);
    gtk_widget_set_margin_bottom(content, 16);
    gtk_widget_set_margin_start(content, 16);
    gtk_widget_set_margin_end(content, 16);
    gtk_box_append(GTK_BOX(content), title);
    gtk_box_append(GTK_BOX(content), text);

    gtk_widget_add_css_class(footer, "td-page-footer");
    gtk_box_append(GTK_BOX(root), content);
    gtk_box_append(GTK_BOX(root), footer);

    for (int i = SAVE_PROMPT_CANCEL; i <= (can_save ? SAVE_PROMPT_SAVE
                                                    : SAVE_PROMPT_DISCARD); ++i) {
        GtkWidget *button = gtk_button_new_with_label(captions[i]);

        g_object_set_data(G_OBJECT(button), "choice", GINT_TO_POINTER(i));
        g_signal_connect(button, "clicked", G_CALLBACK(on_save_choice), app);
        gtk_widget_set_valign(button, GTK_ALIGN_CENTER);
        if (i == SAVE_PROMPT_CANCEL) {
            gtk_widget_set_hexpand(button, TRUE);
            gtk_widget_set_halign(button, GTK_ALIGN_END);
        } else if (i == SAVE_PROMPT_SAVE) {
            gtk_widget_add_css_class(button, "suggested-action");
        }
        gtk_box_append(GTK_BOX(footer), button);
        if (i == focus) {
            initial = button;
        }
    }

    g_signal_connect(keys, "key-pressed", G_CALLBACK(on_save_prompt_key), window);
    gtk_widget_add_controller(GTK_WIDGET(window), keys);

    gtk_window_set_title(window, heading);
    gtk_window_set_icon_name(window, "io.github.wellivea1.TuxDroidCapture");
    gtk_window_set_transient_for(window, GTK_WINDOW(app->window));
    gtk_window_set_destroy_with_parent(window, TRUE);
    gtk_window_set_modal(window, TRUE);
    gtk_window_set_resizable(window, FALSE);
    gtk_window_set_child(window, root);
    gtk_window_set_default_widget(window, initial);
    gtk_window_set_focus(window, initial);
    tdc_ui_theme_style_window(app, window);

    gtk_accessible_update_relation(GTK_ACCESSIBLE(window),
                                   GTK_ACCESSIBLE_RELATION_LABELLED_BY, title, NULL,
                                   GTK_ACCESSIBLE_RELATION_DESCRIBED_BY, text, NULL,
                                   -1);

    g_signal_connect(window, "close-request",
                     G_CALLBACK(on_save_prompt_close), app);
    shell->save_prompt = window;
    gtk_window_present(window);
}

/* Returns false when closing would lose nothing. */
static bool prompt_unsaved(TdcUiApp *app)
{
    TdcUiShell *shell = app->shell;
    const TdcStateSnapshot *snap = tdc_controller_snapshot(app->controller);
    TdcPresentation pres = tdc_controller_presentation(app->controller);
    bool settings = snap->config_state.dirty;
    bool blocked = settings && pres.config_write_protected;
    const char *detail;

    if (shell->close_confirmed || (!settings && !app->mixer_unsaved)) {
        return false;
    }
    if (shell->save_prompt != NULL || shell->close_after_save) {
        return true;
    }

    if (blocked) {
        detail = app->mixer_unsaved
            ? "The configuration is write-protected, so your settings cannot be "
              "saved. Cancel to save your mixer scenes first."
            : "The configuration is write-protected, so your settings cannot be "
              "saved.";
    } else if (settings && app->mixer_unsaved) {
        detail = "Your settings and mixer scenes have unsaved changes. "
                 "They will be lost if you discard them.";
    } else if (settings) {
        detail = "Your settings have unsaved changes. "
                 "They will be lost if you discard them.";
    } else {
        detail = "Your mixer scenes have unsaved changes. "
                 "They will be lost if you discard them.";
    }

    present_save_prompt(app, blocked ? "Close without saving?"
                                     : "Save changes before closing?",
                        detail, !blocked);
    return true;
}

static gboolean on_close_request(GtkWindow *window, gpointer user_data)
{
    TdcUiApp *app = user_data;

    (void)window;

    if (!app->closing && prompt_unsaved(app)) {
        return TRUE;
    }

    if (!app->closing) {
        begin_shutdown(app);
    }

    app->shell->window_closed = true;
    return FALSE;
}

static void build_pages(TdcUiApp *app)
{
    TdcUiShell *shell = app->shell;

    app->device_chooser = tdc_ui_device_chooser_create(app);
    app->preview_widget = tdc_ui_preview_widget_create(app);

    app->capture_page = tdc_ui_capture_page_create(app);
    app->devices_page = tdc_ui_devices_page_create(app);
    app->settings_page = tdc_ui_settings_page_create(app);
    app->diagnostics_page = tdc_ui_diagnostics_page_create(app);

    shell->pages[TDC_UI_PAGE_CAPTURE] = app->capture_page;
    app->mixer_page=gtk_box_new(GTK_ORIENTATION_VERTICAL,0);
    gtk_box_append(GTK_BOX(app->mixer_page), gtk_label_new("Mixer unavailable. Check PipeWire and Python GTK support."));
    shell->pages[TDC_UI_PAGE_MIXER]=app->mixer_page;
    shell->pages[TDC_UI_PAGE_DEVICES] = app->devices_page;
    shell->pages[TDC_UI_PAGE_SETTINGS] = app->settings_page;
    shell->pages[TDC_UI_PAGE_DIAGNOSTICS] = app->diagnostics_page;

    for (int i = 0; i < TDC_UI_PAGE_COUNT; ++i) {
        gtk_stack_add_titled(app->page_stack,
                             shell->pages[i],
                             page_names[i],
                             page_titles[i]);
    }

    gtk_stack_set_visible_child(app->page_stack, app->capture_page);
}

TdcUiApp *tdc_ui_app_create(GtkApplication *gtk_app,
                             TdcController *controller,
                             TdcBackend *backend,
                             const char *css_path)
{
    TdcUiApp *app;
    TdcUiShell *shell;
    GtkWidget *window;
    GtkWidget *stack;
    GtkEventController *keys;
    const TdcStateSnapshot *snap;

    g_return_val_if_fail(GTK_IS_APPLICATION(gtk_app), NULL);
    g_return_val_if_fail(controller != NULL, NULL);
    g_return_val_if_fail(backend != NULL, NULL);

    app = g_new0(TdcUiApp, 1);
    shell = g_new0(TdcUiShell, 1);

    app->gtk_app = gtk_app;
    app->controller = controller;
    app->backend = backend;
    app->shell = shell;
    app->diagnostic_stage = TDC_STAGE_ADB;

    shell->app = app;
    shell->context = g_main_context_ref_thread_default();
    shell->current_page = TDC_UI_PAGE_CAPTURE;

    g_mutex_init(&shell->notification_lock);

    for (int i = 0; i < TDC_UI_PAGE_COUNT; ++i) {
        g_weak_ref_init(&shell->page_focus[i], NULL);
    }

    load_geometry(shell);

    window = gtk_application_window_new(gtk_app);
    app->window = GTK_APPLICATION_WINDOW(g_object_ref(window));

    gtk_window_set_title(GTK_WINDOW(window), "TuxDroid Capture");
    gtk_window_set_icon_name(GTK_WINDOW(window),
                             "io.github.wellivea1.TuxDroidCapture");
    gtk_window_set_default_size(GTK_WINDOW(window),
                                shell->saved_width, shell->saved_height);
    gtk_window_set_resizable(GTK_WINDOW(window), TRUE);
    gtk_widget_set_size_request(window, 800, 540);

    app->root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(app->root, "td-root");
    gtk_window_set_child(GTK_WINDOW(window), app->root);

    tdc_ui_theme_init(app, css_path);

    snap = tdc_controller_snapshot(controller);

    if (snap != NULL) {
        tdc_ui_theme_set_scheme(app, snap->config.appearance.color_scheme);
    }

    stack = gtk_stack_new();
    app->page_stack = GTK_STACK(stack);

    gtk_widget_add_css_class(stack, "td-page-stack");
    gtk_widget_set_hexpand(stack, TRUE);
    gtk_widget_set_vexpand(stack, TRUE);

    gtk_stack_set_transition_type(app->page_stack,
                                  GTK_STACK_TRANSITION_TYPE_NONE);
    gtk_stack_set_transition_duration(app->page_stack, 0);
    gtk_stack_set_hhomogeneous(app->page_stack, FALSE);
    gtk_stack_set_vhomogeneous(app->page_stack, FALSE);

    app->syncing = true;

    build_pages(app);

    app->navigation = build_navigation(app);
    app->output_strip = build_outputs(app);
    app->action_band = build_action_band(app);

    gtk_box_append(GTK_BOX(app->root), app->navigation);
    gtk_box_append(GTK_BOX(app->root), stack);
    gtk_box_append(GTK_BOX(app->root), app->output_strip);
    gtk_box_append(GTK_BOX(app->root), app->action_band);

    app->syncing = false;

    g_signal_connect(app->page_stack, "notify::visible-child",
                     G_CALLBACK(on_page_changed), app);

    g_signal_connect(window, "notify::focus-widget",
                     G_CALLBACK(on_focus_changed), app);
    g_signal_connect(window, "notify::default-width",
                     G_CALLBACK(on_geometry_changed), app);
    g_signal_connect(window, "notify::default-height",
                     G_CALLBACK(on_geometry_changed), app);
    g_signal_connect(window, "notify::maximized",
                     G_CALLBACK(on_geometry_changed), app);
    g_signal_connect(window, "close-request",
                     G_CALLBACK(on_close_request), app);

    keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_BUBBLE);
    g_signal_connect(keys, "key-pressed", G_CALLBACK(on_window_key), app);
    gtk_widget_add_controller(window, keys);

    tdc_ui_refresh_all(app);

    if (shell->saved_maximized) {
        gtk_window_maximize(GTK_WINDOW(window));
    }

    gtk_window_present(GTK_WINDOW(window));
    restore_page_focus(app, TDC_UI_PAGE_CAPTURE);
    tdc_ui_preview_widget_update_visibility(app);

    return app;
}

void tdc_ui_app_destroy(TdcUiApp *app)
{
    TdcUiShell *shell;

    if (app == NULL) {
        return;
    }

    shell = app->shell;

    if (!app->closing) {
        begin_shutdown(app);
    }

    if (app->window != NULL) {
        g_signal_handlers_disconnect_by_data(app->window, app);

        if (!shell->window_closed) {
            gtk_window_destroy(GTK_WINDOW(app->window));
        }

        g_clear_object(&app->window);
    }

    for (int i = 0; i < TDC_UI_PAGE_COUNT; ++i) {
        g_weak_ref_clear(&shell->page_focus[i]);
    }

    g_free(shell->notice);
    g_main_context_unref(shell->context);
    g_mutex_clear(&shell->notification_lock);

    app->shell = NULL;
    g_free(shell);
    g_free(app);
}
