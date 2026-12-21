#include "ui_internal.h"

#include <string.h>

/*
 * The Devices page owns the shared wireless controls. Each instance has
 * independent GTK widgets and observes the same controller operations.
 */
G_GNUC_INTERNAL GtkWidget *tdc_ui_wireless_new(TdcUiApp *app,
                                               GtkBox *actions);
G_GNUC_INTERNAL void tdc_ui_wireless_sync(GtkWidget *widget,
                                          const TdcStateSnapshot *snap,
                                          const TdcPresentation *pres);

typedef struct DeviceChooser DeviceChooser;

typedef struct ChooserRow {
    DeviceChooser *owner;
    GtkWidget *button;
    GtkLabel *name;
    GtkLabel *transport;
    GtkLabel *state;
    GtkWidget *selected;
    TdcTransportSelection selection;
    TdcDeviceState authorization;
} ChooserRow;

struct DeviceChooser {
    TdcUiApp *app;
    GtkWidget *button;
    GtkPopover *popover;
    GtkScrolledWindow *scroll;
    GtkLabel *title;
    GtkLabel *route;
    GtkWidget *connected;
    GtkWidget *empty;
    GtkWidget *help;
    GtkWidget *wireless;
    ChooserRow rows[TDC_MAX_DEVICES];
    bool observing_connection;
    TdcRevision observed_pair_rev;
};

static const char *chooser_transport(TdcTransportKind kind)
{
    switch (kind) {
    case TDC_TRANSPORT_USB:
        return "USB";
    case TDC_TRANSPORT_WIFI:
        return "Wi-Fi";
    case TDC_TRANSPORT_EMULATOR:
        return "Local";
    default:
        return "Unknown";
    }
}

static const char *chooser_authorization(TdcDeviceState state)
{
    switch (state) {
    case TDC_DEV_AUTHORIZED:
        return "Authorized";
    case TDC_DEV_UNAUTHORIZED:
        return "Unauthorized";
    case TDC_DEV_OFFLINE:
        return "Offline";
    case TDC_DEV_NO_PERMISSIONS:
        return "No permissions";
    case TDC_DEV_BOOTLOADER:
        return "Bootloader";
    case TDC_DEV_RECOVERY:
        return "Recovery";
    case TDC_DEV_SIDELOAD:
        return "Sideload";
    default:
        return "Unknown";
    }
}

static const char *chooser_name(const TdcDevice *device)
{
    if (device->model[0] != '\0') {
        return device->model;
    }
    if (device->device_name[0] != '\0') {
        return device->device_name;
    }
    if (device->product[0] != '\0') {
        return device->product;
    }
    return "Android phone";
}

static const char *chooser_recovery(TdcDeviceState state)
{
    switch (state) {
    case TDC_DEV_UNAUTHORIZED:
        return "Unlock your phone and approve the Android debugging prompt.";
    case TDC_DEV_NO_PERMISSIONS:
        return "Check USB access permissions and your distribution's "
               "Android udev rules.";
    case TDC_DEV_OFFLINE:
        return "Check the cable or wireless connection, unlock the phone "
               "and refresh devices.";
    case TDC_DEV_BOOTLOADER:
    case TDC_DEV_RECOVERY:
    case TDC_DEV_SIDELOAD:
        return "Start Android normally and enable USB debugging.";
    default:
        return "Open Devices & Wireless to inspect this transport.";
    }
}

static bool chooser_same_transport(TdcTransportSelection a,
                                   TdcTransportSelection b)
{
    return a.transport_key == b.transport_key
        && a.transport_incarnation == b.transport_incarnation;
}

static TdcTransportSelection chooser_selection(const TdcDevice *device)
{
    return (TdcTransportSelection) {
        .transport_key = device->transport.transport_key,
        .transport_incarnation = device->transport.transport_incarnation
    };
}

static bool chooser_duplicate(const TdcDeviceList *devices, size_t index)
{
    const char *name = chooser_name(&devices->devices[index]);

    for (size_t i = 0; i < devices->count; ++i) {
        if (i != index
            && strcmp(name, chooser_name(&devices->devices[i])) == 0) {
            return true;
        }
    }
    return false;
}

static char *chooser_route(const TdcDevice *device, bool duplicate)
{
    const TdcTransportRef *ref = &device->transport;
    const char *kind = chooser_transport(ref->kind);

    if (duplicate) {
        guint64 id = ref->has_adb_transport_id
            ? (guint64)ref->adb_transport_id
            : (guint64)ref->transport_key;

        return g_strdup_printf("%s · #%" G_GUINT64_FORMAT, kind, id);
    }
    return g_strdup(kind);
}

static GtkWidget *chooser_label(const char *text)
{
    GtkWidget *label = gtk_label_new(text);

    gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
    return label;
}

static void chooser_dismiss(DeviceChooser *chooser)
{
    gtk_popover_popdown(chooser->popover);
    if (gtk_widget_get_mapped(chooser->button)) {
        gtk_widget_grab_focus(chooser->button);
    }
}

static void chooser_row_clicked(GtkButton *button, gpointer data)
{
    ChooserRow *row = data;
    DeviceChooser *chooser = row->owner;
    TdcUiApp *app = chooser->app;
    TdcTransportSelection target = row->selection;
    TdcCommand cmd = {0};
    TdcError error;

    (void)button;

    if (app->syncing || app->closing) {
        return;
    }

    if (row->authorization != TDC_DEV_AUTHORIZED) {
        gtk_label_set_text(GTK_LABEL(chooser->help),
                           chooser_recovery(row->authorization));
        gtk_widget_set_visible(chooser->help, TRUE);
        return;
    }

    if (!tdc_controller_presentation(app->controller).can_select_device) {
        gtk_label_set_text(GTK_LABEL(chooser->help),
                           "Stop capture to change the device or video source.");
        gtk_widget_set_visible(chooser->help, TRUE);
        return;
    }

    cmd.kind = TDC_CMD_PATCH_SETTING;
    cmd.issued_at_us = (uint64_t)g_get_monotonic_time();
    cmd.data.patch.setting = TDC_SETTING_DEVICE;
    cmd.data.patch.value.device = target;
    error = tdc_ui_dispatch(app, &cmd);

    if (error == TDC_OK) {
        chooser_dismiss(chooser);
    } else {
        gtk_label_set_text(GTK_LABEL(chooser->help),
                           tdc_ui_error_label(error));
        gtk_widget_set_visible(chooser->help, TRUE);
    }
}

static void chooser_manage_clicked(GtkButton *button, gpointer data)
{
    DeviceChooser *chooser = data;

    (void)button;

    if (chooser->app->syncing || chooser->app->closing) {
        return;
    }

    gtk_popover_popdown(chooser->popover);
    tdc_ui_show_page(chooser->app, TDC_UI_PAGE_DEVICES);
}

static void chooser_mapped(GtkWidget *widget, gpointer data)
{
    DeviceChooser *chooser = data;
    int win_h = 720;
    int cap;

    (void)widget;

    if (chooser->app != NULL && chooser->app->window != NULL) {
        int h = gtk_widget_get_height(GTK_WIDGET(chooser->app->window));
        if (h > 200) {
            win_h = h;
        }
    }

    cap = CLAMP((int)((double)win_h * 0.65) - 76, 180, 420);
    gtk_scrolled_window_set_max_content_height(chooser->scroll, cap);
}

static void chooser_closed(GtkPopover *popover, gpointer data)
{
    DeviceChooser *chooser = data;

    (void)popover;

    chooser->observing_connection = false;
    chooser->observed_pair_rev = TDC_REVISION_NONE;
    gtk_widget_set_visible(chooser->help, FALSE);
}

static void chooser_build_row(DeviceChooser *chooser, ChooserRow *row)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *name = chooser_label("");
    GtkWidget *transport = chooser_label("");
    GtkWidget *state = chooser_label("");
    GtkWidget *selected = gtk_image_new_from_icon_name(
        "object-select-symbolic");

    row->owner = chooser;
    row->button = gtk_button_new();
    row->name = GTK_LABEL(name);
    row->transport = GTK_LABEL(transport);
    row->state = GTK_LABEL(state);
    row->selected = selected;

    gtk_button_set_has_frame(GTK_BUTTON(row->button), FALSE);
    gtk_widget_add_css_class(row->button, "flat");
    gtk_widget_add_css_class(row->button, "td-device-row");
    gtk_widget_add_css_class(transport, "td-badge");
    gtk_widget_add_css_class(state, "td-status-value");
    gtk_widget_set_hexpand(name, TRUE);
    gtk_label_set_single_line_mode(row->name, TRUE);
    gtk_label_set_ellipsize(row->name, PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(row->name, 26);
    gtk_label_set_single_line_mode(row->transport, TRUE);
    gtk_label_set_ellipsize(row->transport, PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(row->transport, 14);
    gtk_label_set_single_line_mode(row->state, TRUE);
    gtk_widget_set_size_request(selected, 16, -1);
    gtk_widget_set_size_request(state, 96, -1);

    gtk_box_append(GTK_BOX(box), selected);
    gtk_box_append(GTK_BOX(box), name);
    gtk_box_append(GTK_BOX(box), transport);
    gtk_box_append(GTK_BOX(box), state);
    gtk_button_set_child(GTK_BUTTON(row->button), box);
    gtk_box_append(GTK_BOX(chooser->connected), row->button);

    g_signal_connect(row->button, "clicked",
                     G_CALLBACK(chooser_row_clicked), row);
}

static ChooserRow *chooser_get_row(DeviceChooser *chooser,
                                  TdcTransportSelection selection)
{
    ChooserRow *available = NULL;

    for (size_t i = 0; i < TDC_MAX_DEVICES; ++i) {
        ChooserRow *row = &chooser->rows[i];

        if (chooser_same_transport(row->selection, selection)) {
            return row;
        }
        if (available == NULL
            && row->selection.transport_key == TDC_TRANSPORT_KEY_NONE) {
            available = row;
        }
    }

    if (available != NULL) {
        if (available->button == NULL) {
            chooser_build_row(chooser, available);
        }
        available->selection = selection;
    }
    return available;
}

static void chooser_sync_connected(DeviceChooser *chooser,
                                   const TdcStateSnapshot *snap,
                                   const TdcPresentation *pres)
{
    bool selected_found = false;

    for (size_t i = 0; i < TDC_MAX_DEVICES; ++i) {
        ChooserRow *row = &chooser->rows[i];
        size_t index;

        if (row->button != NULL
            && row->selection.transport_key != TDC_TRANSPORT_KEY_NONE
            && tdc_device_find(&snap->devices, row->selection, &index)
               != TDC_OK) {
            row->selection = (TdcTransportSelection){0};
            gtk_widget_set_visible(row->button, FALSE);
        }
    }

    for (size_t i = 0; i < snap->devices.count; ++i) {
        const TdcDevice *device = &snap->devices.devices[i];
        TdcTransportSelection selection = chooser_selection(device);
        ChooserRow *row = chooser_get_row(chooser, selection);
        bool selected = snap->has_selection
            && chooser_same_transport(selection, snap->selected);
        bool authorized = device->state == TDC_DEV_AUTHORIZED;
        char *route;
        char *description;

        if (row == NULL) {
            continue;
        }

        route = chooser_route(device, chooser_duplicate(&snap->devices, i));
        description = g_strdup_printf("%s · %s · %s",
                                       chooser_name(device), route,
                                       chooser_authorization(device->state));

        row->authorization = device->state;
        gtk_label_set_text(row->name, chooser_name(device));
        gtk_label_set_text(row->transport, route);
        gtk_label_set_text(row->state, chooser_authorization(device->state));
        gtk_widget_set_opacity(row->selected, selected ? 1.0 : 0.0);
        gtk_widget_set_visible(row->button, TRUE);
        gtk_widget_set_sensitive(row->button,
                                 !authorized || pres->can_select_device);
        gtk_widget_set_tooltip_text(row->button,
                                    authorized
                                        ? device->transport.serial
                                        : chooser_recovery(device->state));
        tdc_ui_set_accessible_name(row->button, description);
        tdc_ui_set_tone(GTK_WIDGET(row->state),
                        authorized ? TDC_TONE_SUCCESS : TDC_TONE_WARNING);

        if (selected) {
            char *suffix = g_strdup_printf("· %s · %s", route,
                                           chooser_authorization(device->state));

            selected_found = true;
            gtk_label_set_text(chooser->title, chooser_name(device));
            gtk_label_set_text(chooser->route, suffix);
            gtk_widget_set_visible(GTK_WIDGET(chooser->route), TRUE);
            tdc_ui_set_accessible_name(chooser->button, description);
            g_free(suffix);
        }

        g_free(description);
        g_free(route);
    }

    if (!selected_found) {
        const char *title = snap->has_selection
            ? "Selected device unavailable"
            : "No device selected";

        gtk_label_set_text(chooser->title, title);
        gtk_widget_set_visible(GTK_WIDGET(chooser->route), FALSE);
        tdc_ui_set_accessible_name(chooser->button, title);
    }

    gtk_widget_set_visible(chooser->connected, snap->devices.count != 0);
    gtk_widget_set_visible(chooser->empty, snap->devices.count == 0);
    gtk_widget_set_sensitive(chooser->button, pres->can_select_device);
    gtk_widget_set_tooltip_text(
        chooser->button,
        pres->can_select_device
            ? "Select a device or connect a wireless phone"
            : "Stop capture to change the device or video source.");
}

GtkWidget *tdc_ui_device_chooser_create(TdcUiApp *app)
{
    DeviceChooser *chooser = g_new0(DeviceChooser, 1);
    GtkWidget *button = gtk_menu_button_new();
    GtkWidget *closed = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *closed_spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    GtkWidget *popover = gtk_popover_new();
    GtkWidget *content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    GtkWidget *scroll = gtk_scrolled_window_new();
    GtkWidget *sections = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    GtkWidget *heading = chooser_label("Connected devices");
    GtkWidget *manage = gtk_button_new_with_label("Open Devices & Wireless...");

    chooser->app = app;
    chooser->button = button;
    chooser->popover = GTK_POPOVER(popover);
    chooser->scroll = GTK_SCROLLED_WINDOW(scroll);
    chooser->title = GTK_LABEL(chooser_label("No device selected"));
    chooser->route = GTK_LABEL(chooser_label(""));
    chooser->connected = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    chooser->empty = chooser_label("No Android device detected.");
    chooser->help = chooser_label("");

    g_object_set_data_full(G_OBJECT(button), "td-device-chooser",
                           chooser, g_free);

    gtk_menu_button_set_has_frame(GTK_MENU_BUTTON(button), TRUE);
    gtk_menu_button_set_always_show_arrow(GTK_MENU_BUTTON(button), TRUE);
    gtk_widget_add_css_class(button, "td-device-chooser");
    gtk_widget_set_hexpand(button, TRUE);
    gtk_widget_set_hexpand(closed, TRUE);
    gtk_widget_set_hexpand(GTK_WIDGET(chooser->title), FALSE);
    gtk_label_set_single_line_mode(chooser->title, TRUE);
    gtk_label_set_ellipsize(chooser->title, PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(chooser->title, 28);
    gtk_widget_set_hexpand(GTK_WIDGET(chooser->route), FALSE);
    gtk_label_set_single_line_mode(chooser->route, TRUE);
    gtk_label_set_ellipsize(chooser->route, PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(chooser->route, 28);
    gtk_widget_add_css_class(GTK_WIDGET(chooser->route), "td-secondary");
    gtk_widget_set_visible(GTK_WIDGET(chooser->route), FALSE);
    gtk_widget_set_hexpand(closed_spacer, TRUE);
    gtk_box_append(GTK_BOX(closed), GTK_WIDGET(chooser->title));
    gtk_box_append(GTK_BOX(closed), GTK_WIDGET(chooser->route));
    gtk_box_append(GTK_BOX(closed), closed_spacer);
    gtk_menu_button_set_child(GTK_MENU_BUTTON(button), closed);
    tdc_ui_set_accessible_name(button, "No device selected");

    gtk_widget_add_css_class(popover, "td-device-popover");

    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request(scroll, 420, -1);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll),
                                               400);
    gtk_scrolled_window_set_propagate_natural_height(
        GTK_SCROLLED_WINDOW(scroll), TRUE);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), sections);

    gtk_widget_add_css_class(heading, "td-section-title");
    gtk_widget_add_css_class(chooser->empty, "td-hint");
    gtk_label_set_wrap(GTK_LABEL(chooser->help), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(chooser->help), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_max_width_chars(GTK_LABEL(chooser->help), 50);
    gtk_widget_set_visible(chooser->help, FALSE);
    tdc_ui_set_tone(chooser->help, TDC_TONE_WARNING);

    gtk_box_append(GTK_BOX(sections), heading);
    gtk_box_append(GTK_BOX(sections), chooser->connected);
    gtk_box_append(GTK_BOX(sections), chooser->empty);
    gtk_box_append(GTK_BOX(sections), chooser->help);
    gtk_box_append(GTK_BOX(sections),
                   gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));

    /*
     * The shared list dispatches TDC_CMD_CONNECT directly and expands
     * Pair & Connect beside the exact correlated phone.
     */
    chooser->wireless = tdc_ui_wireless_new(app, NULL);
    gtk_box_append(GTK_BOX(sections), chooser->wireless);
    gtk_box_append(GTK_BOX(content), scroll);
    gtk_box_append(GTK_BOX(content),
                   gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));

    gtk_button_set_has_frame(GTK_BUTTON(manage), FALSE);
    gtk_widget_add_css_class(manage, "flat");
    gtk_widget_add_css_class(manage, "td-device-action");
    gtk_box_append(GTK_BOX(content), manage);
    gtk_popover_set_child(chooser->popover, content);
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(button), popover);

    g_signal_connect(manage, "clicked",
                     G_CALLBACK(chooser_manage_clicked), chooser);
    g_signal_connect(popover, "map",
                     G_CALLBACK(chooser_mapped), chooser);
    g_signal_connect(popover, "closed",
                     G_CALLBACK(chooser_closed), chooser);

    return button;
}

void tdc_ui_device_chooser_sync(TdcUiApp *app,
                                const TdcStateSnapshot *snap,
                                const TdcPresentation *pres)
{
    DeviceChooser *chooser;
    bool was_syncing;
    bool dismiss = false;

    if (app->device_chooser == NULL) {
        return;
    }

    chooser = g_object_get_data(G_OBJECT(app->device_chooser),
                                "td-device-chooser");
    if (chooser == NULL) {
        return;
    }

    was_syncing = app->syncing;
    app->syncing = true;

    chooser_sync_connected(chooser, snap, pres);
    tdc_ui_wireless_sync(chooser->wireless, snap, pres);

    if (gtk_widget_get_visible(GTK_WIDGET(chooser->popover))) {
        switch (snap->pairing.stage) {
        case TDC_PAIR_WAITING_FOR_SERVICE:
        case TDC_PAIR_PAIRING:
        case TDC_PAIR_CHECKING_AUTO_CONNECT:
        case TDC_PAIR_CHOOSING_ENDPOINT:
        case TDC_PAIR_CONNECTING:
        case TDC_PAIR_WAITING_FOR_AUTHORIZATION:
            chooser->observing_connection = true;
            chooser->observed_pair_rev = snap->pairing.token.pair_op_rev;
            break;

        case TDC_PAIR_COMPLETED:
            dismiss = chooser->observing_connection
                && chooser->observed_pair_rev
                   == snap->pairing.token.pair_op_rev
                && snap->has_selection;
            chooser->observing_connection = false;
            break;

        default:
            chooser->observing_connection = false;
            break;
        }
    }

    if (dismiss) {
        chooser_dismiss(chooser);
    }

    app->syncing = was_syncing;
}
