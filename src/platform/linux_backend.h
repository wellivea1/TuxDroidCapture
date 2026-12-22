#ifndef TDC_LINUX_BACKEND_H
#define TDC_LINUX_BACKEND_H

#include "tdc/backend.h"
#include "tdc/outputs.h"

#include <glib.h>
#include <stdbool.h>

/*
 * Production Linux TdcBackend implementation (owned by Agent A).
 *
 * Bridges TdcController (pure C17 main-context reducer) to real Linux OS
 * subsystems:
 *   - PipeWire virtual camera & microphone (src/output/pw_*.c)
 *   - Independent PipeWire local receiver test (src/receiver_test/pw_receiver.c)
 *   - Optional v4l2loopback sink & inventory probe (src/output/v4l2_*.c)
 *   - ADB CLI guard, inventory, mDNS, connect, disconnect, stdin-scrubbed pair (src/device/adb_client.c)
 *   - Native Avahi GLib mDNS browser (src/device/mdns_provider.c)
 *   - Atomic XDG TOML config store (src/platform/config_store.c + src/core/config_schema.c)
 *   - Real FFmpeg + av_clock + CPU composer media session (src/media/session.c)
 *   - Opt-in numeric timing CSV writer (src/media/timing_csv.c)
 *
 * All events are marshaled back onto `main_context` via g_main_context_invoke().
 */

typedef struct TdcLinuxBackend TdcLinuxBackend;

typedef void (*TdcLinuxBackendWakeFn)(void *user_data);

typedef struct TdcLinuxBackendOpts {
    GMainContext          *main_context;      /* NULL -> g_main_context_default() */
    bool                   enable_pipewire;   /* Create tuxdroid.camera + tuxdroid.microphone */
    bool                   enable_avahi;      /* Start Avahi GLib mDNS browser */
    const char            *config_path;       /* Optional override; NULL -> XDG default */
    TdcLinuxBackendWakeFn  on_state_event;    /* Optional UI refresh hook after sink delivery */
    TdcLinuxBackendWakeFn  on_preview_ready;  /* Optional UI preview wake hook */
    void                  *hook_user_data;
} TdcLinuxBackendOpts;

TdcLinuxBackend *tdc_linux_backend_create(const TdcLinuxBackendOpts *opts);
void             tdc_linux_backend_destroy(TdcLinuxBackend *backend);

/* Upcast to TdcBackend interface for tdc_controller_create(). */
TdcOutputManager *tdc_linux_outputs(TdcLinuxBackend *backend);
TdcBackend *tdc_linux_backend_as_backend(TdcLinuxBackend *backend);

/* Records one presented preview frame while a timing trace is active. Main thread only. */
struct TdcPreviewTimingRow;
void tdc_linux_trace_preview(TdcBackend *backend, const struct TdcPreviewTimingRow *row);

/* Optional read-only controller snapshot binding (main-context only) so
 * standing subscriptions (PipeWire camera/mic, V4L2, Avahi) always stamp
 * the exact active TdcOperationToken without hardcoded revisions. */
struct TdcController;
void tdc_linux_backend_bind_controller(TdcLinuxBackend *backend,
                                       const struct TdcController *controller);

#endif /* TDC_LINUX_BACKEND_H */
