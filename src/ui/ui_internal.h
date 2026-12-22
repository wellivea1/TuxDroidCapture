#ifndef TDC_UI_INTERNAL_H
#define TDC_UI_INTERNAL_H

#ifndef GDK_VERSION_MIN_REQUIRED
#define GDK_VERSION_MIN_REQUIRED GDK_VERSION_4_16
#endif

#include <gtk/gtk.h>

#include "tdc/backend.h"
#include "tdc/state.h"
#include "tdc/preview.h"
#include "tdc/composition.h"

G_BEGIN_DECLS

typedef struct TdcUiApp TdcUiApp;
typedef TdcUiApp TdcAppWindow;
typedef struct TdcUiTheme TdcUiTheme;
typedef struct TdcUiPreview TdcUiPreview;
typedef struct TdcUiShell TdcUiShell;

typedef enum TdcUiPage {
    TDC_UI_PAGE_CAPTURE = 0,
    TDC_UI_PAGE_MIXER,
    TDC_UI_PAGE_DEVICES,
    TDC_UI_PAGE_SETTINGS,
    TDC_UI_PAGE_DIAGNOSTICS,
    TDC_UI_PAGE_COUNT
} TdcUiPage;

typedef struct TdcUiStatus {
    GtkWidget *button;
    GtkWidget *dot;
    GtkLabel *category;
    GtkLabel *value;
    TdcDiagnosticStage stage;
} TdcUiStatus;

struct TdcPreviewTimingRow;

/*
 * The controller, backend and GtkApplication are borrowed.
 * The UI owns its window reference and private implementation objects.
 *
 * Builders and sync functions run on the owning GTK main context.
 * Every sync function receives the same borrowed snapshot and presentation.
 * Never retain a snapshot pointer across dispatch or a later controller call.
 *
 * Batch U2 builders may attach private state to their root using
 * g_object_set_data_full(). The shell creates the shared device chooser
 * and preview before calling the Capture page builder. That builder embeds
 * app->device_chooser and app->preview_widget exactly once.
 *
 * Batch U2 signal handlers must ignore programmatic updates while
 * app->syncing is true. They should use tdc_ui_dispatch() for all intents.
 */
struct TdcUiApp {
    GtkApplication *gtk_app;
    TdcController *controller;
    TdcBackend *backend;

    GtkApplicationWindow *window;
    GtkWidget *root;
    GtkWidget *navigation;
    GtkStackSwitcher *page_switcher;
    GtkStack *page_stack;

    GtkWidget *capture_page;
    GtkWidget *devices_page;
    GtkWidget *settings_page;
    GtkWidget *diagnostics_page;

    GtkWidget *device_chooser;
    GtkWidget *video_source;
    GtkWidget *video_source_camera;
    GtkWidget *video_source_screen;
    GtkWidget *preview_widget;
    GtkWindow *receiver_dialog;

    GtkWidget *output_strip;
    GtkWidget *action_band;
    GtkWidget *mixer_page;
    bool mix_flowing;
    /* Scene edits live in the embedded mixer. It keeps the flag current and
     * supplies the save hook, which returns true once nothing is unsaved. */
    bool mixer_unsaved;
    bool (*save_mixer)(void);
    /* Optional. Receives every presented preview frame. */
    void (*trace_preview)(TdcBackend *backend, const struct TdcPreviewTimingRow *row);
    GtkLabel *operation_label;
    GtkButton *details_button;
    GtkButton *primary_button;
    GtkCheckButton *mute_toggle;
    GtkButton *test_input_button;

    TdcUiStatus adb_status;
    TdcUiStatus capture_status;
    TdcUiStatus camera_status;
    TdcUiStatus mic_status;
    TdcUiStatus output_camera_status;
    TdcUiStatus output_mic_status;

    /* The diagnostics builder consumes this selection during sync. */
    TdcDiagnosticStage diagnostic_stage;

    TdcUiTheme *theme;
    TdcUiPreview *preview;
    TdcUiShell *shell;

    bool syncing;
    bool dispatching;
    bool closing;
};

/* Application lifecycle. Creation and destruction are main-context-only.
 * Notifications may originate on a producer thread. Stop all callbacks
 * into the UI before destroying the app.
 */
TdcUiApp *tdc_ui_app_create(GtkApplication *gtk_app,
                             TdcController *controller,
                             TdcBackend *backend,
                             const char *css_path);

void tdc_ui_app_notify_state_changed(TdcUiApp *app);
void tdc_ui_app_notify_preview_ready(TdcUiApp *app);
void tdc_ui_app_destroy(TdcUiApp *app);

TdcError tdc_ui_dispatch(TdcUiApp *app, const TdcCommand *cmd);
void tdc_ui_refresh_all(TdcUiApp *app);

/* Shared by every save control, so that they report the same state. */
void tdc_ui_save_settings(TdcUiApp *app);
const char *tdc_ui_save_status(const TdcStateSnapshot *snap,
                               const TdcPresentation *pres,
                               TdcStatusTone *tone);

void tdc_ui_show_page(TdcUiApp *app, TdcUiPage page);
void tdc_ui_show_diagnostics(TdcUiApp *app, TdcDiagnosticStage stage);

void tdc_ui_set_tone(GtkWidget *widget, TdcStatusTone tone);
void tdc_ui_set_accessible_name(GtkWidget *widget, const char *name);
void tdc_ui_notice(TdcUiApp *app, const char *message, TdcStatusTone tone);
void tdc_ui_set_compact_layout(TdcUiApp *app, bool compact);
GtkWidget *tdc_ui_width_clamp_new(GtkWidget *child, int max_width);
void tdc_ui_dropdown_set_ellipsized(GtkDropDown *drop, int max_chars);
void tdc_ui_capture_set_preview_hidden(TdcUiApp *app, bool hidden);

const char *tdc_ui_adb_label(TdcAdbStatus status);
const char *tdc_ui_capture_label(TdcCaptureStatus status);
const char *tdc_ui_camera_label(TdcCameraStatus status);
const char *tdc_ui_mic_label(TdcMicStatus status);
const char *tdc_ui_tone_class(TdcStatusTone tone);
const char *tdc_ui_error_label(TdcError error);

/* Theme management. A secondary window should call style_window after
 * installing its application-owned content and before being presented.
 */
void tdc_ui_theme_init(TdcUiApp *app, const char *css_path);
void tdc_ui_theme_set_scheme(TdcUiApp *app, TdcColorScheme scheme);
void tdc_ui_theme_style_window(TdcUiApp *app, GtkWindow *window);
void tdc_ui_theme_destroy(TdcUiApp *app);

/* The QR widget stores only the encoded modules. The payload is borrowed
 * for the duration of set_payload. Clear on completion, cancellation,
 * expiry, regeneration or removal of the pairing interface.
 */
#define TDC_UI_QR_MAX_BYTES 106u

GtkWidget *tdc_ui_qr_widget_new(void);
TdcError tdc_ui_qr_widget_set_payload(GtkWidget *widget,
                                       const char *payload,
                                       size_t length);
void tdc_ui_qr_widget_clear(GtkWidget *widget);

TdcError tdc_ui_qr_consume_payload(
    const char payload[TDC_QR_PAYLOAD_MAX],
    size_t length,
    void *user_data);

/* Shared preview instance, owned by the Capture page hierarchy. */
GtkWidget *tdc_ui_preview_widget_create(TdcUiApp *app);
void tdc_ui_preview_widget_sync(TdcUiApp *app,
                                 const TdcStateSnapshot *snap,
                                 const TdcPresentation *pres);
void tdc_ui_preview_widget_notify_ready(TdcUiApp *app);
void tdc_ui_preview_widget_update_visibility(TdcUiApp *app);
void tdc_ui_preview_widget_toggle(TdcUiApp *app);
bool tdc_ui_preview_widget_cancel_drag(TdcUiApp *app);
void tdc_ui_preview_widget_shutdown(TdcUiApp *app);

/* Batch U2 builders and synchronizers. */
GtkWidget *tdc_ui_device_chooser_create(TdcUiApp *app);
void tdc_ui_device_chooser_sync(TdcUiApp *app,
                                const TdcStateSnapshot *snap,
                                const TdcPresentation *pres);

GtkWidget *tdc_ui_capture_page_create(TdcUiApp *app);
void tdc_ui_capture_page_sync(TdcUiApp *app,
                              const TdcStateSnapshot *snap,
                              const TdcPresentation *pres);

GtkWidget *tdc_ui_devices_page_create(TdcUiApp *app);
void tdc_ui_devices_page_sync(TdcUiApp *app,
                              const TdcStateSnapshot *snap,
                              const TdcPresentation *pres);

GtkWidget *tdc_ui_settings_page_create(TdcUiApp *app);
void tdc_ui_settings_page_sync(TdcUiApp *app,
                               const TdcStateSnapshot *snap,
                               const TdcPresentation *pres);

GtkWidget *tdc_ui_diagnostics_page_create(TdcUiApp *app);
void tdc_ui_diagnostics_page_sync(TdcUiApp *app,
                                  const TdcStateSnapshot *snap,
                                  const TdcPresentation *pres);

/* A receiver dialog must clear app->receiver_dialog on destruction. */
void tdc_ui_receiver_dialog_present(TdcUiApp *app,
                                     TdcOutputKind initial_output);
void tdc_ui_receiver_dialog_sync(TdcUiApp *app,
                                 const TdcStateSnapshot *snap,
                                 const TdcPresentation *pres);

G_END_DECLS

#endif
