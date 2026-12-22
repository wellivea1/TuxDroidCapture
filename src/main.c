#define _GNU_SOURCE

#include "linux_backend.h"
#include "platform_internal.h"
#include "tdc/commands.h"
#include "tdc/state.h"
#include "ui_internal.h"

#include <gtk/gtk.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

void tdc_agent_start(TdcUiApp *, TdcLinuxBackend *);
void tdc_agent_stop(void);

typedef struct TdcAppBootstrap {
    TdcLinuxBackend *backend;
    TdcController   *controller;
    TdcUiApp        *ui;
    bool             startup_pending;
    char             css_path[TDC_PATH_MAX];
} TdcAppBootstrap;

static uint64_t monotonic_us(void)
{
    return tdc_clock_monotonic_ns() / 1000ULL;
}

static void resolve_css_path(char out_path[TDC_PATH_MAX])
{
    out_path[0] = '\0';
    const char *env_css = getenv("TDC_CSS_PATH");
    if (env_css != NULL && env_css[0] != '\0' && access(env_css, R_OK) == 0) {
        (void)snprintf(out_path, TDC_PATH_MAX, "%s", env_css);
        return;
    }

    /* Check paths relative to the running executable (works from any CWD). */
    char exe_buf[TDC_PATH_MAX];
    ssize_t exe_len = readlink("/proc/self/exe", exe_buf, sizeof(exe_buf) - 1u);
    if (exe_len > 0) {
        exe_buf[exe_len] = '\0';
        char *slash = strrchr(exe_buf, '/');
        if (slash != NULL) {
            *slash = '\0';
            static const char *const rel_candidates[] = {
                "../../data/style.css",
                "../data/style.css",
                "../share/tuxdroid-capture/style.css",
            };
            for (size_t i = 0u; i < sizeof(rel_candidates) / sizeof(rel_candidates[0]); ++i) {
                char probe[TDC_PATH_MAX];
                int n = snprintf(probe, sizeof(probe), "%s/%s", exe_buf, rel_candidates[i]);
                if (n > 0 && (size_t)n < sizeof(probe) && access(probe, R_OK) == 0) {
                    (void)snprintf(out_path, TDC_PATH_MAX, "%s", probe);
                    return;
                }
            }
        }
    }

    static const char *const candidates[] = {
        "data/style.css",
        "/usr/share/tuxdroid-capture/style.css",
        "/usr/local/share/tuxdroid-capture/style.css",
    };
    for (size_t i = 0u; i < sizeof(candidates) / sizeof(candidates[0]); ++i) {
        if (access(candidates[i], R_OK) == 0) {
            (void)snprintf(out_path, TDC_PATH_MAX, "%s", candidates[i]);
            return;
        }
    }
}

/* Non-intrusive startup inventory: check ADB, refresh USB & wireless discovery.
 * Never initiates capture automatically (INV-01). Runs once the saved
 * configuration has been applied, so that a saved ADB override and the last
 * selected device are already known when the first inventory arrives. */
static void finish_startup(TdcAppBootstrap *boot)
{
    static const TdcCommandKind kinds[] = {
        TDC_CMD_CHECK_ADB, TDC_CMD_REFRESH_DEVICES, TDC_CMD_REFRESH_DISCOVERY
    };

    boot->startup_pending = false;
    for (size_t i = 0u; i < sizeof(kinds) / sizeof(kinds[0]); ++i) {
        TdcCommand cmd = { .kind = kinds[i], .issued_at_us = monotonic_us() };
        (void)tdc_ui_dispatch(boot->ui, &cmd);
    }
}

static void on_backend_state_event(void *user_data)
{
    TdcAppBootstrap *boot = (TdcAppBootstrap *)user_data;
    if (boot != NULL && boot->ui != NULL && boot->startup_pending) {
        const TdcStateSnapshot *snap = tdc_controller_snapshot(boot->controller);
        if (snap != NULL && !snap->operations[TDC_OP_CONFIG_LOAD].active) {
            finish_startup(boot);
        }
    }
    if (boot != NULL && boot->ui != NULL) {
        tdc_ui_app_notify_state_changed(boot->ui);
    }
}

static void on_backend_preview_ready(void *user_data)
{
    TdcAppBootstrap *boot = (TdcAppBootstrap *)user_data;
    if (boot != NULL && boot->ui != NULL) {
        tdc_ui_app_notify_preview_ready(boot->ui);
    }
}

static void on_gtk_activate(GtkApplication *gtk_app, gpointer user_data)
{
    TdcAppBootstrap *boot = (TdcAppBootstrap *)user_data;
    if (boot->ui != NULL && boot->ui->window != NULL) {
        gtk_window_present(GTK_WINDOW(boot->ui->window));
        return;
    }

    resolve_css_path(boot->css_path);

    TdcLinuxBackendOpts bopts = {
        .main_context = g_main_context_default(),
        .enable_pipewire = true,
        .enable_avahi = true,
        .config_path = NULL,
        .on_state_event = on_backend_state_event,
        .on_preview_ready = on_backend_preview_ready,
        .hook_user_data = boot,
    };

    boot->backend = tdc_linux_backend_create(&bopts);
    if (boot->backend == NULL) {
        g_printerr("tuxdroid-capture: failed to initialize Linux backend\n");
        g_application_quit(G_APPLICATION(gtk_app));
        return;
    }

    boot->controller = tdc_controller_create(tdc_linux_backend_as_backend(boot->backend));
    if (boot->controller == NULL) {
        g_printerr("tuxdroid-capture: failed to initialize state controller\n");
        tdc_linux_backend_destroy(boot->backend);
        boot->backend = NULL;
        g_application_quit(G_APPLICATION(gtk_app));
        return;
    }

    tdc_linux_backend_bind_controller(boot->backend, boot->controller);

    boot->ui = tdc_ui_app_create(gtk_app,
                                 boot->controller,
                                 tdc_linux_backend_as_backend(boot->backend),
                                 boot->css_path[0] != '\0' ? boot->css_path : NULL);
    if (boot->ui == NULL) {
        g_printerr("tuxdroid-capture: failed to create GTK4 window\n");
        g_application_quit(G_APPLICATION(gtk_app));
        return;
    }

    boot->ui->trace_preview = tdc_linux_trace_preview;
    tdc_agent_start(boot->ui,boot->backend);
    TdcCommand load = { .kind = TDC_CMD_RELOAD_CONFIG, .issued_at_us = monotonic_us() };
    boot->startup_pending = true;
    if (tdc_ui_dispatch(boot->ui, &load) != TDC_OK) {
        finish_startup(boot);
    }
}

static void on_gtk_shutdown(GtkApplication *gtk_app, gpointer user_data)
{
    (void)gtk_app;
    TdcAppBootstrap *boot = (TdcAppBootstrap *)user_data;

    if (boot->ui != NULL) {
        tdc_agent_stop();
        TdcUiApp *ui = boot->ui;
        boot->ui = NULL;
        tdc_ui_app_destroy(ui);
    }
    if (boot->controller != NULL) {
        TdcCommand shut = { .kind = TDC_CMD_SHUTDOWN, .issued_at_us = monotonic_us() };
        (void)tdc_controller_dispatch(boot->controller, &shut);
        tdc_controller_destroy(boot->controller);
        boot->controller = NULL;
    }
    if (boot->backend != NULL) {
        tdc_linux_backend_destroy(boot->backend);
        boot->backend = NULL;
    }
}

int main(int argc, char **argv)
{
    TdcAppBootstrap boot;
    memset(&boot, 0, sizeof(boot));

    GtkApplication *app = gtk_application_new("io.github.wellivea1.TuxDroidCapture",
                                              G_APPLICATION_DEFAULT_FLAGS);
    g_signal_connect(app, "activate", G_CALLBACK(on_gtk_activate), &boot);
    g_signal_connect(app, "shutdown", G_CALLBACK(on_gtk_shutdown), &boot);

    int status = g_application_run(G_APPLICATION(app), argc, argv);
    g_object_unref(app);
    return status;
}
