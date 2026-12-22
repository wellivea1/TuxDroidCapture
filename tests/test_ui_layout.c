#define _GNU_SOURCE
#include "ui_internal.h"
#include "fake_backend.h"
#include "tdc/commands.h"
#include "tdc/events.h"

#include <assert.h>
#include <gtk/gtk.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int g_unexpected_warnings = 0;

static void log_handler(const char *domain,
                        GLogLevelFlags level,
                        const char *message,
                        gpointer user_data)
{
    (void)user_data;

    /* Ignore expected headless container D-Bus absence warning. */
    if (message != NULL && strstr(message, "Unable to acquire session bus") != NULL) {
        return;
    }
    if (message != NULL && strstr(message, "gdk_frame_timings_submitted") != NULL) {
        return;
    }

    if ((level & (G_LOG_LEVEL_CRITICAL | G_LOG_LEVEL_ERROR | G_LOG_LEVEL_WARNING)) != 0) {
        g_unexpected_warnings++;
        fprintf(stderr, "UNEXPECTED [%s]: %s\n",
                domain != NULL ? domain : "app",
                message != NULL ? message : "");
    }
}

static void pump_ms(int ms)
{
    gint64 end = g_get_monotonic_time() + (gint64)ms * 1000;
    GMainContext *ctx = g_main_context_default();
    while (g_get_monotonic_time() < end) {
        while (g_main_context_iteration(ctx, FALSE)) {
        }
        g_usleep(4000);
    }
    while (g_main_context_iteration(ctx, FALSE)) {
    }
}

static void populate_state(TdcFakeBackend *fake, TdcController *ctrl)
{
    uint64_t now = (uint64_t)g_get_monotonic_time();
    TdcCommand cmd;
    TdcEvent ev;
    const TdcFakeSubmittedRequest *req;
    const TdcStateSnapshot *snap;

    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = TDC_CMD_RELOAD_CONFIG;
    cmd.issued_at_us = now;
    assert(tdc_controller_dispatch(ctrl, &cmd) == TDC_OK);
    req = tdc_fake_backend_last_request(fake);
    assert(req != NULL);
    memset(&ev, 0, sizeof(ev));
    ev.kind = TDC_EVENT_CONFIG_LOADED;
    ev.origin = TDC_ORIGIN_CONFIG_STORE;
    ev.token = req->token;
    ev.sequence = 1u;
    ev.observed_at_us = now + 100u;
    ev.data.config_loaded.report.status = TDC_CONFIG_LOADED;
    ev.data.config_loaded.report.write_protected = false;
    ev.data.config_loaded.report.source_schema_version = TDC_CONFIG_SCHEMA_VERSION;
    tdc_config_defaults(&ev.data.config_loaded.config);
    tdc_fake_backend_emit(fake, &ev);

    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = TDC_CMD_CHECK_ADB;
    cmd.issued_at_us = now + 200u;
    assert(tdc_controller_dispatch(ctrl, &cmd) == TDC_OK);
    req = tdc_fake_backend_last_request(fake);
    assert(req != NULL);
    memset(&ev, 0, sizeof(ev));
    ev.kind = TDC_EVENT_ADB_CHECKED;
    ev.origin = TDC_ORIGIN_ADB_GUARD;
    ev.token = req->token;
    ev.sequence = 1u;
    ev.observed_at_us = now + 300u;
    ev.data.adb.state = TDC_ADB_GUARD_COMPATIBLE;
    ev.data.adb.client_protocol_version = 41u;
    ev.data.adb.server_protocol_version = 41u;
    ev.data.adb.server_version_known = true;
    tdc_fake_backend_emit(fake, &ev);

    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = TDC_CMD_RETRY_OUTPUT;
    cmd.issued_at_us = now + 400u;
    cmd.data.retry_output = TDC_OUTPUT_CAMERA;
    assert(tdc_controller_dispatch(ctrl, &cmd) == TDC_OK);
    req = tdc_fake_backend_last_request(fake);
    memset(&ev, 0, sizeof(ev));
    ev.kind = TDC_EVENT_PW_NODE_CHANGED;
    ev.origin = TDC_ORIGIN_PW_CAMERA;
    ev.token = req->token;
    ev.sequence = 1u;
    ev.observed_at_us = now + 500u;
    ev.data.pw_node.output = TDC_OUTPUT_CAMERA;
    ev.data.pw_node.registration = TDC_PW_REG_REGISTERED;
    ev.data.pw_node.activity = TDC_PW_ACTIVITY_IDLE;
    ev.data.pw_node.node_id = 64u;
    tdc_fake_backend_emit(fake, &ev);

    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = TDC_CMD_RETRY_OUTPUT;
    cmd.issued_at_us = now + 600u;
    cmd.data.retry_output = TDC_OUTPUT_MICROPHONE;
    assert(tdc_controller_dispatch(ctrl, &cmd) == TDC_OK);
    req = tdc_fake_backend_last_request(fake);
    memset(&ev, 0, sizeof(ev));
    ev.kind = TDC_EVENT_PW_NODE_CHANGED;
    ev.origin = TDC_ORIGIN_PW_MIC;
    ev.token = req->token;
    ev.sequence = 1u;
    ev.observed_at_us = now + 700u;
    ev.data.pw_node.output = TDC_OUTPUT_MICROPHONE;
    ev.data.pw_node.registration = TDC_PW_REG_REGISTERED;
    ev.data.pw_node.activity = TDC_PW_ACTIVITY_IDLE;
    ev.data.pw_node.node_id = 65u;
    tdc_fake_backend_emit(fake, &ev);

    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = TDC_CMD_REFRESH_DEVICES;
    cmd.issued_at_us = now + 800u;
    assert(tdc_controller_dispatch(ctrl, &cmd) == TDC_OK);
    req = tdc_fake_backend_last_request(fake);
    memset(&ev, 0, sizeof(ev));
    ev.kind = TDC_EVENT_DEVICE_INVENTORY;
    ev.origin = TDC_ORIGIN_ADB_TRACKER;
    ev.token = req->token;
    ev.sequence = 1u;
    ev.observed_at_us = now + 900u;
    ev.data.inventory.count = 2u;

    TdcDevice *d0 = &ev.data.inventory.devices[0];
    d0->transport.kind = TDC_TRANSPORT_USB;
    d0->transport.has_adb_transport_id = true;
    d0->transport.adb_transport_id = 4u;
    snprintf(d0->transport.serial, sizeof(d0->transport.serial), "41081FDKD001A2");
    d0->state = TDC_DEV_AUTHORIZED;
    snprintf(d0->identity.value, sizeof(d0->identity.value), "usb:41081FDKD001A2");
    d0->identity_verified = true;
    snprintf(d0->model, sizeof(d0->model), "Pixel 9 Pro");

    TdcDevice *d1 = &ev.data.inventory.devices[1];
    d1->transport.kind = TDC_TRANSPORT_WIFI;
    d1->transport.has_adb_transport_id = true;
    d1->transport.adb_transport_id = 7u;
    snprintf(d1->transport.serial, sizeof(d1->transport.serial), "192.168.1.48:41289");
    d1->state = TDC_DEV_UNAUTHORIZED;
    snprintf(d1->model, sizeof(d1->model), "Galaxy S24 Ultra");
    tdc_fake_backend_emit(fake, &ev);

    snap = tdc_controller_snapshot(ctrl);
    if (snap->has_selection && snap->operations[TDC_OP_PROBE].active) {
        memset(&ev, 0, sizeof(ev));
        ev.kind = TDC_EVENT_PROBE_COMPLETED;
        ev.origin = TDC_ORIGIN_CAPABILITY_PROBE;
        ev.token = snap->operations[TDC_OP_PROBE].token;
        ev.sequence = 1u;
        ev.observed_at_us = now + 1000u;
        ev.data.capabilities.token = tdc_state_probe_token(snap);
        ev.data.capabilities.camera_supported = true;
        ev.data.capabilities.screen_supported = true;
        ev.data.capabilities.phone_mic_supported = true;
        ev.data.capabilities.camera_count = 1u;
        ev.data.capabilities.cameras[0].camera.kind = TDC_CAMERA_LOGICAL;
        snprintf(ev.data.capabilities.cameras[0].camera.camera_id, 16, "0");
        ev.data.capabilities.cameras[0].facing = TDC_CAMERA_FACING_BACK;
        ev.data.capabilities.display_count = 1u;
        ev.data.capabilities.displays[0].display_id = 0u;
        snprintf(ev.data.capabilities.displays[0].name, 64, "Built-in");
        tdc_fake_backend_emit(fake, &ev);
    }

    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = TDC_CMD_PATCH_SETTING;
    cmd.issued_at_us = now + 1100u;
    cmd.data.patch.setting = TDC_SETTING_AUDIO_SOURCE;
    cmd.data.patch.value.audio_source = TDC_AUDIO_PHONE_MIC;
    (void)tdc_controller_dispatch(ctrl, &cmd);
}

static void assert_compact_fits(GtkWidget *window, const char *page_name)
{
    int min_w = 0, nat_w = 0, min_h = 0, nat_h = 0;

    gtk_widget_measure(window, GTK_ORIENTATION_HORIZONTAL, -1,
                       &min_w, &nat_w, NULL, NULL);
    gtk_widget_measure(window, GTK_ORIENTATION_VERTICAL, 800,
                       &min_h, &nat_h, NULL, NULL);

    if (min_w > 800 || min_h > 540 || nat_w < min_w || nat_h < min_h) {
        fprintf(stderr, "FAIL %s compact measure: min=%dx%d nat=%dx%d\n",
                page_name, min_w, min_h, nat_w, nat_h);
        abort();
    }
}

static void resize_window(GtkWindow *win, int w, int h)
{
    gtk_window_set_default_size(win, w, h);
    gtk_widget_set_size_request(GTK_WIDGET(win), w, h);
    pump_ms(100);
    gtk_widget_set_size_request(GTK_WIDGET(win), 800, 540);
    pump_ms(60);
}

static void assert_no_h_overflow(GtkScrolledWindow *scroll, const char *label)
{
    GtkAdjustment *hadj = gtk_scrolled_window_get_hadjustment(scroll);
    double range = gtk_adjustment_get_upper(hadj) - gtk_adjustment_get_lower(hadj);
    double page = gtk_adjustment_get_page_size(hadj);

    if (range > page + 1.0) {
        fprintf(stderr, "FAIL %s horizontal overflow: range=%.1f page=%.1f\n",
                label, range, page);
        abort();
    }
}

static GtkWidget *find_descendant_by_class(GtkWidget *root, const char *css_class)
{
    GtkWidget *stack[512];
    int sp = 0;

    stack[sp++] = root;
    while (sp > 0) {
        GtkWidget *cur = stack[--sp];
        if (gtk_widget_has_css_class(cur, css_class)) {
            return cur;
        }
        for (GtkWidget *c = gtk_widget_get_first_child(cur);
             c != NULL && sp < 512;
             c = gtk_widget_get_next_sibling(c)) {
            stack[sp++] = c;
        }
    }
    return NULL;
}

static GtkMenuButton *find_menu_button_by_label(GtkWidget *root, const char *text)
{
    GtkWidget *stack[512];
    int sp = 0;

    stack[sp++] = root;
    while (sp > 0) {
        GtkWidget *cur = stack[--sp];
        if (GTK_IS_MENU_BUTTON(cur)) {
            const char *lbl = gtk_menu_button_get_label(GTK_MENU_BUTTON(cur));
            if (lbl != NULL && strcmp(lbl, text) == 0) {
                return GTK_MENU_BUTTON(cur);
            }
        }
        for (GtkWidget *c = gtk_widget_get_first_child(cur);
             c != NULL && sp < 512;
             c = gtk_widget_get_next_sibling(c)) {
            stack[sp++] = c;
        }
    }
    return NULL;
}

static GtkWidget *find_button(GtkWidget *root, const char *text)
{
    if (GTK_IS_BUTTON(root)
        && g_strcmp0(gtk_button_get_label(GTK_BUTTON(root)), text) == 0) {
        return root;
    }
    for (GtkWidget *c = gtk_widget_get_first_child(root); c != NULL;
         c = gtk_widget_get_next_sibling(c)) {
        GtkWidget *found = find_button(c, text);
        if (found != NULL) {
            return found;
        }
    }
    return NULL;
}

/* A button in any window except the main one, so the prompt's own. */
static GtkWidget *find_type(GtkWidget *root, GType type)
{
    if (G_TYPE_CHECK_INSTANCE_TYPE(root, type)) {
        return root;
    }
    for (GtkWidget *child = gtk_widget_get_first_child(root); child != NULL;
         child = gtk_widget_get_next_sibling(child)) {
        GtkWidget *found = find_type(child, type);
        if (found != NULL) {
            return found;
        }
    }
    return NULL;
}

static GtkWidget *find_prompt_button(TdcUiApp *ui, const char *text)
{
    GListModel *windows = gtk_window_get_toplevels();
    GtkWidget *found = NULL;

    for (guint i = 0; i < g_list_model_get_n_items(windows) && found == NULL; ++i) {
        GtkWidget *w = g_list_model_get_item(windows, i);
        if (w != GTK_WIDGET(ui->window) && gtk_widget_get_visible(w)) {
            found = find_button(w, text);
        }
        g_object_unref(w);
    }
    return found;
}

static void click(GtkWidget *button)
{
    assert(button != NULL && gtk_widget_is_sensitive(button));
    g_signal_emit_by_name(button, "clicked");
    pump_ms(80);
}

static void set_scheme(TdcUiApp *ui, TdcColorScheme scheme)
{
    TdcCommand cmd = { .kind = TDC_CMD_PATCH_SETTING };
    cmd.data.patch.setting = TDC_SETTING_APPEARANCE;
    cmd.data.patch.value.color_scheme = scheme;
    assert(tdc_ui_dispatch(ui, &cmd) == TDC_OK);
    pump_ms(40);
}

static void finish_save(TdcFakeBackend *fake, TdcController *ctrl, TdcError error)
{
    const TdcFakeSubmittedRequest *req = tdc_fake_backend_last_request(fake);
    TdcEvent ev = { 0 };

    assert(req->kind == TDC_REQ_SAVE_CONFIG);
    ev.kind = TDC_EVENT_CONFIG_SAVED;
    ev.origin = TDC_ORIGIN_CONFIG_STORE;
    ev.token = req->token;
    ev.sequence = 1u;
    ev.error = error;
    ev.observed_at_us = (uint64_t)g_get_monotonic_time();
    ev.data.config_saved.saved_rev =
        tdc_controller_snapshot(ctrl)->operations[TDC_OP_CONFIG_SAVE].token.deps.config_rev;
    tdc_fake_backend_emit(fake, &ev);
}

static int g_mixer_saves;
static TdcUiApp *g_mixer_ui;

static bool fake_save_mixer(void)
{
    ++g_mixer_saves;
    g_mixer_ui->mixer_unsaved = false;
    return true;
}

/* Capture shows Save only while something is unsaved, and closing the window
 * never drops a change without asking. */
static void check_saving(TdcUiApp *ui, TdcFakeBackend *fake, TdcController *ctrl)
{
    const TdcStateSnapshot *snap = tdc_controller_snapshot(ctrl);
    GtkWidget *save = find_button(ui->capture_page, "Save settings");

    assert(save != NULL);
    tdc_ui_show_page(ui, TDC_UI_PAGE_CAPTURE);
    pump_ms(60);
    assert(snap->config_state.dirty && gtk_widget_get_mapped(save));
    graphene_rect_t bounds;
    assert(gtk_widget_compute_bounds(save, GTK_WIDGET(ui->window), &bounds));
    assert(bounds.origin.x + bounds.size.width <= (float)gtk_widget_get_width(GTK_WIDGET(ui->window)));
    assert(bounds.origin.y + bounds.size.height <= (float)gtk_widget_get_height(GTK_WIDGET(ui->window)));

    click(save);
    assert(snap->config_state.save_in_progress && !gtk_widget_is_sensitive(save));
    finish_save(fake, ctrl, TDC_OK);
    tdc_ui_app_notify_state_changed(ui);
    pump_ms(60);
    assert(!snap->config_state.dirty && !gtk_widget_get_mapped(save));

    /* Cancel keeps the window and the edit. */
    set_scheme(ui, TDC_COLOR_DARK);
    assert(gtk_widget_get_mapped(save));
    gtk_window_close(GTK_WINDOW(ui->window));
    pump_ms(120);
    click(find_prompt_button(ui, "Cancel"));
    assert(!ui->closing && snap->config_state.dirty);

    /* So does closing the prompt itself, and it can be opened again. */
    gtk_window_close(GTK_WINDOW(ui->window));
    pump_ms(120);
    GtkWidget *prompt = GTK_WIDGET(gtk_widget_get_root(find_prompt_button(ui, "Save")));
    assert(gtk_widget_has_css_class(prompt, "td-theme-dark"));
    assert(gtk_window_get_modal(GTK_WINDOW(prompt)));
    assert(gtk_window_get_focus(GTK_WINDOW(prompt)) == find_prompt_button(ui, "Save"));
    gtk_window_close(GTK_WINDOW(prompt));
    pump_ms(80);
    assert(find_prompt_button(ui, "Save") == NULL);
    assert(!ui->closing && snap->config_state.dirty);

    /* A failed save keeps the window open. */
    gtk_window_close(GTK_WINDOW(ui->window));
    pump_ms(120);
    click(find_prompt_button(ui, "Save"));
    finish_save(fake, ctrl, TDC_ERR_IO);
    tdc_ui_app_notify_state_changed(ui);
    pump_ms(80);
    assert(!ui->closing && snap->config_state.dirty);

    /* Mixer edits alone are covered too, without a needless settings save. */
    click(save);
    finish_save(fake, ctrl, TDC_OK);
    tdc_ui_app_notify_state_changed(ui);
    pump_ms(60);
    assert(!snap->config_state.dirty);
    g_mixer_ui = ui;
    ui->save_mixer = fake_save_mixer;
    ui->mixer_unsaved = true;
    gtk_window_close(GTK_WINDOW(ui->window));
    pump_ms(120);
    assert(!ui->closing);
    click(find_prompt_button(ui, "Cancel"));
    ui->mixer_unsaved = false;
}

/* Last, because it really closes the window. */
static void check_save_and_close(TdcUiApp *ui, TdcFakeBackend *fake,
                                 TdcController *ctrl)
{
    set_scheme(ui, TDC_COLOR_LIGHT);
    ui->mixer_unsaved = true;
    gtk_window_close(GTK_WINDOW(ui->window));
    pump_ms(120);
    assert(!ui->closing);
    click(find_prompt_button(ui, "Save"));
    assert(g_mixer_saves == 1 && !ui->closing);
    finish_save(fake, ctrl, TDC_OK);
    tdc_ui_app_notify_state_changed(ui);
    pump_ms(120);
    assert(ui->closing);
}

static void free_test_preview_pixels(TdcPreviewFrame *frame, void *user_data)
{
    (void)frame;
    free(user_data);
}

static void on_activate(GtkApplication *gtk_app, gpointer user_data)
{
    int *rc = user_data;
    TdcFakeBackend fake;
    tdc_fake_backend_init(&fake);

    TdcController *ctrl = tdc_controller_create(&fake.base);
    assert(ctrl != NULL);

    /* UI-G11: Force prefer-dark-theme on GtkSettings to validate KDE Breeze Dark resolution */
    GtkSettings *settings = gtk_settings_get_default();
    if (settings != NULL) {
        g_object_set(settings, "gtk-application-prefer-dark-theme", TRUE, NULL);
    }

    TdcUiApp *ui = tdc_ui_app_create(gtk_app, ctrl, &fake.base, "data/style.css");
    assert(ui != NULL);

    populate_state(&fake, ctrl);
    tdc_ui_refresh_all(ui);
    gtk_window_present(GTK_WINDOW(ui->window));
    pump_ms(160);

    /* UI-G02: Fresh-launch default dimensions are 1120x720 */
    assert(gtk_widget_get_width(GTK_WIDGET(ui->window)) == 1120);
    assert(gtk_widget_get_height(GTK_WIDGET(ui->window)) == 720);

    /* UI-G11: Window itself carries .tuxdroid and .td-theme-dark */
    assert(gtk_widget_has_css_class(GTK_WIDGET(ui->window), "tuxdroid"));
    assert(gtk_widget_has_css_class(GTK_WIDGET(ui->window), "td-theme-dark"));

    /* UI-G04: Stack non-homogeneous & only page_stack vertically expands */
    assert(!gtk_stack_get_hhomogeneous(ui->page_stack));
    assert(!gtk_stack_get_vhomogeneous(ui->page_stack));
    assert(gtk_widget_compute_expand(GTK_WIDGET(ui->page_stack), GTK_ORIENTATION_VERTICAL));
    assert(!gtk_widget_compute_expand(ui->navigation, GTK_ORIENTATION_VERTICAL));
    assert(!gtk_widget_compute_expand(ui->output_strip, GTK_ORIENTATION_VERTICAL));
    assert(!gtk_widget_compute_expand(ui->action_band, GTK_ORIENTATION_VERTICAL));

    /* UI-G05: Outputs strip is compact (<= 80px) on Capture */
    assert(gtk_widget_get_visible(ui->output_strip));
    int out_h = gtk_widget_get_height(ui->output_strip);
    assert(out_h > 30 && out_h <= 80);

    /* UI-G06: Preview & Inspector proportions at 1120x720 */
    GtkWidget *ws = find_descendant_by_class(ui->capture_page, "td-workspace");
    GtkWidget *insp = find_descendant_by_class(ui->capture_page, "td-inspector");
    assert(ws != NULL && insp != NULL);
    int ws_w = gtk_widget_get_width(ws);
    int ws_h = gtk_widget_get_height(ws);
    int prev_w = gtk_widget_get_width(ui->preview_widget);
    int prev_h = gtk_widget_get_height(ui->preview_widget);
    int insp_w = gtk_widget_get_width(insp);
    assert(insp_w >= 288 && insp_w <= 360);
    assert(prev_w >= (int)((double)ws_w * 0.58));
    assert(prev_h >= (int)((double)ws_h * 0.85));

    /* UI-G08: Hidden preview collapses height to compact strip (<= 48px) */
    tdc_ui_preview_widget_toggle(ui);
    pump_ms(100);
    int hidden_prev_h = gtk_widget_get_height(ui->preview_widget);
    assert(hidden_prev_h > 20 && hidden_prev_h <= 48);
    tdc_ui_preview_widget_toggle(ui);
    pump_ms(100);
    assert(gtk_widget_get_height(ui->preview_widget) >= (int)((double)ws_h * 0.85));

    /* UI-G03 + UI-G05 + UI-G09 + UI-G10 across all 4 pages at 1120x720 and 800x540 */
    static const char *const names[TDC_UI_PAGE_COUNT] = {
        "capture", "mixer", "devices", "settings", "diagnostics"
    };
    for (int p = 0; p < TDC_UI_PAGE_COUNT; ++p) {
        tdc_ui_show_page(ui, (TdcUiPage)p);
        pump_ms(80);
        assert(gtk_widget_get_visible(ui->output_strip) == (p == TDC_UI_PAGE_CAPTURE));
        assert_compact_fits(GTK_WIDGET(ui->window), names[p]);

        resize_window(GTK_WINDOW(ui->window), 800, 540);
        assert(gtk_widget_get_width(GTK_WIDGET(ui->window)) == 800);
        assert(gtk_widget_get_height(GTK_WIDGET(ui->window)) == 540);

        if (p == TDC_UI_PAGE_DEVICES) {
            assert_no_h_overflow(GTK_SCROLLED_WINDOW(ui->devices_page), "devices_800");
        } else if (p == TDC_UI_PAGE_SETTINGS) {
            GtkWidget *sc = find_descendant_by_class(ui->settings_page, "td-page");
            assert(sc != NULL && GTK_IS_SCROLLED_WINDOW(sc));
            assert_no_h_overflow(GTK_SCROLLED_WINDOW(sc), "settings_800");
        }

        resize_window(GTK_WINDOW(ui->window), 1120, 720);
        assert(gtk_widget_get_width(GTK_WIDGET(ui->window)) == 1120);
        assert(gtk_widget_get_height(GTK_WIDGET(ui->window)) == 720);
    }

    /* UI-G14: Device Chooser popover fits within budget */
    tdc_ui_show_page(ui, TDC_UI_PAGE_CAPTURE);
    pump_ms(60);
    gtk_menu_button_popup(GTK_MENU_BUTTON(ui->device_chooser));
    pump_ms(120);
    GtkPopover *chooser_pop = gtk_menu_button_get_popover(GTK_MENU_BUTTON(ui->device_chooser));
    assert(chooser_pop != NULL);
    assert(gtk_widget_get_height(GTK_WIDGET(chooser_pop)) <= 480);
    gtk_popover_popdown(chooser_pop);
    pump_ms(50);

    /* UI-G12: Pair with QR popover opens and dismisses cleanly (P0-01 regression) */
    tdc_ui_show_page(ui, TDC_UI_PAGE_DEVICES);
    pump_ms(60);
    GtkMenuButton *qr_btn = find_menu_button_by_label(ui->devices_page, "Pair with QR");
    assert(qr_btn != NULL);
    gtk_menu_button_popup(qr_btn);
    pump_ms(120);
    GtkPopover *qr_pop = gtk_menu_button_get_popover(qr_btn);
    assert(qr_pop != NULL && gtk_widget_get_visible(GTK_WIDGET(qr_pop)));
    assert(gtk_widget_get_height(GTK_WIDGET(qr_pop)) <= 500);
    gtk_popover_popdown(qr_pop);
    pump_ms(60);

    /* UI-G15: Receiver dialog fits inside parent bounds */
    tdc_ui_receiver_dialog_present(ui, TDC_OUTPUT_CAMERA);
    pump_ms(140);
    assert(ui->receiver_dialog != NULL);
    assert(gtk_widget_has_css_class(GTK_WIDGET(ui->receiver_dialog), "tuxdroid"));
    assert(gtk_widget_get_width(GTK_WIDGET(ui->receiver_dialog)) <= 1120);
    assert(gtk_widget_get_height(GTK_WIDGET(ui->receiver_dialog)) <= 720);
    gtk_window_close(ui->receiver_dialog);
    pump_ms(60);

    /* UI-G11: Switching to Light via controller command updates window theme class */
    TdcCommand light = { .kind = TDC_CMD_PATCH_SETTING, .issued_at_us = (uint64_t)g_get_monotonic_time() };
    light.data.patch.setting = TDC_SETTING_APPEARANCE;
    light.data.patch.value.color_scheme = TDC_COLOR_LIGHT;
    assert(tdc_ui_dispatch(ui, &light) == TDC_OK);
    pump_ms(60);
    assert(gtk_widget_has_css_class(GTK_WIDGET(ui->window), "td-theme-light"));

    check_saving(ui, &fake, ctrl);

    /* Live preview presentation regression: mailbox frame clears black_placeholder & presents. */
    tdc_ui_show_page(ui, TDC_UI_PAGE_CAPTURE);
    pump_ms(80);
    {
        uint64_t t_now = (uint64_t)g_get_monotonic_time();
        TdcCommand scmd = { .kind = TDC_CMD_START_CAPTURE, .issued_at_us = t_now };
        assert(tdc_ui_dispatch(ui, &scmd) == TDC_OK);
        pump_ms(40);

        const TdcStateSnapshot *lsnap = tdc_controller_snapshot(ctrl);
        if (lsnap->operations[TDC_OP_PROBE].active) {
            TdcEvent pev = { 0 };
            pev.kind = TDC_EVENT_PROBE_COMPLETED;
            pev.origin = TDC_ORIGIN_CAPABILITY_PROBE;
            pev.token = lsnap->operations[TDC_OP_PROBE].token;
            pev.sequence = 1u;
            pev.observed_at_us = t_now + 500u;
            pev.data.capabilities.token = tdc_state_probe_token(lsnap);
            pev.data.capabilities.camera_supported = true;
            pev.data.capabilities.screen_supported = true;
            pev.data.capabilities.phone_mic_supported = true;
            pev.data.capabilities.camera_count = 1u;
            pev.data.capabilities.cameras[0].camera.kind = TDC_CAMERA_LOGICAL;
            snprintf(pev.data.capabilities.cameras[0].camera.camera_id, 16, "0");
            pev.data.capabilities.cameras[0].facing = TDC_CAMERA_FACING_BACK;
            pev.data.capabilities.cameras[0].size_count = 1u;
            pev.data.capabilities.cameras[0].sizes[0] = (TdcCaptureSize){ .size = { 64u, 64u }, .max_fps = 30u, .max_fps_known = true };
            pev.data.capabilities.display_count = 1u;
            pev.data.capabilities.displays[0].display_id = 0u;
            snprintf(pev.data.capabilities.displays[0].name, 64, "Built-in");
            tdc_fake_backend_emit(&fake, &pev);
            lsnap = tdc_controller_snapshot(ctrl);
        }
        assert(lsnap->operations[TDC_OP_SESSION].active);
        TdcOperationToken stok = lsnap->operations[TDC_OP_SESSION].token;

        TdcEvent started = { 0 };
        started.kind = TDC_EVENT_SESSION_STARTED;
        started.origin = TDC_ORIGIN_SESSION;
        started.token = stok;
        started.sequence = 1u;
        started.observed_at_us = t_now + 1000u;
        started.data.session_started.effective.valid = true;
        started.data.session_started.effective.token = tdc_state_session_token(lsnap);
        started.data.session_started.effective.applied_draft_rev = lsnap->active_plan.profile.draft_rev;
        started.data.session_started.effective.applied_validated_rev = lsnap->active_plan.profile.validated_rev;
        started.data.session_started.effective.actual = lsnap->active_plan.profile.requested;
        started.data.session_started.effective.start_options = lsnap->active_plan.start_options;
        started.data.session_started.video_epoch =
            (lsnap->revisions.video_epoch != TDC_GENERATION_NONE) ? lsnap->revisions.video_epoch : 1u;
        started.data.session_started.initial_size = (TdcSize){ 64u, 64u };
        started.data.session_started.video_enabled = true;
        started.data.session_started.audio_enabled = false;
        tdc_fake_backend_emit(&fake, &started);

        lsnap = tdc_controller_snapshot(ctrl);
        TdcEvent vframe = { 0 };
        vframe.kind = TDC_EVENT_VIDEO_FRAME_READY;
        vframe.origin = TDC_ORIGIN_VIDEO_PIPELINE;
        vframe.token = stok;
        vframe.sequence = 2u;
        vframe.observed_at_us = t_now + 2000u;
        vframe.data.video_frame.video_epoch = lsnap->revisions.video_epoch;
        vframe.data.video_frame.frame_sequence = 1u;
        vframe.data.video_frame.source_size = (TdcSize){ 64u, 64u };
        vframe.data.video_frame.keyframe = true;
        tdc_fake_backend_emit(&fake, &vframe);
        tdc_ui_app_notify_state_changed(ui);
        pump_ms(60);

        lsnap = tdc_controller_snapshot(ctrl);
        assert(lsnap->session == TDC_SESSION_LIVE);
        assert(lsnap->preview.black_placeholder);

        uint8_t *bgra = (uint8_t *)calloc(64u * 64u * 4u, 1u);
        assert(bgra != NULL);
        memset(bgra, 0xCC, 64u * 64u * 4u);
        TdcPreviewFrameDesc pdesc = { 0 };
        pdesc.kind = TDC_PREVIEW_KIND_CPU_BGRA;
        pdesc.path = TDC_DIAG_PREVIEW_MEMORY;
        pdesc.token = tdc_state_preview_token(lsnap);
        pdesc.frame_sequence = 1u;
        pdesc.size = (TdcSize){ 64u, 64u };
        pdesc.ready_at_us = t_now + 2500u;
        pdesc.payload.cpu.pixels = bgra;
        pdesc.payload.cpu.stride = 64u * 4u;
        pdesc.payload.cpu.bytes = 64u * 64u * 4u;

        TdcPreviewFrame *pf = tdc_preview_frame_create(&pdesc, free_test_preview_pixels, bgra);
        assert(pf != NULL);
        assert(tdc_preview_mailbox_publish(fake.mailbox, pf));
        tdc_preview_frame_unref(pf);

        tdc_ui_app_notify_preview_ready(ui);
        pump_ms(80);

        lsnap = tdc_controller_snapshot(ctrl);
        assert(lsnap->preview.has_presented_frame);
        assert(!lsnap->preview.black_placeholder);
        assert(!tdc_controller_presentation(ctrl).preview_black);

        /* Zooming keeps the picture until the next frame instead of blanking it. */
        GtkWidget *picture = find_type(ui->preview_widget, GTK_TYPE_PICTURE);
        assert(picture != NULL && gtk_picture_get_paintable(GTK_PICTURE(picture)) != NULL);
        TdcCommand zoom_cmd = { .kind = TDC_CMD_PATCH_SETTING };
        zoom_cmd.data.patch.setting = TDC_SETTING_DIGITAL_ZOOM;
        zoom_cmd.data.patch.value.digital_zoom = 2.0;
        assert(tdc_ui_dispatch(ui, &zoom_cmd) == TDC_OK);
        pump_ms(60);
        assert(gtk_picture_get_paintable(GTK_PICTURE(picture)) != NULL);

        TdcCommand stop_cmd = { .kind = TDC_CMD_STOP_CAPTURE, .issued_at_us = (uint64_t)g_get_monotonic_time() };
        assert(tdc_ui_dispatch(ui, &stop_cmd) == TDC_OK);
        pump_ms(40);
    }

    check_save_and_close(ui, &fake, ctrl);
    tdc_ui_app_destroy(ui);
    tdc_controller_destroy(ctrl);
    tdc_fake_backend_destroy(&fake);

    /* UI-G01: Zero unexpected GTK warnings or CSS errors */
    assert(g_unexpected_warnings == 0);
    *rc = 0;
    puts("test_ui_layout (UI-G01..UI-G15): PASS");
    g_application_quit(G_APPLICATION(gtk_app));
}

int main(void)
{
    char state_tmpl[] = "/tmp/tdc-ui-layout-XXXXXX";
    char *state_dir = mkdtemp(state_tmpl);
    if (state_dir != NULL) {
        setenv("XDG_STATE_HOME", state_dir, 1);
    }

    if (!gtk_init_check()) {
        puts("test_ui_layout: SKIP (no display available)");
        return 77;
    }

    g_log_set_default_handler(log_handler, NULL);

    int rc = 1;
    GtkApplication *app = gtk_application_new(
        "io.github.wellivea1.TuxDroidCapture.UiLayoutTest",
        G_APPLICATION_NON_UNIQUE);
    g_signal_connect(app, "activate", G_CALLBACK(on_activate), &rc);
    int app_rc = g_application_run(G_APPLICATION(app), 0, NULL);
    g_object_unref(app);

    if (state_dir != NULL) {
        char ini[512];
        snprintf(ini, sizeof(ini), "%s/tuxdroid-capture/window.ini", state_dir);
        unlink(ini);
        snprintf(ini, sizeof(ini), "%s/tuxdroid-capture", state_dir);
        rmdir(ini);
        rmdir(state_dir);
    }

    return (app_rc == 0 && rc == 0) ? 0 : 1;
}
