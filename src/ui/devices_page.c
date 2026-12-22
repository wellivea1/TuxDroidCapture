#include "ui_internal.h"

#include <string.h>

typedef struct Wireless Wireless;
typedef struct DevicesPage DevicesPage;

typedef struct EndpointPicker {
    GtkWidget *drop;
    TdcEndpointId ids[TDC_MAX_MDNS];
    size_t count;
    TdcGeneration generation;
} EndpointPicker;

typedef struct PairForm {
    Wireless *owner;
    GtkWidget *box;
    GtkWidget *entry;
    GtkWidget *submit;
    GtkWidget *cancel;
    bool manual;
} PairForm;

typedef struct NearbyRow {
    Wireless *owner;
    GtkWidget *box;
    GtkLabel *name;
    GtkLabel *state;
    GtkWidget *action;
    EndpointPicker picker;
    TdcNearbyId id;
    TdcEndpointId pairing_id;
    TdcEndpointId connect_id;
    TdcGeneration generation;
    bool pairing;
    bool ambiguous_connect;
} NearbyRow;

typedef struct QrSession {
    TdcUiApp *app;
    GtkWidget *button;
    GtkPopover *popover;
    GtkWidget *image;
    GtkLabel *status;
    GtkLabel *countdown;
    GtkWidget *regenerate;
    GtkWidget *cancel;
    guint timer;
    uint64_t expires_at;
    TdcPairToken token;
    bool starting;
    bool active;
    bool showing_image;
} QrSession;

struct Wireless {
    TdcUiApp *app;
    GtkWidget *root;
    GtkWidget *list;
    GtkWidget *empty;
    GtkWidget *progress;
    GtkLabel *progress_text;
    GtkWidget *cancel;
    GtkWidget *choice_box;
    EndpointPicker choices;
    GtkWidget *choose;
    TdcPairToken choice_token;
    TdcPairToken current_token;

    NearbyRow rows[TDC_MAX_NEARBY];
    PairForm inline_form;
    TdcNearbyId editing;
    TdcEndpointId editing_endpoint;

    GtkWidget *manual;
    GtkWidget *connect_address;
    GtkWidget *manual_connect;
    GtkWidget *pair_address;
    GtkWidget *post_pair_address;
    GtkWidget *manual_error;
    PairForm manual_form;

    QrSession *qr;
    bool can_connect;
    bool can_pair;
};

typedef struct DeviceRow {
    DevicesPage *owner;
    GtkWidget *row;
    GtkLabel *name;
    GtkLabel *transport;
    GtkLabel *authorization;
    GtkLabel *marker;
    GtkWidget *select;
    GtkWidget *probe;
    GtkWidget *disconnect;
    TdcTransportSelection selection;
    TdcDeviceState state;
    TdcTransportKind kind;
    int priority;
    size_t position;
} DeviceRow;

struct DevicesPage {
    TdcUiApp *app;
    GtkWidget *list;
    GtkWidget *empty;
    GtkWidget *conflict;
    GtkWidget *details;
    GtkLabel *detail_title;
    GtkLabel *detail_state;
    GtkLabel *detail_capabilities;
    GtkLabel *serial;
    GtkLabel *transport_id;
    GtkWidget *wireless;
    GtkSizeGroup *transport_group;
    GtkSizeGroup *action_group;
    DeviceRow rows[TDC_MAX_DEVICES];
    TdcTransportSelection inspected;
    TdcTransportSelection previous_selected;
    bool previous_has_selection;
};

G_GNUC_INTERNAL GtkWidget *tdc_ui_wireless_new(TdcUiApp *app,
                                               GtkBox *actions);
G_GNUC_INTERNAL void tdc_ui_wireless_sync(GtkWidget *widget,
                                          const TdcStateSnapshot *snap,
                                          const TdcPresentation *pres);

static void wireless_validate(Wireless *wireless);
static void wireless_close_inline(Wireless *wireless);
static void qr_sync(QrSession *qr, const TdcPairProgress *progress,
                    bool can_pair);

static GtkWidget *devices_label(const char *text)
{
    GtkWidget *label = gtk_label_new(text);

    gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
    return label;
}

static GtkWidget *devices_note(const char *text)
{
    GtkWidget *label = devices_label(text);

    gtk_label_set_wrap(GTK_LABEL(label), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(label), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_max_width_chars(GTK_LABEL(label), 58);
    gtk_widget_add_css_class(label, "td-hint");
    return label;
}

static GtkWidget *devices_heading(const char *text)
{
    GtkWidget *label = devices_label(text);

    gtk_widget_add_css_class(label, "td-section-title");
    gtk_widget_set_hexpand(label, TRUE);
    return label;
}

static GtkWidget *devices_button(const char *text)
{
    GtkWidget *button = gtk_button_new_with_label(text);

    gtk_widget_set_valign(button, GTK_ALIGN_CENTER);
    return button;
}

static GtkWidget *devices_entry(const char *label, const char *placeholder)
{
    GtkWidget *entry = gtk_entry_new();

    gtk_entry_set_placeholder_text(GTK_ENTRY(entry), placeholder);
    gtk_widget_set_hexpand(entry, TRUE);
    gtk_editable_set_width_chars(GTK_EDITABLE(entry), 16);
    tdc_ui_set_accessible_name(entry, label);
    return entry;
}

static void devices_separator(GtkWidget *box)
{
    gtk_box_append(GTK_BOX(box),
                   gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
}

static TdcError devices_dispatch(TdcUiApp *app, TdcCommand *cmd)
{
    TdcError error;

    if (app->syncing || app->closing) {
        return TDC_ERR_INVALID_STATE;
    }

    cmd->issued_at_us = (uint64_t)g_get_monotonic_time();
    error = tdc_ui_dispatch(app, cmd);

    if (error != TDC_OK) {
        tdc_ui_notice(app, tdc_ui_error_label(error), TDC_TONE_ERROR);
    }
    return error;
}

static void devices_refresh(GtkButton *button, gpointer data)
{
    TdcUiApp *app = data;
    TdcCommand cmd = {0};

    cmd.kind = (TdcCommandKind)GPOINTER_TO_UINT(
        g_object_get_data(G_OBJECT(button), "td-command"));
    (void)devices_dispatch(app, &cmd);
}

static GtkWidget *devices_refresh_button(TdcUiApp *app,
                                         const char *label,
                                         TdcCommandKind kind)
{
    GtkWidget *button = devices_button(label);

    g_object_set_data(G_OBJECT(button), "td-command",
                      GUINT_TO_POINTER((guint)kind));
    g_signal_connect(button, "clicked", G_CALLBACK(devices_refresh), app);
    return button;
}

static bool pairing_active(TdcPairStage stage)
{
    switch (stage) {
    case TDC_PAIR_WAITING_FOR_SERVICE:
    case TDC_PAIR_PAIRING:
    case TDC_PAIR_CHECKING_AUTO_CONNECT:
    case TDC_PAIR_CHOOSING_ENDPOINT:
    case TDC_PAIR_CONNECTING:
    case TDC_PAIR_WAITING_FOR_AUTHORIZATION:
        return true;
    default:
        return false;
    }
}

static const char *pairing_text(TdcPairStage stage)
{
    switch (stage) {
    case TDC_PAIR_WAITING_FOR_SERVICE:
        return "Waiting for your phone…";
    case TDC_PAIR_PAIRING:
        return "Pairing…";
    case TDC_PAIR_CHECKING_AUTO_CONNECT:
        return "Paired successfully. Finding the connection service…";
    case TDC_PAIR_CHOOSING_ENDPOINT:
        return "Paired successfully. Choose the connection endpoint "
               "for this phone.";
    case TDC_PAIR_CONNECTING:
        return "Connecting…";
    case TDC_PAIR_WAITING_FOR_AUTHORIZATION:
        return "Waiting for Android authorization…";
    case TDC_PAIR_COMPLETED:
        return "Connected and authorized.";
    case TDC_PAIR_FAILED:
        return "Wireless connection failed.";
    case TDC_PAIR_CANCELED:
        return "Connection canceled.";
    case TDC_PAIR_EXPIRED:
        return "Pairing expired.";
    default:
        return "";
    }
}

static void pairing_cancel(TdcUiApp *app, TdcPairToken token)
{
    TdcCommand cmd = {0};

    if (token.pair_op_rev == TDC_REVISION_NONE) {
        return;
    }

    cmd.kind = TDC_CMD_CANCEL_PAIRING;
    cmd.data.cancel_pair = token;
    (void)devices_dispatch(app, &cmd);
}

static TdcEndpointTarget discovered_target(TdcGeneration generation,
                                            TdcEndpointId id)
{
    TdcEndpointTarget target = {0};

    target.kind = TDC_TARGET_DISCOVERED;
    target.value.discovered.discovery_gen = generation;
    target.value.discovered.endpoint_id = id;
    return target;
}

static TdcError validate_discovered(TdcUiApp *app,
                                    TdcDiscoveredEndpoint target,
                                    TdcMdnsServiceType type)
{
    const TdcStateSnapshot *snap = tdc_controller_snapshot(app->controller);
    TdcEndpoint endpoint = {0};

    return tdc_discovery_resolve(&snap->discovery, target, type,
                                 (uint64_t)g_get_monotonic_time(),
                                 &endpoint);
}

static char *endpoint_label(const TdcDiscovery *discovery, TdcEndpointId id)
{
    for (size_t i = 0; i < discovery->count; ++i) {
        const TdcMdnsService *service = &discovery->services[i];
        const TdcEndpoint *endpoint = &service->endpoint;
        char *address;

        if (service->endpoint_id != id) {
            continue;
        }

        if (endpoint->family == TDC_ADDRESS_IPV6) {
            if (endpoint->scope_id != 0) {
                address = g_strdup_printf("[%s%%%u]:%u", endpoint->host,
                                           (unsigned)endpoint->scope_id,
                                           (unsigned)endpoint->port);
            } else {
                address = g_strdup_printf("[%s]:%u", endpoint->host,
                                           (unsigned)endpoint->port);
            }
        } else {
            address = g_strdup_printf("%s:%u", endpoint->host,
                                       (unsigned)endpoint->port);
        }

        if (endpoint->ifindex != 0) {
            char *label = g_strdup_printf("%s · interface %u", address,
                                           (unsigned)endpoint->ifindex);

            g_free(address);
            return label;
        }
        return address;
    }

    return g_strdup_printf("Unavailable endpoint #%" G_GUINT64_FORMAT,
                           (guint64)id);
}

static GtkWidget *endpoint_picker_new(EndpointPicker *picker)
{
    GtkStringList *model = gtk_string_list_new(NULL);

    picker->drop = gtk_drop_down_new(G_LIST_MODEL(model), NULL);
    tdc_ui_dropdown_set_ellipsized(GTK_DROP_DOWN(picker->drop), 28);
    gtk_widget_set_hexpand(picker->drop, TRUE);
    tdc_ui_set_accessible_name(picker->drop, "Choose a wireless endpoint");
    return picker->drop;
}

static TdcEndpointId endpoint_picker_selected(const EndpointPicker *picker)
{
    guint selected = gtk_drop_down_get_selected(GTK_DROP_DOWN(picker->drop));

    if (selected == GTK_INVALID_LIST_POSITION || selected == 0
        || (size_t)selected > picker->count) {
        return TDC_ENDPOINT_ID_NONE;
    }
    return picker->ids[selected - 1u];
}

static void endpoint_picker_sync(EndpointPicker *picker,
                                 const TdcEndpointSet *set,
                                 const TdcDiscovery *discovery)
{
    GtkStringList *model = GTK_STRING_LIST(
        gtk_drop_down_get_model(GTK_DROP_DOWN(picker->drop)));
    TdcEndpointId previous = endpoint_picker_selected(picker);
    guint selected = 0;
    bool changed = picker->count != set->count
        || picker->generation != discovery->discovery_gen;

    if (!changed) {
        for (size_t i = 0; i < set->count; ++i) {
            if (picker->ids[i] != set->ids[i]) {
                changed = true;
                break;
            }
        }
    }

    if (!changed && g_list_model_get_n_items(G_LIST_MODEL(model)) != 0) {
        return;
    }

    gtk_string_list_splice(model, 0,
                           g_list_model_get_n_items(G_LIST_MODEL(model)),
                           NULL);
    gtk_string_list_append(model, "Choose an endpoint…");

    picker->generation = discovery->discovery_gen;
    picker->count = set->count;
    for (size_t i = 0; i < set->count; ++i) {
        char *text = endpoint_label(discovery, set->ids[i]);

        picker->ids[i] = set->ids[i];
        gtk_string_list_append(model, text);
        if (previous != TDC_ENDPOINT_ID_NONE && previous == set->ids[i]) {
            selected = (guint)i + 1u;
        }
        g_free(text);
    }

    gtk_drop_down_set_selected(GTK_DROP_DOWN(picker->drop), selected);
}

static void qr_clear_image(QrSession *qr)
{
    tdc_ui_qr_widget_clear(qr->image);
    gtk_widget_set_visible(qr->image, FALSE);
    gtk_widget_set_visible(GTK_WIDGET(qr->countdown), FALSE);
    qr->showing_image = false;
}

static void qr_stop_timer(QrSession *qr)
{
    if (qr->timer != 0) {
        g_source_remove(qr->timer);
        qr->timer = 0;
    }
}

static void qr_finish(QrSession *qr)
{
    qr_stop_timer(qr);
    qr_clear_image(qr);
    qr->active = false;
    qr->token = (TdcPairToken){0};
    qr->expires_at = 0;
}

static void qr_cancel_owned(QrSession *qr)
{
    TdcPairToken token = qr->token;
    bool owned = qr->active;

    qr_finish(qr);
    if (owned && !qr->app->syncing && !qr->app->closing) {
        TdcPairProgress current =
            tdc_controller_snapshot(qr->app->controller)->pairing;

        if (current.method == TDC_PAIR_QR
            && current.token.pair_op_rev == token.pair_op_rev
            && pairing_active(current.stage)) {
            pairing_cancel(qr->app, current.token);
        }
    }
}

static void qr_destroy(gpointer data)
{
    QrSession *qr = data;

    qr_stop_timer(qr);
    g_free(qr);
}

static void qr_show_error(QrSession *qr, const char *text)
{
    qr_finish(qr);
    gtk_label_set_text(qr->status, text);
    tdc_ui_set_tone(GTK_WIDGET(qr->status), TDC_TONE_WARNING);
    gtk_widget_set_visible(qr->regenerate, TRUE);
    gtk_button_set_label(GTK_BUTTON(qr->cancel), "Close");
}

static void qr_update_countdown(QrSession *qr, uint64_t now)
{
    uint64_t remaining = qr->expires_at > now ? qr->expires_at - now : 0;
    unsigned seconds = (unsigned)((remaining + UINT64_C(999999))
                                  / UINT64_C(1000000));
    char *text = g_strdup_printf("Expires in %02u:%02u",
                                 seconds / 60u, seconds % 60u);

    gtk_label_set_text(qr->countdown, text);
    gtk_widget_set_visible(GTK_WIDGET(qr->countdown), TRUE);
    g_free(text);
}

static gboolean qr_timer_tick(gpointer data)
{
    QrSession *qr = data;
    uint64_t now = (uint64_t)g_get_monotonic_time();

    if (!qr->active || !qr->showing_image || qr->app->closing) {
        qr->timer = 0;
        return G_SOURCE_REMOVE;
    }

    if (now >= qr->expires_at) {
        qr->timer = 0;
        if (qr->app->syncing) {
            qr->timer = g_timeout_add(100, qr_timer_tick, qr);
            return G_SOURCE_REMOVE;
        }
        qr_cancel_owned(qr);
        qr_show_error(qr, "QR code expired. Generate a new QR code.");
        gtk_widget_set_sensitive(
            qr->regenerate,
            tdc_controller_presentation(qr->app->controller).can_pair);
        return G_SOURCE_REMOVE;
    }

    qr_update_countdown(qr, now);
    return G_SOURCE_CONTINUE;
}

static void qr_start(QrSession *qr)
{
    TdcCommand cmd = {0};
    TdcPairingSecret *secret = NULL;
    TdcPairProgress progress;
    TdcError error;
    uint64_t now;

    if (qr->app->syncing || qr->app->closing
        || qr->starting || qr->active) {
        return;
    }

    qr_finish(qr);
    if (!tdc_controller_presentation(qr->app->controller).can_pair) {
        qr_show_error(qr, "Wireless pairing is currently unavailable. "
                          "Check ADB and try six-digit pairing.");
        gtk_widget_set_sensitive(qr->regenerate, FALSE);
        return;
    }

    qr->starting = true;
    gtk_widget_set_visible(qr->regenerate, FALSE);
    gtk_button_set_label(GTK_BUTTON(qr->cancel), "Cancel");
    gtk_label_set_text(qr->status, "Preparing QR pairing…");
    tdc_ui_set_tone(GTK_WIDGET(qr->status), TDC_TONE_INFO);

    /*
     * Encode into a hidden widget. The credentials become visible only
     * after the controller accepts the matching service subscription.
     */
    cmd.kind = TDC_CMD_PAIR_AND_CONNECT;
    cmd.data.pair.method = TDC_PAIR_QR;
    cmd.data.pair.pairing.kind = TDC_TARGET_NONE;
    cmd.data.pair.connect.kind = TDC_TARGET_NONE;
    cmd.data.pair.secret = &secret;

    error = tdc_pairing_secret_create_qr(cmd.data.pair.qr_instance,
                                         tdc_ui_qr_consume_payload,
                                         qr->image, &secret);
    now = (uint64_t)g_get_monotonic_time();

    if (error == TDC_OK) {
        error = devices_dispatch(qr->app, &cmd);
    }

    if (secret != NULL) {
        tdc_pairing_secret_scrub(secret);
        secret = NULL;
    }

    qr->starting = false;

    if (error != TDC_OK) {
        if (error == TDC_ERR_UNSUPPORTED) {
            qr_show_error(qr, "This ADB installation cannot pair with QR. "
                              "Use a six-digit pairing code.");
        } else {
            qr_show_error(qr, tdc_ui_error_label(error));
        }
        return;
    }

    progress = tdc_controller_snapshot(qr->app->controller)->pairing;
    if (progress.method != TDC_PAIR_QR
        || progress.token.pair_op_rev == TDC_REVISION_NONE) {
        qr_show_error(qr, "QR pairing could not be started. "
                          "Use a six-digit pairing code.");
        return;
    }

    qr->active = true;
    qr->token = progress.token;
    qr->expires_at = now + TDC_QR_TTL_US;
    qr_sync(qr, &progress, true);
}

static void qr_mapped(GtkWidget *widget, gpointer data)
{
    QrSession *qr = data;

    (void)widget;

    if (!qr->app->syncing && !qr->app->closing) {
        qr_start(qr);
    }
}

static void qr_unmapped(GtkWidget *widget, gpointer data)
{
    QrSession *qr = data;

    (void)widget;

    if (qr->active && !qr->app->syncing && !qr->app->closing) {
        qr_cancel_owned(qr);
    } else {
        qr_finish(qr);
    }
}

static void qr_clicked_cancel(GtkButton *button, gpointer data)
{
    QrSession *qr = data;

    (void)button;

    if (qr->app->syncing || qr->app->closing) {
        return;
    }
    qr_cancel_owned(qr);
    gtk_popover_popdown(qr->popover);
}

static void qr_clicked_regenerate(GtkButton *button, gpointer data)
{
    QrSession *qr = data;

    (void)button;
    qr_start(qr);
}

static QrSession *qr_new(TdcUiApp *app)
{
    QrSession *qr = g_new0(QrSession, 1);
    GtkWidget *popover = gtk_popover_new();
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *instructions;

    qr->app = app;
    qr->button = gtk_menu_button_new();
    qr->popover = GTK_POPOVER(popover);
    qr->image = tdc_ui_qr_widget_new();
    qr->status = GTK_LABEL(devices_note(""));
    qr->countdown = GTK_LABEL(devices_label(""));
    qr->regenerate = devices_button("Generate new QR");
    qr->cancel = devices_button("Cancel");

    g_object_set_data_full(G_OBJECT(popover), "td-qr-session",
                           qr, qr_destroy);

    gtk_menu_button_set_label(GTK_MENU_BUTTON(qr->button), "Pair with QR");
    gtk_widget_set_valign(qr->button, GTK_ALIGN_CENTER);
    tdc_ui_set_accessible_name(qr->button, "Pair with QR");
    gtk_widget_add_css_class(popover, "td-pair-popover");
    gtk_widget_add_css_class(GTK_WIDGET(qr->countdown), "td-countdown");
    gtk_widget_set_size_request(box, 276, -1);

    instructions = devices_note(
        "On your phone, open Settings → Developer options → Wireless "
        "debugging → Pair device with QR code (do not use the regular "
        "Camera app).");
    gtk_label_set_max_width_chars(GTK_LABEL(instructions), 36);
    gtk_label_set_max_width_chars(qr->status, 36);
    gtk_widget_set_halign(qr->image, GTK_ALIGN_CENTER);
    gtk_widget_set_visible(qr->image, FALSE);
    gtk_widget_set_visible(qr->regenerate, FALSE);
    gtk_widget_set_visible(GTK_WIDGET(qr->countdown), FALSE);

    gtk_box_append(GTK_BOX(box), devices_heading("Pair with QR"));
    gtk_box_append(GTK_BOX(box), instructions);
    gtk_box_append(GTK_BOX(box), qr->image);
    gtk_box_append(GTK_BOX(box), GTK_WIDGET(qr->status));
    gtk_box_append(GTK_BOX(box), GTK_WIDGET(qr->countdown));
    gtk_box_append(GTK_BOX(actions), qr->regenerate);
    gtk_widget_set_hexpand(qr->cancel, TRUE);
    gtk_widget_set_halign(qr->cancel, GTK_ALIGN_END);
    gtk_box_append(GTK_BOX(actions), qr->cancel);
    gtk_box_append(GTK_BOX(box), actions);
    gtk_popover_set_child(qr->popover, box);
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(qr->button), popover);

    /* Connect after so wireless_qr_opened() clears inline/manual forms first. */
    g_signal_connect_after(popover, "map", G_CALLBACK(qr_mapped), qr);
    g_signal_connect(popover, "unmap", G_CALLBACK(qr_unmapped), qr);
    g_signal_connect(qr->cancel, "clicked",
                     G_CALLBACK(qr_clicked_cancel), qr);
    g_signal_connect(qr->regenerate, "clicked",
                     G_CALLBACK(qr_clicked_regenerate), qr);
    return qr;
}

static void qr_sync(QrSession *qr, const TdcPairProgress *progress,
                    bool can_pair)
{
    bool visible = gtk_widget_get_visible(GTK_WIDGET(qr->popover));

    gtk_widget_set_sensitive(qr->button,
                             can_pair || visible || qr->starting || qr->active);
    gtk_widget_set_tooltip_text(
        qr->button, can_pair
            ? "Pair using Android Wireless debugging"
            : "QR pairing requires compatible ADB and an available "
              "pairing operation.");
    gtk_widget_set_sensitive(qr->regenerate, can_pair);

    if (qr->starting || !qr->active) {
        return;
    }

    if (progress->method != TDC_PAIR_QR
        || progress->token.pair_op_rev != qr->token.pair_op_rev) {
        qr_finish(qr);
        gtk_popover_popdown(qr->popover);
        return;
    }

    qr->token = progress->token;
    gtk_label_set_text(qr->status, pairing_text(progress->stage));

    if (progress->stage == TDC_PAIR_WAITING_FOR_SERVICE) {
        uint64_t now = (uint64_t)g_get_monotonic_time();

        if (progress->expires_at_us != 0) {
            qr->expires_at = MIN(qr->expires_at, progress->expires_at_us);
        }

        if (now < qr->expires_at) {
            qr->showing_image = true;
            gtk_widget_set_visible(qr->image, TRUE);
            qr_update_countdown(qr, now);
        } else {
            qr_clear_image(qr);
            qr->showing_image = true;
        }

        if (qr->timer == 0) {
            qr->timer = g_timeout_add(250, qr_timer_tick, qr);
        }
        return;
    }

    qr_stop_timer(qr);
    qr_clear_image(qr);

    switch (progress->stage) {
    case TDC_PAIR_COMPLETED:
    case TDC_PAIR_CHOOSING_ENDPOINT:
    case TDC_PAIR_CANCELED:
    case TDC_PAIR_IDLE:
        qr_finish(qr);
        gtk_popover_popdown(qr->popover);
        break;

    case TDC_PAIR_EXPIRED:
        qr_show_error(qr, "QR code expired. Generate a new QR code.");
        break;

    case TDC_PAIR_FAILED:
        qr_show_error(qr, progress->error != TDC_OK
                         ? tdc_ui_error_label(progress->error)
                         : "QR pairing failed. Try six-digit pairing.");
        break;

    default:
        break;
    }
}

static bool code_valid(const char *text)
{
    if (text == NULL || strlen(text) != TDC_PAIR_CODE_MAX - 1u) {
        return false;
    }

    for (size_t i = 0; i < TDC_PAIR_CODE_MAX - 1u; ++i) {
        if (text[i] < '0' || text[i] > '9') {
            return false;
        }
    }
    return true;
}

static void code_filter(GtkEditable *editable, const char *text,
                        int length, int *position, gpointer data)
{
    PairForm *form = data;
    size_t bytes;
    size_t current;

    (void)position;

    if (form->owner->app->syncing) {
        return;
    }

    bytes = length < 0 ? strlen(text) : (size_t)length;
    current = strlen(gtk_editable_get_text(editable));

    if (bytes > TDC_PAIR_CODE_MAX - 1u
        || current > TDC_PAIR_CODE_MAX - 1u - bytes) {
        g_signal_stop_emission_by_name(editable, "insert-text");
        return;
    }

    for (size_t i = 0; i < bytes; ++i) {
        if (text[i] < '0' || text[i] > '9') {
            g_signal_stop_emission_by_name(editable, "insert-text");
            return;
        }
    }
}

static void code_block_copy(GtkWidget *widget, gpointer data)
{
    (void)data;
    g_signal_stop_emission_by_name(widget, "copy-clipboard");
}

static void code_block_cut(GtkWidget *widget, gpointer data)
{
    (void)data;
    g_signal_stop_emission_by_name(widget, "cut-clipboard");
}

static void code_clear(PairForm *form)
{
    if (gtk_editable_get_text(GTK_EDITABLE(form->entry))[0] != '\0') {
        gtk_editable_set_text(GTK_EDITABLE(form->entry), "");
    }
    gtk_widget_set_sensitive(form->submit, FALSE);
}

static void wireless_close_inline(Wireless *wireless)
{
    wireless->editing = TDC_NEARBY_ID_NONE;
    wireless->editing_endpoint = TDC_ENDPOINT_ID_NONE;
    code_clear(&wireless->inline_form);
    gtk_widget_set_visible(wireless->inline_form.box, FALSE);
}

static void pair_cancel_entry(PairForm *form)
{
    Wireless *wireless = form->owner;

    if (wireless->app->syncing || wireless->app->closing) {
        return;
    }

    if (form->manual) {
        code_clear(form);
        gtk_widget_set_visible(wireless->manual_error, FALSE);
        gtk_widget_grab_focus(wireless->pair_address);
    } else {
        TdcNearbyId id = wireless->editing;

        wireless_close_inline(wireless);
        for (size_t i = 0; i < TDC_MAX_NEARBY; ++i) {
            if (wireless->rows[i].id == id
                && wireless->rows[i].action != NULL) {
                gtk_widget_grab_focus(wireless->rows[i].action);
                break;
            }
        }
    }
}

static gboolean code_key_pressed(GtkEventControllerKey *controller,
                                 guint keyval, guint keycode,
                                 GdkModifierType state, gpointer data)
{
    PairForm *form = data;

    (void)controller;
    (void)keycode;
    (void)state;

    if (keyval == GDK_KEY_Escape
        && !form->owner->app->syncing && !form->owner->app->closing) {
        pair_cancel_entry(form);
        return TRUE;
    }
    return FALSE;
}

static TdcError manual_endpoint(GtkWidget *entry,
                                bool optional,
                                TdcEndpointTarget *target)
{
    const char *text = gtk_editable_get_text(GTK_EDITABLE(entry));
    TdcError error;

    *target = (TdcEndpointTarget){0};
    if (text[0] == '\0') {
        return optional ? TDC_OK : TDC_ERR_INVALID_ARGUMENT;
    }

    error = tdc_adb_parse_endpoint(text, strlen(text), &target->value.manual);
    if (error == TDC_OK) {
        target->kind = TDC_TARGET_MANUAL;
    }
    return error;
}

static bool manual_address_valid(GtkWidget *entry, bool optional)
{
    TdcEndpointTarget target;

    return manual_endpoint(entry, optional, &target) == TDC_OK;
}

static NearbyRow *nearby_find(Wireless *wireless, TdcNearbyId id)
{
    if (id == TDC_NEARBY_ID_NONE) {
        return NULL;
    }

    for (size_t i = 0; i < TDC_MAX_NEARBY; ++i) {
        if (wireless->rows[i].id == id) {
            return &wireless->rows[i];
        }
    }
    return NULL;
}

static void wireless_validate(Wireless *wireless)
{
    bool direct = manual_address_valid(wireless->connect_address, false);
    bool pair = manual_address_valid(wireless->pair_address, false);
    bool post = manual_address_valid(wireless->post_pair_address, true);
    bool manual_code = code_valid(gtk_editable_get_text(
        GTK_EDITABLE(wireless->manual_form.entry)));
    bool inline_code = code_valid(gtk_editable_get_text(
        GTK_EDITABLE(wireless->inline_form.entry)));

    gtk_widget_set_sensitive(wireless->manual_connect,
                             wireless->can_connect && direct);
    gtk_widget_set_sensitive(wireless->manual_form.submit,
                             wireless->can_pair && pair && post && manual_code);
    gtk_widget_set_sensitive(wireless->inline_form.submit,
                             wireless->can_pair && inline_code
                             && wireless->editing != TDC_NEARBY_ID_NONE
                             && wireless->editing_endpoint
                                != TDC_ENDPOINT_ID_NONE);
}

static void wireless_changed(GtkEditable *editable, gpointer data)
{
    Wireless *wireless = data;

    if (wireless->app->syncing || wireless->app->closing) {
        return;
    }

    if (GTK_WIDGET(editable) == wireless->manual_form.entry
        && gtk_editable_get_text(editable)[0] != '\0') {
        wireless_close_inline(wireless);
    }

    if (GTK_WIDGET(editable) == wireless->connect_address
        || GTK_WIDGET(editable) == wireless->pair_address
        || GTK_WIDGET(editable) == wireless->post_pair_address) {
        GtkWidget *fields[3] = {
            wireless->connect_address,
            wireless->pair_address,
            wireless->post_pair_address
        };
        bool any_invalid = false;

        for (size_t i = 0; i < G_N_ELEMENTS(fields); ++i) {
            bool optional = (i == 2u);
            const char *txt = gtk_editable_get_text(GTK_EDITABLE(fields[i]));
            bool nonempty = txt[0] != '\0';
            bool valid = manual_address_valid(fields[i], optional);

            if (!valid && nonempty) {
                gtk_widget_add_css_class(fields[i], "error");
                any_invalid = true;
            } else {
                gtk_widget_remove_css_class(fields[i], "error");
            }
        }

        gtk_widget_set_visible(wireless->manual_error, any_invalid);
    }

    wireless_validate(wireless);
}

static void pair_submit(PairForm *form)
{
    Wireless *wireless = form->owner;
    TdcUiApp *app = wireless->app;
    TdcCommand cmd = {0};
    TdcPairingSecret *secret = NULL;
    char code[TDC_PAIR_CODE_MAX] = {0};
    const char *text;
    TdcError error;

    if (app->syncing || app->closing || !wireless->can_pair) {
        return;
    }

    text = gtk_editable_get_text(GTK_EDITABLE(form->entry));
    if (!code_valid(text)) {
        return;
    }

    cmd.kind = TDC_CMD_PAIR_AND_CONNECT;
    cmd.data.pair.method = TDC_PAIR_CODE;
    cmd.data.pair.secret = &secret;

    if (form->manual) {
        error = manual_endpoint(wireless->pair_address, false,
                                &cmd.data.pair.pairing);
        if (error == TDC_OK) {
            error = manual_endpoint(wireless->post_pair_address, true,
                                    &cmd.data.pair.connect);
        }
        if (error != TDC_OK) {
            code_clear(form);
            gtk_widget_set_visible(wireless->manual_error, TRUE);
            return;
        }
    } else {
        NearbyRow *row = nearby_find(wireless, wireless->editing);

        if (row == NULL || !row->pairing
            || wireless->editing_endpoint == TDC_ENDPOINT_ID_NONE) {
            wireless_close_inline(wireless);
            tdc_ui_notice(app, "The pairing service is no longer available.",
                          TDC_TONE_WARNING);
            return;
        }

        cmd.data.pair.nearby_id = row->id;
        cmd.data.pair.pairing = discovered_target(
            row->generation, wireless->editing_endpoint);
        error = validate_discovered(app,
                                     cmd.data.pair.pairing.value.discovered,
                                     TDC_MDNS_SERVICE_PAIRING);
        if (error != TDC_OK) {
            wireless_close_inline(wireless);
            tdc_ui_notice(app, tdc_ui_error_label(error), TDC_TONE_WARNING);
            return;
        }

        if (!row->ambiguous_connect
            && row->connect_id != TDC_ENDPOINT_ID_NONE) {
            TdcEndpointTarget target = discovered_target(
                row->generation, row->connect_id);

            if (validate_discovered(app, target.value.discovered,
                                    TDC_MDNS_SERVICE_CONNECT) == TDC_OK) {
                cmd.data.pair.connect = target;
            }
        }
    }

    memcpy(code, text, TDC_PAIR_CODE_MAX - 1u);
    code_clear(form);
    error = tdc_pairing_secret_from_code(code, &secret);

    if (error != TDC_OK) {
        if (secret != NULL) {
            tdc_pairing_secret_scrub(secret);
        }
        tdc_ui_notice(app, tdc_ui_error_label(error), TDC_TONE_ERROR);
        return;
    }

    if (!form->manual) {
        wireless_close_inline(wireless);
    }

    error = devices_dispatch(app, &cmd);

    if (secret != NULL) {
        tdc_pairing_secret_scrub(secret);
        secret = NULL;
    }

    if (error == TDC_OK && form->manual) {
        gtk_widget_set_visible(wireless->manual_error, FALSE);
    }
}

static void pair_clicked_submit(GtkButton *button, gpointer data)
{
    (void)button;
    pair_submit(data);
}

static void pair_entry_activate(GtkEntry *entry, gpointer data)
{
    PairForm *form = data;

    (void)entry;

    if (gtk_widget_get_sensitive(form->submit)) {
        pair_submit(form);
    }
}

static void pair_clicked_cancel(GtkButton *button, gpointer data)
{
    (void)button;
    pair_cancel_entry(data);
}

static void pair_form_init(PairForm *form, Wireless *wireless, bool manual)
{
    GtkWidget *line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkEventController *keys = gtk_event_controller_key_new();
    GtkEditable *delegate;

    form->owner = wireless;
    form->manual = manual;
    form->box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
    form->entry = devices_entry("Six-digit pairing code", "000000");
    form->submit = devices_button("Pair & Connect");
    form->cancel = devices_button("Cancel");

    gtk_entry_set_visibility(GTK_ENTRY(form->entry), FALSE);
    gtk_entry_set_invisible_char(GTK_ENTRY(form->entry), 0x2022);
    gtk_entry_set_input_purpose(GTK_ENTRY(form->entry), GTK_INPUT_PURPOSE_PIN);
    gtk_entry_set_input_hints(GTK_ENTRY(form->entry),
                              GTK_INPUT_HINT_PRIVATE
                              | GTK_INPUT_HINT_NO_SPELLCHECK
                              | GTK_INPUT_HINT_NO_EMOJI);
    gtk_editable_set_enable_undo(GTK_EDITABLE(form->entry), FALSE);
    gtk_editable_set_width_chars(GTK_EDITABLE(form->entry), 8);
    gtk_editable_set_max_width_chars(GTK_EDITABLE(form->entry), 10);
    gtk_widget_set_hexpand(form->entry, FALSE);
    gtk_widget_set_halign(form->entry, GTK_ALIGN_START);

    delegate = gtk_editable_get_delegate(GTK_EDITABLE(form->entry));
    if (delegate == NULL) {
        delegate = GTK_EDITABLE(form->entry);
    }

    g_signal_connect(delegate, "insert-text", G_CALLBACK(code_filter), form);
    if (g_signal_lookup("copy-clipboard", G_OBJECT_TYPE(delegate)) != 0) {
        g_signal_connect(delegate, "copy-clipboard",
                         G_CALLBACK(code_block_copy), NULL);
    }
    if (g_signal_lookup("cut-clipboard", G_OBJECT_TYPE(delegate)) != 0) {
        g_signal_connect(delegate, "cut-clipboard",
                         G_CALLBACK(code_block_cut), NULL);
    }

    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect(keys, "key-pressed", G_CALLBACK(code_key_pressed), form);
    gtk_widget_add_controller(form->entry, keys);

    gtk_box_append(GTK_BOX(form->box), devices_label("Pairing code"));
    gtk_box_append(GTK_BOX(line), form->entry);
    gtk_box_append(GTK_BOX(line), form->submit);
    gtk_box_append(GTK_BOX(line), form->cancel);
    gtk_box_append(GTK_BOX(form->box), line);
    gtk_box_append(GTK_BOX(form->box),
                   devices_note("Enter the six-digit code shown on your phone."));
    gtk_widget_set_sensitive(form->submit, FALSE);

    g_signal_connect(form->entry, "changed",
                     G_CALLBACK(wireless_changed), wireless);
    g_signal_connect(form->entry, "activate",
                     G_CALLBACK(pair_entry_activate), form);
    g_signal_connect(form->submit, "clicked",
                     G_CALLBACK(pair_clicked_submit), form);
    g_signal_connect(form->cancel, "clicked",
                     G_CALLBACK(pair_clicked_cancel), form);
}

static void manual_connect_submit(Wireless *wireless)
{
    TdcCommand cmd = {0};
    TdcError error;

    if (wireless->app->syncing || wireless->app->closing
        || !wireless->can_connect) {
        return;
    }

    cmd.kind = TDC_CMD_CONNECT;
    error = manual_endpoint(wireless->connect_address, false,
                            &cmd.data.connect.target);
    if (error != TDC_OK) {
        gtk_widget_set_visible(wireless->manual_error, TRUE);
        gtk_widget_grab_focus(wireless->connect_address);
        return;
    }

    code_clear(&wireless->manual_form);
    wireless_close_inline(wireless);
    gtk_widget_set_visible(wireless->manual_error, FALSE);
    (void)devices_dispatch(wireless->app, &cmd);
}

static void manual_connect_clicked(GtkButton *button, gpointer data)
{
    (void)button;
    manual_connect_submit(data);
}

static void manual_connect_activate(GtkEntry *entry, gpointer data)
{
    (void)entry;
    manual_connect_submit(data);
}

static void manual_expanded(GObject *object, GParamSpec *spec, gpointer data)
{
    Wireless *wireless = data;

    (void)spec;

    if (wireless->app->syncing || wireless->app->closing) {
        return;
    }

    if (gtk_expander_get_expanded(GTK_EXPANDER(object))) {
        wireless_close_inline(wireless);
    } else {
        code_clear(&wireless->manual_form);
    }
}

static GtkWidget *manual_new(Wireless *wireless)
{
    GtkWidget *expander = gtk_expander_new("Manual IP:port");
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    GtkWidget *direct = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);

    wireless->manual = expander;
    wireless->connect_address = devices_entry(
        "Connection address", "192.168.1.42:40517");
    wireless->pair_address = devices_entry(
        "Pairing address", "192.168.1.42:37123");
    wireless->post_pair_address = devices_entry(
        "Optional connection address", "Connection address (optional)");
    wireless->manual_connect = devices_button("Connect");
    wireless->manual_error = devices_note(
        "Enter a hostname or IP address and a numeric port. "
        "Enclose IPv6 addresses in brackets.");

    tdc_ui_set_tone(wireless->manual_error, TDC_TONE_WARNING);
    gtk_widget_set_visible(wireless->manual_error, FALSE);
    gtk_widget_set_margin_top(box, 10);
    gtk_widget_set_margin_start(box, 8);

    gtk_box_append(GTK_BOX(box), devices_heading("Connect to a paired phone"));
    gtk_box_append(GTK_BOX(box), devices_label("Connection address"));
    gtk_box_append(GTK_BOX(direct), wireless->connect_address);
    gtk_box_append(GTK_BOX(direct), wireless->manual_connect);
    gtk_box_append(GTK_BOX(box), direct);
    devices_separator(box);

    gtk_box_append(GTK_BOX(box), devices_heading("Pair a new phone"));
    gtk_box_append(GTK_BOX(box), devices_label("Pairing address"));
    gtk_box_append(GTK_BOX(box), wireless->pair_address);
    gtk_box_append(GTK_BOX(box), devices_label("Connection address (optional)"));
    gtk_box_append(GTK_BOX(box), wireless->post_pair_address);
    gtk_box_append(GTK_BOX(box),
                   devices_note("Pairing and connection ports can differ. "
                                "Leave the connection address empty to use "
                                "wireless discovery."));

    pair_form_init(&wireless->manual_form, wireless, true);
    gtk_box_append(GTK_BOX(box), wireless->manual_form.box);
    gtk_box_append(GTK_BOX(box), wireless->manual_error);
    gtk_expander_set_child(GTK_EXPANDER(expander), box);
    gtk_expander_set_expanded(GTK_EXPANDER(expander), FALSE);

    g_signal_connect(wireless->connect_address, "changed",
                     G_CALLBACK(wireless_changed), wireless);
    g_signal_connect(wireless->pair_address, "changed",
                     G_CALLBACK(wireless_changed), wireless);
    g_signal_connect(wireless->post_pair_address, "changed",
                     G_CALLBACK(wireless_changed), wireless);
    g_signal_connect(wireless->manual_connect, "clicked",
                     G_CALLBACK(manual_connect_clicked), wireless);
    g_signal_connect(wireless->connect_address, "activate",
                     G_CALLBACK(manual_connect_activate), wireless);
    g_signal_connect(expander, "notify::expanded",
                     G_CALLBACK(manual_expanded), wireless);

    return expander;
}

static TdcEndpointId nearby_target(const NearbyRow *row)
{
    if (gtk_widget_get_visible(row->picker.drop)) {
        return endpoint_picker_selected(&row->picker);
    }

    return row->pairing ? row->pairing_id : row->connect_id;
}

static void nearby_update_sensitive(NearbyRow *row)
{
    Wireless *wireless = row->owner;
    bool allowed = row->pairing
        ? wireless->can_pair : wireless->can_connect;

    gtk_widget_set_sensitive(row->action,
                             allowed
                             && nearby_target(row) != TDC_ENDPOINT_ID_NONE);
}

static void nearby_picker_changed(GObject *object, GParamSpec *spec,
                                  gpointer data)
{
    NearbyRow *row = data;

    (void)object;
    (void)spec;

    if (row->owner->app->syncing || row->owner->app->closing) {
        return;
    }

    if (row->owner->editing == row->id) {
        wireless_close_inline(row->owner);
    }
    nearby_update_sensitive(row);
}

static void nearby_clicked(GtkButton *button, gpointer data)
{
    NearbyRow *row = data;
    Wireless *wireless = row->owner;
    TdcUiApp *app = wireless->app;
    TdcEndpointId id;
    TdcEndpointTarget target;
    TdcError error;

    (void)button;

    if (app->syncing || app->closing || row->id == TDC_NEARBY_ID_NONE) {
        return;
    }

    id = nearby_target(row);
    if (id == TDC_ENDPOINT_ID_NONE) {
        return;
    }

    target = discovered_target(row->generation, id);
    error = validate_discovered(app, target.value.discovered,
                                 row->pairing
                                     ? TDC_MDNS_SERVICE_PAIRING
                                     : TDC_MDNS_SERVICE_CONNECT);
    if (error != TDC_OK) {
        tdc_ui_notice(app, tdc_ui_error_label(error), TDC_TONE_WARNING);
        return;
    }

    if (row->pairing) {
        if (!wireless->can_pair) {
            return;
        }

        if (wireless->editing != row->id
            || wireless->editing_endpoint != id) {
            wireless_close_inline(wireless);
            code_clear(&wireless->manual_form);
            wireless->editing = row->id;
            wireless->editing_endpoint = id;
            gtk_box_reorder_child_after(GTK_BOX(wireless->list),
                                        wireless->inline_form.box, row->box);
            gtk_widget_set_visible(wireless->inline_form.box, TRUE);
        }

        gtk_widget_grab_focus(wireless->inline_form.entry);
        wireless_validate(wireless);
    } else if (wireless->can_connect) {
        TdcCommand cmd = {0};

        cmd.kind = TDC_CMD_CONNECT;
        cmd.data.connect.nearby_id = row->id;
        cmd.data.connect.target = target;
        wireless_close_inline(wireless);
        code_clear(&wireless->manual_form);
        (void)devices_dispatch(app, &cmd);
    }
}

static void nearby_build(Wireless *wireless, NearbyRow *row)
{
    GtkWidget *line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *labels = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    GtkWidget *badge = devices_label("Wi-Fi");

    row->owner = wireless;
    row->box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
    row->name = GTK_LABEL(devices_label(""));
    row->state = GTK_LABEL(devices_note(""));
    row->action = devices_button("Connect");

    gtk_widget_add_css_class(row->box, "td-wireless-row");
    gtk_widget_add_css_class(badge, "td-badge");
    gtk_widget_set_valign(badge, GTK_ALIGN_CENTER);
    gtk_widget_set_hexpand(labels, TRUE);
    gtk_label_set_single_line_mode(row->name, TRUE);
    gtk_label_set_ellipsize(row->name, PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(row->name, 30);
    gtk_label_set_max_width_chars(row->state, 30);

    gtk_box_append(GTK_BOX(labels), GTK_WIDGET(row->name));
    gtk_box_append(GTK_BOX(labels), GTK_WIDGET(row->state));
    gtk_box_append(GTK_BOX(line), labels);
    gtk_box_append(GTK_BOX(line), badge);
    gtk_box_append(GTK_BOX(line), row->action);
    gtk_box_append(GTK_BOX(row->box), line);
    gtk_box_append(GTK_BOX(row->box), endpoint_picker_new(&row->picker));
    gtk_widget_set_visible(row->picker.drop, FALSE);
    gtk_box_append(GTK_BOX(wireless->list), row->box);

    g_signal_connect(row->action, "clicked", G_CALLBACK(nearby_clicked), row);
    g_signal_connect(row->picker.drop, "notify::selected",
                     G_CALLBACK(nearby_picker_changed), row);
}

static NearbyRow *nearby_acquire(Wireless *wireless, TdcNearbyId id)
{
    NearbyRow *row = nearby_find(wireless, id);

    if (row != NULL) {
        return row;
    }

    for (size_t i = 0; i < TDC_MAX_NEARBY; ++i) {
        row = &wireless->rows[i];
        if (row->id == TDC_NEARBY_ID_NONE) {
            if (row->box == NULL) {
                nearby_build(wireless, row);
            }
            row->id = id;
            row->picker.count = 0;
            row->picker.generation = 0;
            gtk_drop_down_set_selected(GTK_DROP_DOWN(row->picker.drop),
                                       GTK_INVALID_LIST_POSITION);
            return row;
        }
    }

    return NULL;
}

static bool nearby_present(const TdcNearbyList *list, TdcNearbyId id)
{
    for (size_t i = 0; i < list->count; ++i) {
        if (list->phones[i].nearby_id == id
            && !list->phones[i].already_connected) {
            return true;
        }
    }
    return false;
}

static bool endpoint_set_contains(const TdcEndpointSet *set,
                                  TdcEndpointId id)
{
    for (size_t i = 0; i < set->count; ++i) {
        if (set->ids[i] == id) {
            return true;
        }
    }
    return false;
}

static void nearby_sync(Wireless *wireless, const TdcStateSnapshot *snap)
{
    size_t visible = 0;

    for (size_t i = 0; i < TDC_MAX_NEARBY; ++i) {
        NearbyRow *row = &wireless->rows[i];

        if (row->id != TDC_NEARBY_ID_NONE
            && !nearby_present(&snap->nearby, row->id)) {
            if (wireless->editing == row->id) {
                wireless_close_inline(wireless);
            }
            row->id = TDC_NEARBY_ID_NONE;
            gtk_widget_set_visible(row->box, FALSE);
        }
    }

    for (size_t i = 0; i < snap->nearby.count; ++i) {
        const TdcNearbyPhone *phone = &snap->nearby.phones[i];
        NearbyRow *row;
        const TdcEndpointSet *targets;
        const char *state;
        bool picker;
        bool operation;
        char *action_name;

        if (phone->already_connected
            || phone->nearby_id == TDC_NEARBY_ID_NONE) {
            continue;
        }

        row = nearby_acquire(wireless, phone->nearby_id);
        if (row == NULL) {
            continue;
        }

        ++visible;
        row->generation = snap->nearby.discovery_gen;
        row->pairing = phone->pairing.count != 0;
        row->pairing_id = phone->unique_pairing_id;
        row->connect_id = phone->unique_connect_id;
        row->ambiguous_connect = phone->requires_endpoint_choice
            || phone->correlation == TDC_CORRELATION_AMBIGUOUS
            || phone->connect.count > 1;

        targets = row->pairing ? &phone->pairing : &phone->connect;
        picker = row->pairing
            ? phone->pairing.count > 1
              || (phone->pairing.count != 0
                  && row->pairing_id == TDC_ENDPOINT_ID_NONE)
            : row->ambiguous_connect
              || (phone->connect.count != 0
                  && row->connect_id == TDC_ENDPOINT_ID_NONE);

        if (picker) {
            endpoint_picker_sync(&row->picker, targets, &snap->discovery);
        }
        gtk_widget_set_visible(row->picker.drop, picker);

        if (wireless->editing == row->id
            && (!row->pairing
                || !endpoint_set_contains(&phone->pairing,
                                          wireless->editing_endpoint)
                || nearby_target(row) != wireless->editing_endpoint)) {
            wireless_close_inline(wireless);
        }

        operation = pairing_active(snap->pairing.stage)
            && snap->pairing.nearby_id == row->id;

        if (operation) {
            state = pairing_text(snap->pairing.stage);
        } else if (wireless->editing == row->id) {
            state = "Enter pairing code";
        } else if (picker) {
            state = row->pairing
                ? "Choose the pairing endpoint"
                : "Choose the connection endpoint";
        } else if (row->pairing) {
            state = phone->connect.count != 0
                ? "Ready to pair" : "Pairing available";
        } else if (phone->connect.count != 0) {
            state = "Available";
        } else {
            state = "No longer available";
        }

        gtk_label_set_text(row->name, phone->label[0] != '\0'
                           ? phone->label : "Android phone");
        gtk_label_set_text(row->state, state);
        gtk_button_set_label(GTK_BUTTON(row->action),
                             row->pairing ? "Pair & Connect" : "Connect");
        action_name = g_strdup_printf(
            "%s · %s", row->pairing ? "Pair & Connect" : "Connect",
            phone->label[0] != '\0' ? phone->label : "Android phone");
        tdc_ui_set_accessible_name(row->action, action_name);
        g_free(action_name);

        gtk_widget_set_visible(row->box, TRUE);
        gtk_widget_set_visible(row->action, !operation);
        gtk_widget_set_sensitive(row->picker.drop, !operation);
        nearby_update_sensitive(row);
    }

    gtk_widget_set_visible(wireless->list, visible != 0);
    gtk_widget_set_visible(wireless->empty, visible == 0);
}

static void wireless_cancel_clicked(GtkButton *button, gpointer data)
{
    Wireless *wireless = data;

    (void)button;

    if (wireless->app->syncing || wireless->app->closing) {
        return;
    }

    wireless_close_inline(wireless);
    code_clear(&wireless->manual_form);
    pairing_cancel(wireless->app, wireless->current_token);
}

static void wireless_choice_changed(GObject *object, GParamSpec *spec,
                                    gpointer data)
{
    Wireless *wireless = data;

    (void)object;
    (void)spec;

    if (wireless->app->syncing || wireless->app->closing) {
        return;
    }

    gtk_widget_set_sensitive(
        wireless->choose,
        endpoint_picker_selected(&wireless->choices) != TDC_ENDPOINT_ID_NONE);
}

static void wireless_choose_clicked(GtkButton *button, gpointer data)
{
    Wireless *wireless = data;
    TdcCommand cmd = {0};
    TdcEndpointId id;
    TdcError error;

    (void)button;

    if (wireless->app->syncing || wireless->app->closing) {
        return;
    }

    id = endpoint_picker_selected(&wireless->choices);
    if (id == TDC_ENDPOINT_ID_NONE) {
        return;
    }

    cmd.kind = TDC_CMD_CHOOSE_CONNECT_ENDPOINT;
    cmd.data.connect_choice.pair = wireless->choice_token;
    cmd.data.connect_choice.endpoint.discovery_gen =
        wireless->choices.generation;
    cmd.data.connect_choice.endpoint.endpoint_id = id;

    error = validate_discovered(wireless->app,
                                 cmd.data.connect_choice.endpoint,
                                 TDC_MDNS_SERVICE_CONNECT);
    if (error != TDC_OK) {
        tdc_ui_notice(wireless->app, tdc_ui_error_label(error),
                      TDC_TONE_WARNING);
        return;
    }

    (void)devices_dispatch(wireless->app, &cmd);
}

static void wireless_unmapped(GtkWidget *widget, gpointer data)
{
    Wireless *wireless = data;

    (void)widget;

    wireless_close_inline(wireless);
    code_clear(&wireless->manual_form);
}

static void wireless_qr_opened(GtkWidget *popover, gpointer user_data)
{
    GtkWidget *root = GTK_WIDGET(user_data);
    Wireless *wireless = g_object_get_data(G_OBJECT(root), "td-wireless");

    (void)popover;

    if (wireless != NULL && !wireless->app->syncing && !wireless->app->closing) {
        wireless_close_inline(wireless);
        code_clear(&wireless->manual_form);
    }
}

G_GNUC_INTERNAL GtkWidget *tdc_ui_wireless_new(TdcUiApp *app, GtkBox *actions)
{
    Wireless *wireless = g_new0(Wireless, 1);
    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *progress = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *choice = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *refresh;

    wireless->app = app;
    wireless->root = root;
    wireless->list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    wireless->empty = devices_note(
        "No wireless phones found. Enable Wireless debugging on the same "
        "network (allow mDNS / UDP 5353 in your firewall), or use Manual "
        "IP:port below.");
    wireless->progress = progress;
    wireless->progress_text = GTK_LABEL(devices_note(""));
    wireless->cancel = devices_button("Cancel");
    wireless->choice_box = choice;
    wireless->choose = devices_button("Choose");
    wireless->qr = qr_new(app);

    g_object_set_data_full(G_OBJECT(root), "td-wireless", wireless, g_free);
    gtk_widget_add_css_class(root, "td-wireless");
    gtk_box_append(GTK_BOX(header), devices_heading("Nearby wireless phones"));

    refresh = devices_refresh_button(app, "Refresh",
                                     TDC_CMD_REFRESH_DISCOVERY);
    gtk_button_set_has_frame(GTK_BUTTON(refresh), FALSE);
    gtk_widget_add_css_class(refresh, "flat");
    gtk_widget_add_css_class(refresh, "td-flat-action");
    gtk_widget_set_tooltip_text(refresh, "Refresh wireless discovery");
    tdc_ui_set_accessible_name(refresh, "Refresh wireless discovery");
    gtk_box_append(GTK_BOX(header), refresh);

    if (actions != NULL) {
        gtk_box_append(actions, wireless->qr->button);
    } else {
        gtk_box_append(GTK_BOX(header), wireless->qr->button);
    }

    gtk_box_append(GTK_BOX(root), header);
    gtk_widget_set_hexpand(GTK_WIDGET(wireless->progress_text), TRUE);
    gtk_box_append(GTK_BOX(progress), GTK_WIDGET(wireless->progress_text));
    gtk_box_append(GTK_BOX(progress), wireless->cancel);
    gtk_widget_set_visible(progress, FALSE);
    gtk_box_append(GTK_BOX(root), progress);

    gtk_box_append(GTK_BOX(choice), endpoint_picker_new(&wireless->choices));
    gtk_box_append(GTK_BOX(choice), wireless->choose);
    gtk_widget_set_visible(choice, FALSE);
    gtk_box_append(GTK_BOX(root), choice);

    gtk_box_append(GTK_BOX(root), wireless->list);
    pair_form_init(&wireless->inline_form, wireless, false);
    gtk_widget_set_visible(wireless->inline_form.box, FALSE);
    gtk_widget_set_margin_start(wireless->inline_form.box, 10);
    gtk_box_append(GTK_BOX(wireless->list), wireless->inline_form.box);
    gtk_box_append(GTK_BOX(root), wireless->empty);
    gtk_box_append(GTK_BOX(root), manual_new(wireless));

    g_signal_connect(wireless->cancel, "clicked",
                     G_CALLBACK(wireless_cancel_clicked), wireless);
    g_signal_connect(wireless->choose, "clicked",
                     G_CALLBACK(wireless_choose_clicked), wireless);
    g_signal_connect(wireless->choices.drop, "notify::selected",
                     G_CALLBACK(wireless_choice_changed), wireless);
    g_signal_connect(root, "unmap", G_CALLBACK(wireless_unmapped), wireless);
    g_signal_connect_object(wireless->qr->popover, "map",
                            G_CALLBACK(wireless_qr_opened),
                            G_OBJECT(root), 0);

    wireless_validate(wireless);
    return root;
}

G_GNUC_INTERNAL void tdc_ui_wireless_sync(GtkWidget *widget,
                                          const TdcStateSnapshot *snap,
                                          const TdcPresentation *pres)
{
    Wireless *wireless = g_object_get_data(G_OBJECT(widget), "td-wireless");
    const TdcPairProgress *pair = &snap->pairing;
    bool active = pairing_active(pair->stage);
    bool choosing = pair->stage == TDC_PAIR_CHOOSING_ENDPOINT;
    bool conflict = snap->adb.state == TDC_ADB_GUARD_CONFLICT;
    bool was_syncing;

    if (wireless == NULL) {
        return;
    }

    was_syncing = wireless->app->syncing;
    wireless->app->syncing = true;
    wireless->can_connect = pres->can_connect && !active && !conflict;
    wireless->can_pair = pres->can_pair && !active && !conflict;
    wireless->current_token = pair->token;

    if (active) {
        wireless_close_inline(wireless);
        code_clear(&wireless->manual_form);
    }

    nearby_sync(wireless, snap);
    qr_sync(wireless->qr, pair, wireless->can_pair);

    gtk_widget_set_visible(wireless->progress,
                           active || pair->stage == TDC_PAIR_FAILED
                           || pair->stage == TDC_PAIR_EXPIRED);
    gtk_widget_set_visible(wireless->cancel, active);
    gtk_widget_set_visible(wireless->choice_box, choosing);

    if (pair->stage == TDC_PAIR_FAILED && pair->error != TDC_OK) {
        char *message = g_strdup_printf("%s %s",
                                        pairing_text(pair->stage),
                                        tdc_ui_error_label(pair->error));

        gtk_label_set_text(wireless->progress_text, message);
        g_free(message);
    } else {
        gtk_label_set_text(wireless->progress_text, pairing_text(pair->stage));
    }

    tdc_ui_set_tone(GTK_WIDGET(wireless->progress_text),
                    pair->stage == TDC_PAIR_FAILED ? TDC_TONE_ERROR
                    : pair->stage == TDC_PAIR_EXPIRED ? TDC_TONE_WARNING
                                                      : TDC_TONE_INFO);

    if (choosing) {
        if (wireless->choice_token.pair_op_rev != pair->token.pair_op_rev) {
            gtk_drop_down_set_selected(GTK_DROP_DOWN(wireless->choices.drop),
                                       GTK_INVALID_LIST_POSITION);
        }
        wireless->choice_token = pair->token;
        endpoint_picker_sync(&wireless->choices, &pair->connect_choices,
                             &snap->discovery);
        gtk_widget_set_sensitive(
            wireless->choose,
            endpoint_picker_selected(&wireless->choices)
                != TDC_ENDPOINT_ID_NONE);
    } else {
        wireless->choice_token = (TdcPairToken){0};
    }

    gtk_widget_set_sensitive(wireless->manual_form.entry, wireless->can_pair);
    gtk_widget_set_sensitive(wireless->inline_form.entry, wireless->can_pair);

    if (!wireless->can_pair && !active) {
        wireless_close_inline(wireless);
        code_clear(&wireless->manual_form);
    }

    wireless_validate(wireless);
    wireless->app->syncing = was_syncing;
}

static const char *device_name(const TdcDevice *device)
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

static const char *device_transport(TdcTransportKind kind)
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

static const char *device_authorization(TdcDeviceState state)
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

static const char *device_guidance(TdcDeviceState state)
{
    switch (state) {
    case TDC_DEV_UNAUTHORIZED:
        return "Unlock your phone and allow Android debugging.";
    case TDC_DEV_NO_PERMISSIONS:
        return "Check your USB device permissions and the Android udev "
               "rules provided by your Linux distribution.";
    case TDC_DEV_OFFLINE:
        return "Check the cable or Wi-Fi connection, unlock your phone "
               "and refresh devices.";
    case TDC_DEV_BOOTLOADER:
    case TDC_DEV_RECOVERY:
    case TDC_DEV_SIDELOAD:
        return "Start Android normally and enable debugging.";
    case TDC_DEV_AUTHORIZED:
        return "Authorized";
    default:
        return "Refresh devices to check the ADB state.";
    }
}

static bool device_same(TdcTransportSelection a, TdcTransportSelection b)
{
    return a.transport_key == b.transport_key
        && a.transport_incarnation == b.transport_incarnation;
}

static TdcTransportSelection device_selection(const TdcDevice *device)
{
    return (TdcTransportSelection) {
        .transport_key = device->transport.transport_key,
        .transport_incarnation = device->transport.transport_incarnation
    };
}

static bool device_active(const TdcStateSnapshot *snap,
                          TdcTransportSelection selection)
{
    if (!snap->has_active_plan) {
        return false;
    }

    return snap->active_plan.transport.transport_key
               == selection.transport_key
        && snap->active_plan.transport.transport_incarnation
               == selection.transport_incarnation;
}

static DeviceRow *device_find_row(DevicesPage *page,
                                  TdcTransportSelection selection)
{
    if (selection.transport_key == TDC_TRANSPORT_KEY_NONE) {
        return NULL;
    }

    for (size_t i = 0; i < TDC_MAX_DEVICES; ++i) {
        if (device_same(page->rows[i].selection, selection)) {
            return &page->rows[i];
        }
    }
    return NULL;
}

static void devices_details_sync(DevicesPage *page,
                                  const TdcStateSnapshot *snap,
                                  const TdcPresentation *pres)
{
    const TdcDevice *device;
    const TdcTransportRef *ref;
    size_t index;
    char *title;
    char *id;
    char *capabilities;
    bool selected;
    bool active;

    if (tdc_device_find(&snap->devices, page->inspected, &index) != TDC_OK) {
        gtk_widget_set_visible(page->details, FALSE);
        gtk_label_set_text(page->serial, "");
        return;
    }

    device = &snap->devices.devices[index];
    ref = &device->transport;
    selected = snap->has_selection
        && device_same(page->inspected, snap->selected);
    active = device_active(snap, page->inspected);

    title = g_strdup_printf("%s · %s%s", device_name(device),
                            device_transport(ref->kind),
                            active ? " · Active" : selected ? " · Selected" : "");
    gtk_label_set_text(page->detail_title, title);
    g_free(title);

    if (ref->has_adb_transport_id) {
        id = g_strdup_printf("Transport ID %" G_GUINT64_FORMAT,
                             (guint64)ref->adb_transport_id);
    } else {
        id = g_strdup_printf("Local transport #%" G_GUINT64_FORMAT,
                             (guint64)ref->transport_key);
    }
    gtk_label_set_text(page->transport_id, id);
    g_free(id);

    gtk_label_set_text(page->serial, ref->serial);
    if (device->state != TDC_DEV_AUTHORIZED) {
        gtk_label_set_text(page->detail_state,
                           device_guidance(device->state));
        tdc_ui_set_tone(GTK_WIDGET(page->detail_state), TDC_TONE_WARNING);
    } else if (!pres->can_select_device && !active) {
        gtk_label_set_text(page->detail_state,
                           "Stop capture to change the device or video source.");
        tdc_ui_set_tone(GTK_WIDGET(page->detail_state), TDC_TONE_INFO);
    } else {
        gtk_label_set_text(page->detail_state, "Authorized");
        tdc_ui_set_tone(GTK_WIDGET(page->detail_state), TDC_TONE_SUCCESS);
    }

    if (snap->has_capabilities
        && snap->capabilities.token.transport_key == ref->transport_key
        && snap->capabilities.token.transport_incarnation
           == ref->transport_incarnation) {
        const TdcCapabilities *caps = &snap->capabilities;

        capabilities = g_strdup_printf(
            "Camera %s (%u)   ·   Screen %s (%u)   ·   Microphone %s",
            caps->camera_supported ? "supported" : "unavailable",
            (unsigned)caps->camera_count,
            caps->screen_supported ? "supported" : "unavailable",
            (unsigned)caps->display_count,
            caps->phone_mic_supported ? "supported" : "unavailable");
    } else if (device->state != TDC_DEV_AUTHORIZED) {
        capabilities = g_strdup("Authorize this transport to inspect its capabilities.");
    } else if (snap->operations[TDC_OP_PROBE].active
               && snap->operations[TDC_OP_PROBE].token.deps.probe.transport_key
                  == ref->transport_key
               && snap->operations[TDC_OP_PROBE].token.deps.probe.transport_incarnation
                  == ref->transport_incarnation) {
        capabilities = g_strdup("Inspecting camera, screen and microphone support…");
    } else {
        capabilities = g_strdup("Capabilities have not been inspected for this transport.");
    }

    gtk_label_set_text(page->detail_capabilities, capabilities);
    g_free(capabilities);
    gtk_widget_set_visible(page->details, TRUE);
}

static void devices_row_selected(GtkListBox *list, GtkListBoxRow *widget,
                                 gpointer data)
{
    DevicesPage *page = data;
    DeviceRow *row;
    TdcPresentation pres;

    (void)list;

    if (page->app->syncing || page->app->closing || widget == NULL) {
        return;
    }

    row = g_object_get_data(G_OBJECT(widget), "td-transport-row");
    if (row == NULL || row->selection.transport_key == TDC_TRANSPORT_KEY_NONE) {
        return;
    }

    page->inspected = row->selection;
    pres = tdc_controller_presentation(page->app->controller);
    devices_details_sync(page,
                         tdc_controller_snapshot(page->app->controller),
                         &pres);
}

static void devices_select_row(DeviceRow *row)
{
    DevicesPage *page = row->owner;
    TdcUiApp *app = page->app;
    TdcCommand cmd = {0};

    if (app->syncing || app->closing
        || row->selection.transport_key == TDC_TRANSPORT_KEY_NONE) {
        return;
    }

    gtk_list_box_select_row(GTK_LIST_BOX(page->list),
                            GTK_LIST_BOX_ROW(row->row));

    if (row->state != TDC_DEV_AUTHORIZED
        || !tdc_controller_presentation(app->controller).can_select_device) {
        return;
    }

    cmd.kind = TDC_CMD_PATCH_SETTING;
    cmd.data.patch.setting = TDC_SETTING_DEVICE;
    cmd.data.patch.value.device = row->selection;
    (void)devices_dispatch(app, &cmd);
}

static void devices_row_activated(GtkListBox *list, GtkListBoxRow *widget,
                                  gpointer data)
{
    DevicesPage *page = data;
    DeviceRow *row;

    (void)list;

    if (page->app->syncing || page->app->closing) {
        return;
    }

    row = g_object_get_data(G_OBJECT(widget), "td-transport-row");
    if (row != NULL) {
        devices_select_row(row);
    }
}

static void device_action_clicked(GtkButton *button, gpointer data)
{
    DeviceRow *row = data;
    DevicesPage *page = row->owner;
    TdcUiApp *app = page->app;
    TdcCommand cmd = {0};

    if (app->syncing || app->closing
        || row->selection.transport_key == TDC_TRANSPORT_KEY_NONE) {
        return;
    }

    if (GTK_WIDGET(button) == row->select) {
        devices_select_row(row);
        return;
    }

    gtk_list_box_select_row(GTK_LIST_BOX(page->list),
                            GTK_LIST_BOX_ROW(row->row));

    if (GTK_WIDGET(button) == row->probe) {
        if (row->state != TDC_DEV_AUTHORIZED) {
            return;
        }
        cmd.kind = TDC_CMD_PROBE_DEVICE;
        cmd.data.probe = row->selection;
    } else if (GTK_WIDGET(button) == row->disconnect) {
        if (row->kind != TDC_TRANSPORT_WIFI
            || device_active(tdc_controller_snapshot(app->controller),
                             row->selection)) {
            return;
        }
        cmd.kind = TDC_CMD_DISCONNECT;
        cmd.data.disconnect = row->selection;
    } else {
        return;
    }

    (void)devices_dispatch(app, &cmd);
}

static int devices_sort_rows(GtkListBoxRow *a, GtkListBoxRow *b, gpointer data)
{
    const DeviceRow *first = g_object_get_data(G_OBJECT(a), "td-transport-row");
    const DeviceRow *second = g_object_get_data(G_OBJECT(b), "td-transport-row");

    (void)data;

    if (first == NULL || second == NULL) {
        return 0;
    }
    if (first->priority != second->priority) {
        return first->priority < second->priority ? -1 : 1;
    }
    if (first->position == second->position) {
        return 0;
    }
    return first->position < second->position ? -1 : 1;
}

static void devices_build_row(DevicesPage *page, DeviceRow *row)
{
    GtkWidget *line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *labels = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);

    row->owner = page;
    row->row = gtk_list_box_row_new();
    row->name = GTK_LABEL(devices_label(""));
    row->transport = GTK_LABEL(devices_label(""));
    row->authorization = GTK_LABEL(devices_label(""));
    row->marker = GTK_LABEL(devices_label(""));
    row->select = devices_button("Select");
    row->probe = devices_button("Probe");
    row->disconnect = devices_button("Disconnect");

    g_object_set_data(G_OBJECT(row->row), "td-transport-row", row);
    gtk_widget_add_css_class(row->row, "td-device-row");
    gtk_widget_add_css_class(GTK_WIDGET(row->name), "td-row-text");
    gtk_widget_add_css_class(GTK_WIDGET(row->transport), "td-badge");
    gtk_widget_add_css_class(GTK_WIDGET(row->authorization), "td-row-text");
    gtk_widget_add_css_class(GTK_WIDGET(row->marker), "td-hint");
    gtk_widget_add_css_class(GTK_WIDGET(row->marker), "td-row-text");
    gtk_widget_add_css_class(row->select, "td-compact");
    gtk_widget_add_css_class(row->probe, "td-compact");
    gtk_widget_add_css_class(row->disconnect, "td-compact");

    gtk_widget_set_hexpand(labels, TRUE);
    gtk_widget_set_valign(labels, GTK_ALIGN_CENTER);
    gtk_label_set_single_line_mode(row->name, TRUE);
    gtk_label_set_ellipsize(row->name, PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(row->name, 30);
    gtk_label_set_single_line_mode(row->marker, TRUE);
    gtk_label_set_single_line_mode(row->transport, TRUE);
    gtk_label_set_single_line_mode(row->authorization, TRUE);
    gtk_widget_set_valign(GTK_WIDGET(row->transport), GTK_ALIGN_CENTER);
    gtk_widget_set_valign(GTK_WIDGET(row->authorization), GTK_ALIGN_CENTER);
    gtk_widget_set_valign(actions, GTK_ALIGN_CENTER);
    gtk_widget_set_halign(actions, GTK_ALIGN_END);
    gtk_label_set_xalign(row->transport, 0.5f);
    gtk_widget_set_size_request(GTK_WIDGET(row->transport), 48, -1);
    gtk_widget_set_size_request(GTK_WIDGET(row->authorization), 92, -1);
    if (page->transport_group != NULL) {
        gtk_size_group_add_widget(page->transport_group,
                                  GTK_WIDGET(row->transport));
    }
    if (page->action_group != NULL) {
        gtk_size_group_add_widget(page->action_group, actions);
    }

    gtk_box_append(GTK_BOX(labels), GTK_WIDGET(row->name));
    gtk_box_append(GTK_BOX(labels), GTK_WIDGET(row->marker));
    gtk_box_append(GTK_BOX(actions), row->select);
    gtk_box_append(GTK_BOX(actions), row->probe);
    gtk_box_append(GTK_BOX(actions), row->disconnect);

    gtk_box_append(GTK_BOX(line), labels);
    gtk_box_append(GTK_BOX(line), GTK_WIDGET(row->transport));
    gtk_box_append(GTK_BOX(line), GTK_WIDGET(row->authorization));
    gtk_box_append(GTK_BOX(line), actions);
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row->row), line);
    gtk_list_box_append(GTK_LIST_BOX(page->list), row->row);

    g_signal_connect(row->select, "clicked",
                     G_CALLBACK(device_action_clicked), row);
    g_signal_connect(row->probe, "clicked",
                     G_CALLBACK(device_action_clicked), row);
    g_signal_connect(row->disconnect, "clicked",
                     G_CALLBACK(device_action_clicked), row);
}

static DeviceRow *devices_acquire_row(DevicesPage *page,
                                      TdcTransportSelection selection)
{
    DeviceRow *row = device_find_row(page, selection);

    if (row != NULL) {
        return row;
    }

    for (size_t i = 0; i < TDC_MAX_DEVICES; ++i) {
        row = &page->rows[i];
        if (row->selection.transport_key == TDC_TRANSPORT_KEY_NONE) {
            if (row->row == NULL) {
                devices_build_row(page, row);
            }
            row->selection = selection;
            return row;
        }
    }
    return NULL;
}

static void devices_sync_rows(DevicesPage *page,
                              const TdcStateSnapshot *snap,
                              const TdcPresentation *pres)
{
    bool selection_changed =
        page->previous_has_selection != snap->has_selection
        || (snap->has_selection
            && !device_same(page->previous_selected, snap->selected));
    bool conflict = snap->adb.state == TDC_ADB_GUARD_CONFLICT;
    bool reorder = false;
    DeviceRow *inspected;
    DeviceRow *first = NULL;

    for (size_t i = 0; i < TDC_MAX_DEVICES; ++i) {
        DeviceRow *row = &page->rows[i];
        size_t index;

        if (row->row != NULL
            && row->selection.transport_key != TDC_TRANSPORT_KEY_NONE
            && tdc_device_find(&snap->devices, row->selection, &index)
               != TDC_OK) {
            row->selection = (TdcTransportSelection){0};
            gtk_widget_set_visible(row->row, FALSE);
            reorder = true;
        }
    }

    for (size_t i = 0; i < snap->devices.count; ++i) {
        const TdcDevice *device = &snap->devices.devices[i];
        TdcTransportSelection selection = device_selection(device);
        DeviceRow *row = devices_acquire_row(page, selection);
        bool selected = snap->has_selection
            && device_same(selection, snap->selected);
        bool active = device_active(snap, selection);
        bool authorized = device->state == TDC_DEV_AUTHORIZED;
        bool wifi = device->transport.kind == TDC_TRANSPORT_WIFI;
        int priority;
        char *description;

        if (row == NULL) {
            continue;
        }

        if (active) {
            priority = 0;
        } else if (selected) {
            priority = 1;
        } else if (!authorized) {
            priority = 5;
        } else if (device->transport.kind == TDC_TRANSPORT_USB) {
            priority = 2;
        } else if (wifi) {
            priority = 3;
        } else {
            priority = 4;
        }

        if (row->priority != priority || row->position != i) {
            reorder = true;
        }

        row->priority = priority;
        row->position = i;
        row->state = device->state;
        row->kind = device->transport.kind;

        if (first == NULL || row->priority < first->priority) {
            first = row;
        }

        if (device->transport.has_adb_transport_id) {
            description = g_strdup_printf("%s · #%" G_GUINT64_FORMAT,
                                           device_name(device),
                                           (guint64)device->transport.adb_transport_id);
        } else {
            description = g_strdup_printf("%s · #%" G_GUINT64_FORMAT,
                                           device_name(device),
                                           (guint64)selection.transport_key);
        }

        gtk_label_set_text(row->name, description);
        g_free(description);
        gtk_label_set_text(row->transport, device_transport(row->kind));
        gtk_label_set_text(row->authorization,
                           device_authorization(device->state));
        gtk_label_set_text(row->marker,
                           active ? "Active" : selected ? "Selected" : "");
        gtk_widget_set_visible(GTK_WIDGET(row->marker), active || selected);
        gtk_widget_set_tooltip_text(row->row, device->transport.serial);
        gtk_widget_set_visible(row->row, TRUE);

        tdc_ui_set_tone(GTK_WIDGET(row->authorization),
                        authorized ? TDC_TONE_SUCCESS : TDC_TONE_WARNING);
        tdc_ui_set_tone(GTK_WIDGET(row->marker),
                        active ? TDC_TONE_SUCCESS : TDC_TONE_INFO);

        gtk_widget_set_sensitive(row->select,
                                 authorized && pres->can_select_device
                                 && !selected && !conflict);
        gtk_widget_set_sensitive(row->probe,
                                 authorized && !conflict
                                 && !snap->operations[TDC_OP_PROBE].active);
        gtk_widget_set_visible(row->disconnect, wifi);
        gtk_widget_set_sensitive(row->disconnect,
                                 wifi && !active && !conflict
                                 && !snap->operations[TDC_OP_DISCONNECT].active);
        gtk_widget_set_tooltip_text(
            row->select,
            !authorized ? device_guidance(device->state)
            : !pres->can_select_device
                ? "Stop capture to change the device or video source."
                : "Select this exact transport.");
        gtk_widget_set_tooltip_text(
            row->disconnect,
            active ? "Stop capture before disconnecting this transport."
                   : "Disconnect this Wi-Fi transport.");
    }

    if (reorder) {
        GtkRoot *root = gtk_widget_get_root(page->list);
        GtkWidget *focus = root != NULL ? gtk_root_get_focus(root) : NULL;

        if (focus == NULL
            || (focus != page->list
                && !gtk_widget_is_ancestor(focus, page->list))) {
            gtk_list_box_invalidate_sort(GTK_LIST_BOX(page->list));
        }
    }

    if (selection_changed && snap->has_selection) {
        page->inspected = snap->selected;
    }
    inspected = device_find_row(page, page->inspected);
    if (inspected == NULL && snap->has_selection) {
        inspected = device_find_row(page, snap->selected);
    }
    if (inspected == NULL) {
        inspected = first;
    }

    if (inspected != NULL) {
        page->inspected = inspected->selection;
        gtk_list_box_select_row(GTK_LIST_BOX(page->list),
                                GTK_LIST_BOX_ROW(inspected->row));
    } else {
        page->inspected = (TdcTransportSelection){0};
        gtk_list_box_unselect_all(GTK_LIST_BOX(page->list));
    }

    page->previous_has_selection = snap->has_selection;
    page->previous_selected = snap->selected;
    gtk_widget_set_visible(page->empty, snap->devices.count == 0);
    gtk_widget_set_visible(page->list, snap->devices.count != 0);
}

static void devices_copy_serial(GtkButton *button, gpointer data)
{
    DevicesPage *page = data;
    const char *serial;

    if (page->app->syncing || page->app->closing) {
        return;
    }

    serial = gtk_label_get_text(page->serial);
    if (serial[0] != '\0') {
        gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(button)),
                               serial);
    }
}

static GtkWidget *devices_build_details(DevicesPage *page)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GtkWidget *expander = gtk_expander_new("Details");
    GtkWidget *technical = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GtkWidget *line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *copy = devices_button("Copy");

    page->details = box;
    page->detail_title = GTK_LABEL(devices_label(""));
    page->detail_state = GTK_LABEL(devices_note(""));
    page->detail_capabilities = GTK_LABEL(devices_note(""));
    page->serial = GTK_LABEL(devices_label(""));
    page->transport_id = GTK_LABEL(devices_label(""));

    gtk_widget_add_css_class(box, "td-device-details");
    gtk_widget_add_css_class(GTK_WIDGET(page->detail_title), "heading");
    gtk_label_set_ellipsize(page->detail_title, PANGO_ELLIPSIZE_END);
    gtk_label_set_ellipsize(page->serial, PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_selectable(page->serial, TRUE);
    gtk_widget_set_hexpand(GTK_WIDGET(page->serial), TRUE);
    gtk_widget_set_margin_top(technical, 8);
    tdc_ui_set_accessible_name(copy, "Copy ADB serial");

    gtk_box_append(GTK_BOX(box), devices_heading("Device details"));
    gtk_box_append(GTK_BOX(box), GTK_WIDGET(page->detail_title));
    gtk_box_append(GTK_BOX(box), GTK_WIDGET(page->detail_state));
    gtk_box_append(GTK_BOX(box), GTK_WIDGET(page->detail_capabilities));
    gtk_box_append(GTK_BOX(line), devices_label("ADB serial"));
    gtk_box_append(GTK_BOX(line), GTK_WIDGET(page->serial));
    gtk_box_append(GTK_BOX(line), copy);
    gtk_box_append(GTK_BOX(technical), line);
    gtk_box_append(GTK_BOX(technical), GTK_WIDGET(page->transport_id));
    gtk_expander_set_child(GTK_EXPANDER(expander), technical);
    gtk_box_append(GTK_BOX(box), expander);
    gtk_widget_set_visible(box, FALSE);

    g_signal_connect(copy, "clicked", G_CALLBACK(devices_copy_serial), page);
    return box;
}

static GtkWidget *devices_usb_setup(TdcUiApp *app)
{
    GtkWidget *expander = gtk_expander_new("USB setup");
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    GtkWidget *check = devices_refresh_button(app, "Check again",
                                               TDC_CMD_REFRESH_DEVICES);

    gtk_widget_set_margin_top(box, 8);
    gtk_widget_set_margin_start(box, 8);
    gtk_box_append(GTK_BOX(box), devices_note(
        "1. Enable Developer options on your phone.\n"
        "2. Enable USB debugging.\n"
        "3. Connect a data-capable USB cable.\n"
        "4. Unlock the phone and approve the debugging prompt."));
    gtk_box_append(GTK_BOX(box), devices_note(
        "If Linux reports missing permissions, check USB access and "
        "your distribution's Android udev rules."));
    gtk_widget_set_halign(check, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(box), check);
    gtk_expander_set_child(GTK_EXPANDER(expander), box);
    return expander;
}

/*
 * Responsive two-column / stacked Devices layout:
 *  - Side-by-side (57% Connected / 43% Wireless, 16px gutter) when width >= 920px.
 *  - Stacked vertical single column below 920px (zero horizontal overflow).
 */
typedef struct TdcDevicesGrid {
    GtkWidget parent_instance;
    GtkWidget *left;
    GtkWidget *right;
} TdcDevicesGrid;

typedef struct TdcDevicesGridClass {
    GtkWidgetClass parent_class;
} TdcDevicesGridClass;

G_DEFINE_TYPE(TdcDevicesGrid, tdc_devices_grid, GTK_TYPE_WIDGET)

static GtkSizeRequestMode devices_grid_request_mode(GtkWidget *widget)
{
    (void)widget;
    return GTK_SIZE_REQUEST_HEIGHT_FOR_WIDTH;
}

static void devices_grid_measure(GtkWidget *widget,
                                 GtkOrientation orientation,
                                 int for_size,
                                 int *minimum,
                                 int *natural,
                                 int *minimum_baseline,
                                 int *natural_baseline)
{
    TdcDevicesGrid *grid = (TdcDevicesGrid *)widget;
    int lmin = 0, lnat = 0, rmin = 0, rnat = 0;

    if (orientation == GTK_ORIENTATION_HORIZONTAL) {
        if (grid->left != NULL) {
            gtk_widget_measure(grid->left, orientation, -1,
                               &lmin, &lnat, NULL, NULL);
        }
        if (grid->right != NULL) {
            gtk_widget_measure(grid->right, orientation, -1,
                               &rmin, &rnat, NULL, NULL);
        }
        *minimum = MAX(lmin, rmin);
        *natural = MAX(*minimum, lnat + 16 + rnat);
    } else {
        bool two_col = for_size >= 920;
        if (two_col) {
            int lw = (int)((double)(for_size - 16) * 0.57);
            int rw = MAX(1, for_size - 16 - lw);
            if (grid->left != NULL) {
                gtk_widget_measure(grid->left, orientation, lw,
                                   &lmin, &lnat, NULL, NULL);
            }
            if (grid->right != NULL) {
                gtk_widget_measure(grid->right, orientation, rw,
                                   &rmin, &rnat, NULL, NULL);
            }
            *minimum = MAX(lmin, rmin);
            *natural = MAX(lnat, rnat);
        } else {
            int w = for_size > 0 ? for_size : -1;
            if (grid->left != NULL) {
                gtk_widget_measure(grid->left, orientation, w,
                                   &lmin, &lnat, NULL, NULL);
            }
            if (grid->right != NULL) {
                gtk_widget_measure(grid->right, orientation, w,
                                   &rmin, &rnat, NULL, NULL);
            }
            *minimum = lmin + 12 + rmin;
            *natural = lnat + 12 + rnat;
        }
        *natural = MAX(*minimum, *natural);
    }

    if (minimum_baseline != NULL) {
        *minimum_baseline = -1;
    }
    if (natural_baseline != NULL) {
        *natural_baseline = -1;
    }
}

static void devices_grid_allocate(GtkWidget *widget,
                                  int width,
                                  int height,
                                  int baseline)
{
    TdcDevicesGrid *grid = (TdcDevicesGrid *)widget;

    (void)baseline;

    if (width >= 920) {
        int lw = (int)((double)(width - 16) * 0.57);
        int rw = MAX(1, width - 16 - lw);
        int lh_min = 0, lh_nat = 0, rh_min = 0, rh_nat = 0;

        if (grid->left != NULL) {
            gtk_widget_measure(grid->left, GTK_ORIENTATION_VERTICAL, lw,
                               &lh_min, &lh_nat, NULL, NULL);
            GtkAllocation la = { 0, 0, MAX(lw, 1), MAX(height, MAX(lh_min, lh_nat)) };
            gtk_widget_size_allocate(grid->left, &la, -1);
        }
        if (grid->right != NULL) {
            gtk_widget_measure(grid->right, GTK_ORIENTATION_VERTICAL, rw,
                               &rh_min, &rh_nat, NULL, NULL);
            GtkAllocation ra = { lw + 16, 0, MAX(rw, 1), MAX(height, MAX(rh_min, rh_nat)) };
            gtk_widget_size_allocate(grid->right, &ra, -1);
        }
    } else {
        int lh_min = 0, lh_nat = 0, rh_min = 0, rh_nat = 0;
        int lh = 0;

        if (grid->left != NULL) {
            gtk_widget_measure(grid->left, GTK_ORIENTATION_VERTICAL, width,
                               &lh_min, &lh_nat, NULL, NULL);
            lh = MAX(lh_min, lh_nat);
            GtkAllocation la = { 0, 0, MAX(width, 1), MAX(lh, 1) };
            gtk_widget_size_allocate(grid->left, &la, -1);
        }
        if (grid->right != NULL) {
            gtk_widget_measure(grid->right, GTK_ORIENTATION_VERTICAL, width,
                               &rh_min, &rh_nat, NULL, NULL);
            int rh = MAX(rh_min, rh_nat);
            GtkAllocation ra = { 0, lh + 12, MAX(width, 1), MAX(rh, 1) };
            gtk_widget_size_allocate(grid->right, &ra, -1);
        }
    }
}

static void devices_grid_dispose(GObject *object)
{
    TdcDevicesGrid *grid = (TdcDevicesGrid *)object;

    if (grid->left != NULL) {
        gtk_widget_unparent(grid->left);
        grid->left = NULL;
    }
    if (grid->right != NULL) {
        gtk_widget_unparent(grid->right);
        grid->right = NULL;
    }

    G_OBJECT_CLASS(tdc_devices_grid_parent_class)->dispose(object);
}

static void tdc_devices_grid_class_init(TdcDevicesGridClass *klass)
{
    GtkWidgetClass *widget_class = GTK_WIDGET_CLASS(klass);

    widget_class->get_request_mode = devices_grid_request_mode;
    widget_class->measure = devices_grid_measure;
    widget_class->size_allocate = devices_grid_allocate;
    G_OBJECT_CLASS(klass)->dispose = devices_grid_dispose;
}

static void tdc_devices_grid_init(TdcDevicesGrid *grid)
{
    gtk_widget_set_hexpand(GTK_WIDGET(grid), TRUE);
    gtk_widget_set_valign(GTK_WIDGET(grid), GTK_ALIGN_START);
}

static void devices_page_free(gpointer data)
{
    DevicesPage *page = data;

    g_clear_object(&page->transport_group);
    g_clear_object(&page->action_group);
    g_free(page);
}

GtkWidget *tdc_ui_devices_page_create(TdcUiApp *app)
{
    DevicesPage *page = g_new0(DevicesPage, 1);
    GtkWidget *root = gtk_scrolled_window_new();
    GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    TdcDevicesGrid *columns =
        g_object_new(tdc_devices_grid_get_type(), NULL);
    GtkWidget *left = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    GtkWidget *right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *refresh;
    GtkWidget *check;
    GtkWidget *conflict_box;

    page->app = app;
    page->list = gtk_list_box_new();
    page->empty = devices_note("No Android device detected.");
    page->transport_group = gtk_size_group_new(GTK_SIZE_GROUP_HORIZONTAL);
    page->action_group = gtk_size_group_new(GTK_SIZE_GROUP_HORIZONTAL);
    g_object_set_data_full(G_OBJECT(root), "td-devices-page",
                           page, devices_page_free);

    gtk_widget_add_css_class(root, "td-page");
    gtk_widget_add_css_class(root, "td-devices-page");
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(root),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_width(
        GTK_SCROLLED_WINDOW(root), FALSE);
    gtk_scrolled_window_set_propagate_natural_height(
        GTK_SCROLLED_WINDOW(root), FALSE);
    gtk_widget_set_hexpand(root, TRUE);
    gtk_widget_set_vexpand(root, TRUE);

    gtk_widget_set_valign(outer, GTK_ALIGN_START);
    gtk_widget_set_vexpand(outer, FALSE);

    conflict_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    page->conflict = conflict_box;
    gtk_widget_add_css_class(conflict_box, "td-banner");
    check = devices_refresh_button(app, "Check again", TDC_CMD_CHECK_ADB);
    {
        GtkWidget *message = devices_note(
            "ADB version conflict. Choose a compatible ADB installation "
            "in Settings before connecting or pairing.");

        gtk_widget_set_hexpand(message, TRUE);
        tdc_ui_set_tone(message, TDC_TONE_ERROR);
        gtk_box_append(GTK_BOX(conflict_box), message);
    }
    gtk_box_append(GTK_BOX(conflict_box), check);
    gtk_widget_set_visible(conflict_box, FALSE);
    gtk_box_append(GTK_BOX(outer), conflict_box);

    /* Left column: Connected devices, details, USB setup */
    gtk_widget_add_css_class(left, "td-section");
    gtk_widget_set_valign(left, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(header), devices_heading("Connected devices"));
    refresh = devices_refresh_button(app, "Refresh devices",
                                      TDC_CMD_REFRESH_DEVICES);
    gtk_box_append(GTK_BOX(header), refresh);
    gtk_box_append(GTK_BOX(left), header);

    gtk_widget_add_css_class(page->list, "td-device-list");
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(page->list),
                                    GTK_SELECTION_SINGLE);
    gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(page->list), TRUE);
    gtk_list_box_set_show_separators(GTK_LIST_BOX(page->list), TRUE);
    gtk_list_box_set_sort_func(GTK_LIST_BOX(page->list),
                               devices_sort_rows, NULL, NULL);
    tdc_ui_set_accessible_name(page->list, "Connected devices");

    g_signal_connect(page->list, "row-selected",
                     G_CALLBACK(devices_row_selected), page);
    g_signal_connect(page->list, "row-activated",
                     G_CALLBACK(devices_row_activated), page);

    gtk_box_append(GTK_BOX(left), page->list);
    gtk_box_append(GTK_BOX(left), page->empty);
    gtk_box_append(GTK_BOX(left), devices_build_details(page));
    gtk_box_append(GTK_BOX(left), devices_usb_setup(app));

    /* Right column: Nearby wireless & QR pairing & Manual IP:port */
    gtk_widget_add_css_class(right, "td-section");
    gtk_widget_set_valign(right, GTK_ALIGN_START);
    page->wireless = tdc_ui_wireless_new(app, NULL);
    gtk_box_append(GTK_BOX(right), page->wireless);

    columns->left = left;
    columns->right = right;
    gtk_widget_set_parent(left, GTK_WIDGET(columns));
    gtk_widget_set_parent(right, GTK_WIDGET(columns));

    gtk_box_append(GTK_BOX(outer), GTK_WIDGET(columns));
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(root), outer);

    return root;
}

void tdc_ui_devices_page_sync(TdcUiApp *app,
                              const TdcStateSnapshot *snap,
                              const TdcPresentation *pres)
{
    DevicesPage *page;
    bool was_syncing;

    if (app->devices_page == NULL) {
        return;
    }

    page = g_object_get_data(G_OBJECT(app->devices_page), "td-devices-page");
    if (page == NULL) {
        return;
    }

    was_syncing = app->syncing;
    app->syncing = true;

    gtk_widget_set_visible(page->conflict,
                           snap->adb.state == TDC_ADB_GUARD_CONFLICT);
    devices_sync_rows(page, snap, pres);
    devices_details_sync(page, snap, pres);
    tdc_ui_wireless_sync(page->wireless, snap, pres);

    app->syncing = was_syncing;
}
