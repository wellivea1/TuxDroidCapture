#define _GNU_SOURCE

#include "linux_backend.h"
#include "adb_client.h"
#include "mdns_provider.h"
#include "platform_internal.h"
#include "pw_internal.h"
#include "pw_receiver.h"
#include "session.h"
#include "tdc/config.h"
#include "tdc/config_store.h"
#include "tdc/diagnostics.h"
#include "tdc/state.h"
#include "timing_csv.h"
#include "v4l2_sink.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define TDC_MAX_INFLIGHT_OPS 32u

typedef struct TdcInflightOp {
    bool              used;
    TdcOperationToken token;
    volatile int      cancel_flag;
    guint             timer_source_id;
} TdcInflightOp;

/* Hardware serial of an authorized wireless transport. ADB assigns a new
 * transport ID on every connection, so an entry never outlives its phone. */
typedef struct TdcKnownIdentity {
    char        serial[TDC_SERIAL_MAX];
    uint64_t    adb_transport_id;
    TdcDeviceId identity;
    bool        verified;
    uint64_t    retry_at_us;
} TdcKnownIdentity;

struct TdcLinuxBackend {
    TdcBackend             base;
    GMainContext          *main_ctx;
    TdcBackendEventSinkFn  sink;
    void                  *sink_user_data;
    const TdcController   *controller;

    TdcLinuxBackendWakeFn  on_state_event;
    TdcLinuxBackendWakeFn  on_preview_ready;
    void                  *hook_user_data;

    char                   config_path[TDC_STORE_PATH_MAX];
    char                   resolved_scrcpy_exe[TDC_PATH_MAX];
    char                   resolved_scrcpy_server[TDC_PATH_MAX];
    char                   resolved_shader_dir[TDC_PATH_MAX];
    TdcDependenciesConfig  deps_cfg;

    TdcOutputManager      *outputs;
    TdcPreviewMailbox     *mailbox;
    TdcAvahiBrowser       *avahi;
    TdcMediaSession       *session;
    TdcV4l2Sink           *v4l2_sink;
    TdcTimingCsv          *timing_csv;

    TdcComposition         last_composition;
    bool                   preview_active;
    TdcGeneration          preview_vis_gen;
    TdcSize                preview_canvas;

    pthread_mutex_t        ops_mu;
    TdcInflightOp          ops[TDC_MAX_INFLIGHT_OPS];
    TdcKnownIdentity       identities[TDC_MAX_DEVICES];
    size_t                 next_identity;
    TdcOperationToken      discovery_token;
    bool                   qr_active;
    bool                   qr_pair_launched;
    TdcOperationToken      qr_token;
    char                   qr_instance[TDC_QR_INSTANCE_MAX];
    uint64_t               qr_expires_at_us;
    TdcPairingSecret      *qr_secret;
    int                    qr_op_slot;
    guint                  poll_source_id;
    uint32_t               poll_tick_count;
    _Atomic bool           mdns_poll_inflight;
    _Atomic bool           devices_poll_inflight;
    _Atomic bool           preview_wake_queued;
    uint64_t               last_telemetry_ui_wake_us;
    _Atomic uint64_t       event_seq;
    _Atomic bool           shutting_down;
    _Atomic uint32_t       active_workers;
};

typedef struct MarshaledEvent {
    TdcLinuxBackend *backend;
    TdcEvent         event;
} MarshaledEvent;

static TdcLinuxBackend *as_linux(TdcBackend *b)
{
    return (TdcLinuxBackend *)b;
}

static void check_qr_wait_on_main(TdcLinuxBackend *b);
static void trigger_bg_discovery_poll(TdcLinuxBackend *b);
static void trigger_bg_devices_poll(TdcLinuxBackend *b);
static void close_v4l2_sink_and_notify(TdcLinuxBackend *b);

static gboolean deliver_event_on_main(gpointer data)
{
    MarshaledEvent *me = (MarshaledEvent *)data;
    TdcLinuxBackend *b = me->backend;
    if (!atomic_load_explicit(&b->shutting_down, memory_order_acquire)
        && b->sink != NULL) {
        /* Resolve active standing subscription tokens and strictly monotonic
         * sequences on the main context so concurrent Avahi + ADB mDNS + poll
         * batches never collide or fail as stale. */
        if (b->controller != NULL) {
            const TdcStateSnapshot *snap = tdc_controller_snapshot(b->controller);
            if (snap != NULL) {
                TdcOperationKind standing = TDC_OP_NONE;
                if (me->event.kind == TDC_EVENT_PW_NODE_CHANGED) {
                    standing = (me->event.data.pw_node.output == TDC_OUTPUT_CAMERA)
                                   ? TDC_OP_PW_CAMERA
                                   : TDC_OP_PW_MIC;
                } else if (me->event.kind == TDC_EVENT_V4L2_CHANGED) {
                    standing = TDC_OP_V4L2;
                } else if (me->event.kind == TDC_EVENT_TIMING_TRACE_CHANGED) {
                    standing = TDC_OP_DIAGNOSTICS;
                } else if (me->event.kind == TDC_EVENT_DISCOVERY_BATCH) {
                    standing = TDC_OP_DISCOVERY;
                } else if (me->event.kind == TDC_EVENT_DEVICE_INVENTORY) {
                    standing = TDC_OP_TRACK_DEVICES;
                }
                if (standing != TDC_OP_NONE && snap->operations[standing].active) {
                    me->event.token = snap->operations[standing].token;
                    me->event.sequence = snap->operations[standing].last_sequence + 1u;
                } else if (me->event.token.kind != TDC_OP_NONE
                           && (unsigned)me->event.token.kind < (unsigned)TDC_OP_COUNT
                           && snap->operations[me->event.token.kind].active
                           && tdc_operation_token_equal(
                                  me->event.token,
                                  snap->operations[me->event.token.kind].token)) {
                    me->event.sequence =
                        snap->operations[me->event.token.kind].last_sequence + 1u;
                }
            }
        }

        if (me->event.kind == TDC_EVENT_PAIR_COMPLETED) {
            pthread_mutex_lock(&b->ops_mu);
            if (b->qr_active
                && tdc_operation_token_equal(b->qr_token, me->event.token)) {
                b->qr_active = false;
                b->qr_pair_launched = false;
                b->qr_op_slot = -1;
                if (b->qr_secret != NULL) {
                    tdc_pairing_secret_scrub(b->qr_secret);
                    b->qr_secret = NULL;
                }
            }
            pthread_mutex_unlock(&b->ops_mu);
        }

        TdcSessionState prev_session = TDC_SESSION_STOPPED;
        if (b->controller != NULL) {
            const TdcStateSnapshot *pre_snap = tdc_controller_snapshot(b->controller);
            if (pre_snap != NULL) {
                prev_session = pre_snap->session;
            }
        }

        b->sink(&me->event, b->sink_user_data);

        /* Saved executable overrides apply from startup, and a rejected
         * override must not outlive its failed validation. */
        if ((me->event.kind == TDC_EVENT_CONFIG_LOADED
             || me->event.kind == TDC_EVENT_DEPENDENCIES_APPLIED)
            && b->controller != NULL) {
            const TdcStateSnapshot *applied = tdc_controller_snapshot(b->controller);
            if (applied != NULL && !applied->dependencies.applying) {
                b->deps_cfg = applied->config.dependencies;
                if (me->event.kind == TDC_EVENT_CONFIG_LOADED) {
                    const TdcVideoConfig *v = &applied->config.video;
                    tdc_outputs_prefer_camera_format(b->outputs, (TdcPreferredOutputFormat){
                        .width = v->preferred_width, .height = v->preferred_height,
                        .fps = v->preferred_fps,
                    });
                }
            }
        }

        /* Reap failed/stopped capture child immediately if no session op remains active. */
        if ((me->event.kind == TDC_EVENT_SESSION_FAILED
             || me->event.kind == TDC_EVENT_SESSION_STOPPED)
            && b->session != NULL) {
            bool keep_session = false;
            if (b->controller != NULL) {
                const TdcStateSnapshot *after = tdc_controller_snapshot(b->controller);
                if (after != NULL && after->operations[TDC_OP_SESSION].active) {
                    keep_session = true;
                }
            }
            if (!keep_session) {
                tdc_media_session_stop_and_destroy(b->session);
                b->session = NULL;
                close_v4l2_sink_and_notify(b);
            }
        }

        /* Advance QR wait state after discovery/pairing events settle. */
        check_qr_wait_on_main(b);

        if (me->event.kind == TDC_EVENT_PAIR_COMPLETED && me->event.error == TDC_OK) {
            if (b->avahi != NULL) {
                tdc_avahi_browser_refresh(b->avahi);
            }
            trigger_bg_discovery_poll(b);
            trigger_bg_devices_poll(b);
        } else if (me->event.kind == TDC_EVENT_CONNECT_COMPLETED
                   && me->event.error == TDC_OK) {
            trigger_bg_devices_poll(b);
        }

        if (b->on_state_event != NULL) {
            bool steady_telemetry = false;
            if (me->event.kind == TDC_EVENT_VIDEO_FRAME_READY
                || me->event.kind == TDC_EVENT_SESSION_HEARTBEAT
                || me->event.kind == TDC_EVENT_PCM_RECEIVED) {
                const TdcStateSnapshot *post_snap =
                    (b->controller != NULL) ? tdc_controller_snapshot(b->controller) : NULL;
                if (post_snap != NULL
                    && prev_session == TDC_SESSION_LIVE
                    && post_snap->session == TDC_SESSION_LIVE) {
                    steady_telemetry = true;
                }
            }
            uint64_t now_us = tdc_clock_monotonic_ns() / 1000ULL;
            if (!steady_telemetry
                || (now_us - b->last_telemetry_ui_wake_us) >= 500000ULL) {
                if (steady_telemetry) {
                    b->last_telemetry_ui_wake_us = now_us;
                }
                b->on_state_event(b->hook_user_data);
            }
        }
    }
    free(me);
    return G_SOURCE_REMOVE;
}

void tdc_linux_trace_preview(TdcBackend *backend, const TdcPreviewTimingRow *row)
{
    if (backend != NULL) {
        (void)tdc_timing_csv_write_preview(as_linux(backend)->timing_csv, row);
    }
}

static void emit_event_async(TdcLinuxBackend *b, const TdcEvent *ev)
{
    if (b == NULL || ev == NULL
        || atomic_load_explicit(&b->shutting_down, memory_order_acquire)) {
        return;
    }
    MarshaledEvent *me = (MarshaledEvent *)malloc(sizeof(*me));
    if (me == NULL) {
        return;
    }
    me->backend = b;
    me->event = *ev;
    if (me->event.sequence == 0u) {
        me->event.sequence = atomic_fetch_add_explicit(&b->event_seq, 1u, memory_order_relaxed) + 1u;
    }
    if (me->event.observed_at_us == 0u) {
        me->event.observed_at_us = tdc_clock_monotonic_ns() / 1000ULL;
    }
    /* Always schedule via idle source (never synchronous g_main_context_invoke)
     * so main-thread callers never re-enter tdc_controller_receive() synchronously. */
    GSource *src = g_idle_source_new();
    g_source_set_callback(src, deliver_event_on_main, me, NULL);
    g_source_attach(src, b->main_ctx);
    g_source_unref(src);
}

static gboolean wake_preview_on_main(gpointer data)
{
    TdcLinuxBackend *b = (TdcLinuxBackend *)data;
    atomic_store_explicit(&b->preview_wake_queued, false, memory_order_release);
    if (!atomic_load_explicit(&b->shutting_down, memory_order_acquire)
        && b->on_preview_ready != NULL) {
        b->on_preview_ready(b->hook_user_data);
    }
    return G_SOURCE_REMOVE;
}

static void on_mailbox_wake(void *user_data)
{
    TdcLinuxBackend *b = (TdcLinuxBackend *)user_data;
    if (b != NULL && b->on_preview_ready != NULL
        && !atomic_load_explicit(&b->shutting_down, memory_order_acquire)
        && !atomic_exchange_explicit(&b->preview_wake_queued, true, memory_order_acq_rel)) {
        /* Ahead of redraws, so that no frame is overwritten before it is queued. */
        GSource *src = g_idle_source_new();
        g_source_set_priority(src, G_PRIORITY_DEFAULT);
        g_source_set_callback(src, wake_preview_on_main, b, NULL);
        g_source_attach(src, b->main_ctx);
        g_source_unref(src);
    }
}

static void on_output_event(const TdcEvent *ev, void *user_data)
{
    TdcLinuxBackend *b = (TdcLinuxBackend *)user_data;
    if (b == NULL || ev == NULL) {
        return;
    }
    if (ev->kind == TDC_EVENT_PW_NODE_CHANGED && ev->token.kind == TDC_OP_NONE) {
        TdcEvent stamped = *ev;
        stamped.token.kind = (stamped.data.pw_node.output == TDC_OUTPUT_CAMERA)
                                 ? TDC_OP_PW_CAMERA
                                 : TDC_OP_PW_MIC;
        stamped.token.operation_rev = UINT64_C(1);
        emit_event_async(b, &stamped);
        return;
    }
    emit_event_async(b, ev);
}

static void on_avahi_batch(const TdcMdnsBatch *batch, uint64_t now_us, void *user_data)
{
    TdcLinuxBackend *b = (TdcLinuxBackend *)user_data;
    if (b == NULL || batch == NULL) {
        return;
    }
    pthread_mutex_lock(&b->ops_mu);
    TdcOperationToken tok = b->discovery_token;
    pthread_mutex_unlock(&b->ops_mu);
    if ((tok.kind != TDC_OP_DISCOVERY || tok.operation_rev == TDC_REVISION_NONE)
        && b->controller != NULL) {
        const TdcStateSnapshot *snap = tdc_controller_snapshot(b->controller);
        if (snap != NULL && snap->operations[TDC_OP_DISCOVERY].active) {
            tok = snap->operations[TDC_OP_DISCOVERY].token;
        }
    }
    if (tok.kind != TDC_OP_DISCOVERY || tok.operation_rev == TDC_REVISION_NONE) {
        return;
    }

    TdcEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = TDC_EVENT_DISCOVERY_BATCH;
    ev.origin = TDC_ORIGIN_AVAHI;
    ev.token = tok;
    ev.observed_at_us = now_us;
    ev.error = TDC_OK;
    ev.data.discovery = *batch;
    emit_event_async(b, &ev);
}

static int alloc_op_slot(TdcLinuxBackend *b, TdcOperationToken token)
{
    pthread_mutex_lock(&b->ops_mu);
    for (size_t i = 0u; i < TDC_MAX_INFLIGHT_OPS; ++i) {
        if (!b->ops[i].used) {
            b->ops[i].used = true;
            b->ops[i].token = token;
            b->ops[i].cancel_flag = 0;
            b->ops[i].timer_source_id = 0u;
            pthread_mutex_unlock(&b->ops_mu);
            return (int)i;
        }
    }
    pthread_mutex_unlock(&b->ops_mu);
    return -1;
}

static void release_op_slot(TdcLinuxBackend *b, int slot)
{
    if (slot < 0 || (size_t)slot >= TDC_MAX_INFLIGHT_OPS) {
        return;
    }
    pthread_mutex_lock(&b->ops_mu);
    b->ops[slot].used = false;
    b->ops[slot].cancel_flag = 0;
    b->ops[slot].timer_source_id = 0u;
    pthread_mutex_unlock(&b->ops_mu);
}

static const char *current_adb_exe(const TdcLinuxBackend *b)
{
    if (b->deps_cfg.adb.mode == TDC_DEPENDENCY_CUSTOM && b->deps_cfg.adb.path[0] != '\0') {
        return b->deps_cfg.adb.path;
    }
    return "adb";
}

static bool probe_file_mode(const char *path, int mode)
{
    return path != NULL && path[0] != '\0' && access(path, mode) == 0;
}

static bool probe_shader_dir(const char *dir)
{
    if (dir == NULL || dir[0] == '\0') {
        return false;
    }
    char probe[TDC_PATH_MAX];
    int n = snprintf(probe, sizeof(probe), "%s/scale.frag.spv", dir);
    return n > 0 && (size_t)n < sizeof(probe) && access(probe, R_OK) == 0;
}

static void resolve_bundled_paths(TdcLinuxBackend *b)
{
    char exe_dir[TDC_PATH_MAX];
    exe_dir[0] = '\0';
    ssize_t exe_len = readlink("/proc/self/exe", exe_dir, sizeof(exe_dir) - 1u);
    if (exe_len > 0) {
        exe_dir[exe_len] = '\0';
        char *slash = strrchr(exe_dir, '/');
        if (slash != NULL) {
            *slash = '\0';
        } else {
            exe_dir[0] = '\0';
        }
    }

    /* 1. scrcpy-tdc executable */
    if (exe_dir[0] != '\0') {
        static const char *const rel_scrcpy[] = {
            "%s/scrcpy-tdc",
            "%s/../scrcpy-tdc/scrcpy-tdc",
            "%s/../libexec/tuxdroid-capture/scrcpy-tdc",
        };
        for (size_t i = 0u; i < sizeof(rel_scrcpy) / sizeof(rel_scrcpy[0]); ++i) {
            char cand[TDC_PATH_MAX];
            int n = snprintf(cand, sizeof(cand), rel_scrcpy[i], exe_dir);
            if (n > 0 && (size_t)n < sizeof(cand) && probe_file_mode(cand, X_OK)) {
                (void)snprintf(b->resolved_scrcpy_exe, sizeof(b->resolved_scrcpy_exe), "%s", cand);
                break;
            }
        }
    }
    if (b->resolved_scrcpy_exe[0] == '\0') {
        static const char *const fallback_scrcpy[] = {
            "build/scrcpy-tdc/scrcpy-tdc",
            "./scrcpy-tdc",
            "/usr/libexec/tuxdroid-capture/scrcpy-tdc",
            "/usr/local/libexec/tuxdroid-capture/scrcpy-tdc",
        };
        for (size_t i = 0u; i < sizeof(fallback_scrcpy) / sizeof(fallback_scrcpy[0]); ++i) {
            if (probe_file_mode(fallback_scrcpy[i], X_OK)) {
                (void)snprintf(b->resolved_scrcpy_exe, sizeof(b->resolved_scrcpy_exe),
                               "%s", fallback_scrcpy[i]);
                break;
            }
        }
    }

    /* 2. scrcpy-server-tdc companion JAR */
    if (exe_dir[0] != '\0') {
        static const char *const rel_server[] = {
            "%s/scrcpy-server-tdc",
            "%s/../scrcpy-tdc/scrcpy-server-tdc",
            "%s/../android-server/scrcpy-server-tdc",
            "%s/../share/tuxdroid-capture/scrcpy-server-tdc",
        };
        for (size_t i = 0u; i < sizeof(rel_server) / sizeof(rel_server[0]); ++i) {
            char cand[TDC_PATH_MAX];
            int n = snprintf(cand, sizeof(cand), rel_server[i], exe_dir);
            if (n > 0 && (size_t)n < sizeof(cand) && probe_file_mode(cand, R_OK)) {
                (void)snprintf(b->resolved_scrcpy_server, sizeof(b->resolved_scrcpy_server), "%s", cand);
                break;
            }
        }
    }
    if (b->resolved_scrcpy_server[0] == '\0') {
        static const char *const fallback_server[] = {
            "build/scrcpy-tdc/scrcpy-server-tdc",
            "build/android-server/scrcpy-server-tdc",
            "/usr/share/tuxdroid-capture/scrcpy-server-tdc",
            "/usr/local/share/tuxdroid-capture/scrcpy-server-tdc",
        };
        for (size_t i = 0u; i < sizeof(fallback_server) / sizeof(fallback_server[0]); ++i) {
            if (probe_file_mode(fallback_server[i], R_OK)) {
                (void)snprintf(b->resolved_scrcpy_server, sizeof(b->resolved_scrcpy_server),
                               "%s", fallback_server[i]);
                break;
            }
        }
    }

    /* 3. Compiled SPIR-V shader directory */
    if (exe_dir[0] != '\0') {
        static const char *const rel_shaders[] = {
            "%s",
            "%s/shaders",
            "%s/../share/tuxdroid-capture/shaders",
        };
        for (size_t i = 0u; i < sizeof(rel_shaders) / sizeof(rel_shaders[0]); ++i) {
            char cand[TDC_PATH_MAX];
            int n = snprintf(cand, sizeof(cand), rel_shaders[i], exe_dir);
            if (n > 0 && (size_t)n < sizeof(cand) && probe_shader_dir(cand)) {
                (void)snprintf(b->resolved_shader_dir, sizeof(b->resolved_shader_dir), "%s", cand);
                break;
            }
        }
    }
    if (b->resolved_shader_dir[0] == '\0') {
        static const char *const fallback_shaders[] = {
            "build/meson",
            "/usr/share/tuxdroid-capture/shaders",
            "/usr/local/share/tuxdroid-capture/shaders",
        };
        for (size_t i = 0u; i < sizeof(fallback_shaders) / sizeof(fallback_shaders[0]); ++i) {
            if (probe_shader_dir(fallback_shaders[i])) {
                (void)snprintf(b->resolved_shader_dir, sizeof(b->resolved_shader_dir),
                               "%s", fallback_shaders[i]);
                break;
            }
        }
    }
}

static const char *current_scrcpy_exe(const TdcLinuxBackend *b)
{
    if (b->deps_cfg.scrcpy.mode == TDC_DEPENDENCY_CUSTOM && b->deps_cfg.scrcpy.path[0] != '\0') {
        return b->deps_cfg.scrcpy.path;
    }
    const char *env_exe = getenv("TDC_SCRCPY_PATH");
    if (probe_file_mode(env_exe, X_OK)) {
        return env_exe;
    }
    if (probe_file_mode(b->resolved_scrcpy_exe, X_OK)) {
        return b->resolved_scrcpy_exe;
    }
    return "scrcpy-tdc";
}

static const char *current_scrcpy_server_path(const TdcLinuxBackend *b)
{
    const char *env_srv = getenv("SCRCPY_SERVER_PATH");
    if (probe_file_mode(env_srv, R_OK)) {
        return env_srv;
    }
    if (probe_file_mode(b->resolved_scrcpy_server, R_OK)) {
        return b->resolved_scrcpy_server;
    }
    return NULL;
}

static const char *current_shader_dir(const TdcLinuxBackend *b)
{
    const char *env_dir = getenv("TDC_SHADER_DIR");
    if (env_dir != NULL && env_dir[0] != '\0' && access(env_dir, R_OK | X_OK) == 0) {
        return env_dir;
    }
    if (b->resolved_shader_dir[0] != '\0' && probe_shader_dir(b->resolved_shader_dir)) {
        return b->resolved_shader_dir;
    }
    return NULL;
}

typedef struct WorkerTask {
    TdcLinuxBackend  *backend;
    int               op_slot;
    TdcRequestKind    kind;
    TdcOperationToken token;
    TdcRequestData    data;
    TdcPairingSecret *owned_secret;
    char              adb_exe[TDC_PATH_MAX];
    char              scrcpy_exe[TDC_PATH_MAX];
    char              server_path[TDC_PATH_MAX];
    char              config_path[TDC_STORE_PATH_MAX];
    char             *preencoded_export;
    size_t            preencoded_export_len;
    bool              clear_mdns_inflight;
    bool              clear_devices_inflight;
} WorkerTask;

/* A Wi-Fi transport is listed by address only. Without the phone's own serial
 * its settings cannot be stored, restored or matched after a reconnect. */
static void resolve_wireless_identities(TdcLinuxBackend *b,
                                        const char *adb_exe,
                                        const volatile int *cancel_flag,
                                        TdcDeviceList *devices)
{
    for (size_t i = 0u; i < devices->count; ++i) {
        TdcDevice *d = &devices->devices[i];
        if (d->transport.kind != TDC_TRANSPORT_WIFI || d->state != TDC_DEV_AUTHORIZED
            || d->identity_verified || !d->transport.has_adb_transport_id) {
            continue;
        }

        uint64_t now_us = tdc_clock_monotonic_ns() / 1000ULL;
        TdcKnownIdentity known;
        bool found = false;
        pthread_mutex_lock(&b->ops_mu);
        for (size_t k = 0u; k < TDC_MAX_DEVICES && !found; ++k) {
            if (b->identities[k].adb_transport_id == d->transport.adb_transport_id
                && strcmp(b->identities[k].serial, d->transport.serial) == 0) {
                known = b->identities[k];
                found = true;
            }
        }
        pthread_mutex_unlock(&b->ops_mu);

        if (!found || (!known.verified && now_us >= known.retry_at_us)) {
            memset(&known, 0, sizeof(known));
            (void)snprintf(known.serial, sizeof(known.serial), "%s", d->transport.serial);
            known.adb_transport_id = d->transport.adb_transport_id;
            TdcError err = tdc_adb_read_identity(adb_exe, known.serial, 2000,
                                                 cancel_flag, &known.identity);
            if (err == TDC_ERR_CANCELED) {
                return;
            }
            known.verified = err == TDC_OK;
            known.retry_at_us = tdc_clock_monotonic_ns() / 1000ULL + 15000000ULL;

            pthread_mutex_lock(&b->ops_mu);
            size_t slot = TDC_MAX_DEVICES;
            for (size_t k = 0u; k < TDC_MAX_DEVICES; ++k) {
                if (strcmp(b->identities[k].serial, known.serial) == 0) {
                    slot = k;
                    break;
                }
            }
            if (slot == TDC_MAX_DEVICES) {
                slot = b->next_identity;
                b->next_identity = (slot + 1u) % TDC_MAX_DEVICES;
            }
            b->identities[slot] = known;
            pthread_mutex_unlock(&b->ops_mu);
        }

        if (known.verified) {
            d->identity = known.identity;
            d->identity_verified = true;
        }
    }
}

static void run_worker_task(WorkerTask *t)
{
    TdcLinuxBackend *b = t->backend;
    volatile int *cancel_flag = (t->op_slot >= 0) ? &b->ops[t->op_slot].cancel_flag : NULL;

    TdcEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.token = t->token;
    ev.observed_at_us = tdc_clock_monotonic_ns() / 1000ULL;

    switch (t->kind) {
    case TDC_REQ_CHECK_ADB: {
        ev.kind = TDC_EVENT_ADB_CHECKED;
        ev.origin = TDC_ORIGIN_ADB_GUARD;
        ev.error = tdc_adb_check_guard(t->adb_exe, 3000, cancel_flag, &ev.data.adb);
        emit_event_async(b, &ev);
        break;
    }
    case TDC_REQ_REFRESH_DEVICES: {
        ev.kind = TDC_EVENT_DEVICE_INVENTORY;
        ev.origin = TDC_ORIGIN_ADB_TRACKER;
        ev.error = tdc_adb_list_devices(t->adb_exe, 4000, cancel_flag, &ev.data.inventory);
        if (ev.error == TDC_OK) {
            resolve_wireless_identities(b, t->adb_exe, cancel_flag, &ev.data.inventory);
        }
        emit_event_async(b, &ev);
        break;
    }
    case TDC_REQ_REFRESH_DISCOVERY: {
        ev.kind = TDC_EVENT_DISCOVERY_BATCH;
        ev.origin = TDC_ORIGIN_ADB_MDNS;
        uint64_t now_us = tdc_clock_monotonic_ns() / 1000ULL;
        ev.error = tdc_adb_list_mdns(t->adb_exe, now_us, 60000000ULL, 4000, cancel_flag, &ev.data.discovery);
        emit_event_async(b, &ev);
        break;
    }
    case TDC_REQ_PROBE_DEVICE: {
        ev.kind = TDC_EVENT_PROBE_COMPLETED;
        ev.origin = TDC_ORIGIN_CAPABILITY_PROBE;
        ev.error = tdc_adb_probe_capabilities(t->scrcpy_exe,
                                              t->server_path[0] != '\0' ? t->server_path : NULL,
                                              t->adb_exe,
                                              t->data.probe_transport.serial,
                                              t->token.deps.probe,
                                              10000,
                                              cancel_flag,
                                              &ev.data.capabilities);
        emit_event_async(b, &ev);
        break;
    }
    case TDC_REQ_PAIR_CODE: {
        ev.kind = TDC_EVENT_PAIR_COMPLETED;
        ev.origin = TDC_ORIGIN_PAIR_EXECUTOR;
        ev.data.pair_completed.pairing_endpoint_id = t->data.pair_code.pairing_endpoint_id;
        ev.error = tdc_adb_pair_execute(t->adb_exe,
                                        &t->data.pair_code.pairing_endpoint,
                                        &t->owned_secret,
                                        15000,
                                        cancel_flag,
                                        &ev.data.pair_completed.result);
        emit_event_async(b, &ev);
        break;
    }
    case TDC_REQ_CONNECT: {
        ev.kind = TDC_EVENT_CONNECT_COMPLETED;
        ev.origin = TDC_ORIGIN_PAIR_EXECUTOR;
        ev.data.connect_completed.connect_endpoint_id = t->data.connect.endpoint_id;
        ev.error = tdc_adb_connect_endpoint(t->adb_exe,
                                            &t->data.connect.endpoint,
                                            10000,
                                            cancel_flag,
                                            &ev.data.connect_completed.result);
        emit_event_async(b, &ev);
        break;
    }
    case TDC_REQ_DISCONNECT: {
        ev.kind = TDC_EVENT_DISCONNECT_COMPLETED;
        ev.origin = TDC_ORIGIN_PAIR_EXECUTOR;
        ev.data.disconnected.transport_key = t->data.disconnect_transport.transport_key;
        ev.data.disconnected.transport_incarnation = t->data.disconnect_transport.transport_incarnation;
        ev.error = tdc_adb_disconnect_serial(t->adb_exe,
                                             t->data.disconnect_transport.serial,
                                             5000,
                                             cancel_flag);
        emit_event_async(b, &ev);
        break;
    }
    case TDC_REQ_LOAD_CONFIG: {
        ev.kind = TDC_EVENT_CONFIG_LOADED;
        ev.origin = TDC_ORIGIN_CONFIG_STORE;
        tdc_config_defaults(&ev.data.config_loaded.config);

        char *raw = NULL;
        size_t raw_len = 0u;
        char store_err[TDC_STORE_ERROR_MAX];
        TdcStoreStatus st = tdc_config_store_read(t->config_path, &raw, &raw_len, store_err);
        if (st == TDC_STORE_NOT_FOUND) {
            ev.data.config_loaded.report.status = TDC_CONFIG_MISSING;
            ev.data.config_loaded.report.source_schema_version = TDC_CONFIG_SCHEMA_VERSION;
            ev.error = TDC_OK;
        } else if (st == TDC_STORE_OK && raw != NULL) {
            ev.error = tdc_config_decode_toml(raw, raw_len,
                                              &ev.data.config_loaded.config,
                                              &ev.data.config_loaded.report);
            free(raw);
        } else {
            ev.data.config_loaded.report.status = TDC_CONFIG_READ_FAILED;
            ev.data.config_loaded.report.write_protected = true;
            ev.error = TDC_ERR_IO;
        }
        emit_event_async(b, &ev);
        break;
    }
    case TDC_REQ_SAVE_CONFIG: {
        ev.kind = TDC_EVENT_CONFIG_SAVED;
        ev.origin = TDC_ORIGIN_CONFIG_STORE;
        char *toml = (char *)malloc(TDC_CONFIG_TOML_MAX);
        if (toml == NULL) {
            ev.error = TDC_ERR_NO_MEMORY;
        } else {
            size_t toml_len = 0u;
            TdcError enc_err = tdc_config_encode_toml(&t->data.config_save.config,
                                                      toml, TDC_CONFIG_TOML_MAX, &toml_len);
            if (enc_err != TDC_OK) {
                ev.error = enc_err;
            } else {
                char store_err[TDC_STORE_ERROR_MAX];
                bool backup = t->data.config_save.backup_before_write;
                bool backed_up = false;
                if (backup) {
                    TdcStoreStatus bst = tdc_config_store_backup(
                        t->config_path, t->data.config_save.backup_from_version, store_err);
                    backed_up = (bst == TDC_STORE_OK || bst == TDC_STORE_NOT_FOUND);
                }
                /* Never replace an older-schema file that could not be backed up. */
                TdcStoreStatus wst = TDC_STORE_IO_ERROR;
                if (!backup || backed_up) {
                    wst = tdc_config_store_write_atomic(
                        t->config_path, toml, toml_len, store_err);
                }
                ev.error = (wst == TDC_STORE_OK) ? TDC_OK : TDC_ERR_IO;
                ev.data.config_saved.saved_rev = t->token.deps.config_rev;
                ev.data.config_saved.migration_backup_complete = backed_up;
            }
            free(toml);
        }
        emit_event_async(b, &ev);
        break;
    }
    case TDC_REQ_START_RECEIVER_TEST: {
        ev.kind = TDC_EVENT_RECEIVER_TEST_COMPLETED;
        ev.origin = TDC_ORIGIN_RECEIVER;
        TdcReceiverTestResult *res = &ev.data.receiver_test;
        res->token = t->token.deps.test;
        res->output = t->data.output_kind;
        res->evidence_tier = TDC_EVIDENCE_LOCAL_RECEIVER;

        uint64_t t0_us = tdc_clock_monotonic_ns() / 1000ULL;
        if (t->data.output_kind == TDC_OUTPUT_CAMERA) {
            TdcPwReceiver *rx = tdc_pw_receiver_start_video(TDC_PW_CAMERA_NODE_NAME);
            if (rx == NULL) {
                res->state = TDC_TEST_FAILED;
                res->error = TDC_ERR_PIPEWIRE;
            } else {
                res->evidence.node_opened = (TdcMetricBool){ TDC_MEASUREMENT_VALUE, true };
                TdcPwVideoRxStats vs;
                memset(&vs, 0, sizeof(vs));
                for (int i = 0; i < 40 && (cancel_flag == NULL || *cancel_flag == 0); ++i) {
                    tdc_pw_receiver_video_stats(rx, &vs);
                    if (vs.has_format && vs.frames_received >= 3u) break;
                    usleep(50000);
                }
                tdc_pw_receiver_stop(rx);

                if (cancel_flag != NULL && *cancel_flag != 0) {
                    res->state = TDC_TEST_CANCELED;
                    res->error = TDC_ERR_CANCELED;
                } else {
                    res->evidence.format_negotiated = (TdcMetricBool){ TDC_MEASUREMENT_VALUE, vs.has_format };
                    res->evidence.buffers_received = (TdcMetricBool){ TDC_MEASUREMENT_VALUE, vs.frames_received > 0u };
                    res->evidence.buffers_received_count = (TdcMetricU64){ TDC_MEASUREMENT_VALUE, vs.frames_received };
                    res->evidence.stopped_slate_verified = (TdcMetricBool){
                        TDC_MEASUREMENT_VALUE,
                        vs.frames_received > 0u && vs.last_luma_stddev > 0.5
                    };
                    res->state = (vs.has_format && vs.frames_received >= 1u)
                                     ? TDC_TEST_PASSED
                                     : TDC_TEST_INCONCLUSIVE;
                    res->error = TDC_OK;
                }
            }
        } else if (t->data.output_kind == TDC_OUTPUT_MICROPHONE) {
            TdcPwReceiver *rx = tdc_pw_receiver_start_audio(TDC_PW_MIC_NODE_NAME);
            if (rx == NULL) {
                res->state = TDC_TEST_FAILED;
                res->error = TDC_ERR_PIPEWIRE;
            } else {
                res->evidence.node_opened = (TdcMetricBool){ TDC_MEASUREMENT_VALUE, true };
                TdcPwAudioRxStats as;
                memset(&as, 0, sizeof(as));
                for (int i = 0; i < 40 && (cancel_flag == NULL || *cancel_flag == 0); ++i) {
                    tdc_pw_receiver_audio_stats(rx, &as);
                    if (as.has_format && as.buffers_received >= 4u) break;
                    usleep(40000);
                }
                tdc_pw_receiver_stop(rx);

                if (cancel_flag != NULL && *cancel_flag != 0) {
                    res->state = TDC_TEST_CANCELED;
                    res->error = TDC_ERR_CANCELED;
                } else {
                    res->evidence.format_negotiated = (TdcMetricBool){ TDC_MEASUREMENT_VALUE, as.has_format };
                    res->evidence.buffers_received = (TdcMetricBool){ TDC_MEASUREMENT_VALUE, as.buffers_received > 0u };
                    res->evidence.buffers_received_count = (TdcMetricU64){ TDC_MEASUREMENT_VALUE, as.buffers_received };
                    res->evidence.pcm_verified = (TdcMetricBool){ TDC_MEASUREMENT_VALUE, as.nonzero_buffers > 0u };
                    res->evidence.stopped_silence_verified = (TdcMetricBool){ TDC_MEASUREMENT_VALUE, as.silent_buffers > 0u };
                    res->state = (as.has_format && as.buffers_received >= 1u)
                                     ? TDC_TEST_PASSED
                                     : TDC_TEST_INCONCLUSIVE;
                    res->error = TDC_OK;
                }
            }
        } else {
            res->state = TDC_TEST_INCONCLUSIVE;
            res->error = TDC_ERR_UNSUPPORTED;
        }
        res->evidence.duration_us = (TdcMetricU64){
            TDC_MEASUREMENT_VALUE,
            (tdc_clock_monotonic_ns() / 1000ULL) - t0_us
        };
        ev.error = res->error;
        emit_event_async(b, &ev);
        break;
    }
    case TDC_REQ_EXPORT_DIAGNOSTICS: {
        ev.kind = TDC_EVENT_DIAGNOSTICS_EXPORTED;
        ev.origin = TDC_ORIGIN_DIAGNOSTICS;
        if (t->preencoded_export == NULL || t->data.export_diagnostics.path[0] == '\0') {
            ev.error = TDC_ERR_INVALID_ARGUMENT;
        } else {
            char store_err[TDC_STORE_ERROR_MAX];
            TdcStoreStatus wst = tdc_config_store_write_atomic(
                t->data.export_diagnostics.path,
                t->preencoded_export,
                t->preencoded_export_len,
                store_err);
            ev.error = (wst == TDC_STORE_OK) ? TDC_OK : TDC_ERR_IO;
        }
        emit_event_async(b, &ev);
        break;
    }
    case TDC_REQ_APPLY_DEPENDENCIES: {
        ev.kind = TDC_EVENT_DEPENDENCIES_APPLIED;
        ev.origin = TDC_ORIGIN_DEPENDENCIES;
        ev.data.dependencies.dependencies_rev = t->token.deps.dependencies_rev;
        ev.data.dependencies.validated = t->data.dependencies;
        const char *adb_path = (t->data.dependencies.adb.mode == TDC_DEPENDENCY_CUSTOM
                                && t->data.dependencies.adb.path[0] != '\0')
                                   ? t->data.dependencies.adb.path
                                   : "adb";
        const char *sc_path = (t->data.dependencies.scrcpy.mode == TDC_DEPENDENCY_CUSTOM
                               && t->data.dependencies.scrcpy.path[0] != '\0')
                                  ? t->data.dependencies.scrcpy.path
                                  : t->scrcpy_exe;
        ev.data.dependencies.managed_client_verified = (sc_path != NULL && access(sc_path, X_OK) == 0);
        ev.data.dependencies.server_verified = (t->server_path[0] != '\0' && access(t->server_path, R_OK) == 0);
        ev.error = tdc_adb_check_guard(adb_path, 3000, cancel_flag, &ev.data.dependencies.adb_guard);
        emit_event_async(b, &ev);
        break;
    }
    default:
        break;
    }

    free(t->preencoded_export);
    if (t->owned_secret != NULL) {
        tdc_pairing_secret_scrub(t->owned_secret);
        t->owned_secret = NULL;
    }
    if (t->clear_mdns_inflight) {
        atomic_store_explicit(&b->mdns_poll_inflight, false, memory_order_release);
    }
    if (t->clear_devices_inflight) {
        atomic_store_explicit(&b->devices_poll_inflight, false, memory_order_release);
    }
    release_op_slot(b, t->op_slot);
    atomic_fetch_sub_explicit(&b->active_workers, 1u, memory_order_release);
    free(t);
}

static void *worker_thread_entry(void *arg)
{
    run_worker_task((WorkerTask *)arg);
    return NULL;
}

static TdcError spawn_worker_with_slot(TdcLinuxBackend *b,
                                       int slot,
                                       TdcRequestKind kind,
                                       TdcOperationToken token,
                                       const TdcRequestData *data,
                                       TdcPairingSecret *owned_secret,
                                       bool clear_mdns,
                                       bool clear_devices)
{
    WorkerTask *task = (WorkerTask *)calloc(1u, sizeof(*task));
    if (task == NULL) {
        tdc_pairing_secret_scrub(owned_secret);
        if (clear_mdns) {
            atomic_store_explicit(&b->mdns_poll_inflight, false, memory_order_release);
        }
        if (clear_devices) {
            atomic_store_explicit(&b->devices_poll_inflight, false, memory_order_release);
        }
        release_op_slot(b, slot);
        return TDC_ERR_NO_MEMORY;
    }
    task->backend = b;
    task->op_slot = slot;
    task->kind = kind;
    task->token = token;
    if (data != NULL) {
        task->data = *data;
    }
    task->owned_secret = owned_secret;
    task->clear_mdns_inflight = clear_mdns;
    task->clear_devices_inflight = clear_devices;
    task->adb_exe[0] = '\0';
    (void)snprintf(task->adb_exe, sizeof(task->adb_exe), "%s", current_adb_exe(b));
    (void)snprintf(task->scrcpy_exe, sizeof(task->scrcpy_exe), "%s", current_scrcpy_exe(b));
    const char *srv = current_scrcpy_server_path(b);
    if (srv != NULL) {
        (void)snprintf(task->server_path, sizeof(task->server_path), "%s", srv);
    }
    (void)snprintf(task->config_path, sizeof(task->config_path), "%s", b->config_path);

    if (kind == TDC_REQ_EXPORT_DIAGNOSTICS && b->controller != NULL) {
        const TdcStateSnapshot *snap = tdc_controller_snapshot(b->controller);
        if (snap != NULL) {
            TdcRedactedDiagnostics red;
            if (tdc_redaction_build(&snap->diagnostics, &red) == TDC_OK) {
                size_t needed = 0u;
                (void)tdc_redaction_encode(&red, NULL, 0u, &needed);
                if (needed > 0u && needed <= TDC_DIAGNOSTIC_EXPORT_MAX) {
                    char *buf = (char *)malloc(needed + 1u);
                    if (buf != NULL) {
                        size_t out_len = 0u;
                        if (tdc_redaction_encode(&red, buf, needed + 1u, &out_len) == TDC_OK) {
                            task->preencoded_export = buf;
                            task->preencoded_export_len = out_len;
                        } else {
                            free(buf);
                        }
                    }
                }
            }
        }
    }

    atomic_fetch_add_explicit(&b->active_workers, 1u, memory_order_acq_rel);
    pthread_t th;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&th, &attr, worker_thread_entry, task) != 0) {
        pthread_attr_destroy(&attr);
        free(task->preencoded_export);
        tdc_pairing_secret_scrub(task->owned_secret);
        if (clear_mdns) {
            atomic_store_explicit(&b->mdns_poll_inflight, false, memory_order_release);
        }
        if (clear_devices) {
            atomic_store_explicit(&b->devices_poll_inflight, false, memory_order_release);
        }
        release_op_slot(b, slot);
        atomic_fetch_sub_explicit(&b->active_workers, 1u, memory_order_release);
        free(task);
        return TDC_ERR_INTERNAL;
    }
    pthread_attr_destroy(&attr);
    return TDC_OK;
}

static void trigger_bg_discovery_poll(TdcLinuxBackend *b)
{
    if (b == NULL || b->controller == NULL
        || atomic_load_explicit(&b->shutting_down, memory_order_acquire)) {
        return;
    }
    const TdcStateSnapshot *snap = tdc_controller_snapshot(b->controller);
    if (snap == NULL || !snap->operations[TDC_OP_DISCOVERY].active) {
        return;
    }
    if (snap->adb.state != TDC_ADB_GUARD_COMPATIBLE
        && snap->adb.state != TDC_ADB_GUARD_NO_SERVER) {
        return;
    }
    if (atomic_exchange_explicit(&b->mdns_poll_inflight, true, memory_order_acq_rel)) {
        return;
    }
    TdcOperationToken tok = snap->operations[TDC_OP_DISCOVERY].token;
    int slot = alloc_op_slot(b, tok);
    if (slot < 0) {
        atomic_store_explicit(&b->mdns_poll_inflight, false, memory_order_release);
        return;
    }
    (void)spawn_worker_with_slot(b, slot, TDC_REQ_REFRESH_DISCOVERY, tok,
                                 NULL, NULL, true, false);
}

static void trigger_bg_devices_poll(TdcLinuxBackend *b)
{
    if (b == NULL || b->controller == NULL
        || atomic_load_explicit(&b->shutting_down, memory_order_acquire)) {
        return;
    }
    const TdcStateSnapshot *snap = tdc_controller_snapshot(b->controller);
    if (snap == NULL || !snap->operations[TDC_OP_TRACK_DEVICES].active) {
        return;
    }
    if (snap->adb.state != TDC_ADB_GUARD_COMPATIBLE
        && snap->adb.state != TDC_ADB_GUARD_NO_SERVER) {
        return;
    }
    if (atomic_exchange_explicit(&b->devices_poll_inflight, true, memory_order_acq_rel)) {
        return;
    }
    TdcOperationToken tok = snap->operations[TDC_OP_TRACK_DEVICES].token;
    int slot = alloc_op_slot(b, tok);
    if (slot < 0) {
        atomic_store_explicit(&b->devices_poll_inflight, false, memory_order_release);
        return;
    }
    (void)spawn_worker_with_slot(b, slot, TDC_REQ_REFRESH_DEVICES, tok,
                                 NULL, NULL, false, true);
}

static void check_qr_wait_on_main(TdcLinuxBackend *b)
{
    if (b == NULL || b->controller == NULL
        || atomic_load_explicit(&b->shutting_down, memory_order_acquire)) {
        return;
    }

    pthread_mutex_lock(&b->ops_mu);
    if (!b->qr_active) {
        pthread_mutex_unlock(&b->ops_mu);
        return;
    }

    const TdcStateSnapshot *snap = tdc_controller_snapshot(b->controller);
    if (snap == NULL || !snap->operations[TDC_OP_PAIR].active
        || !tdc_operation_token_equal(snap->operations[TDC_OP_PAIR].token, b->qr_token)) {
        TdcPairingSecret *old_sec = b->qr_secret;
        int old_slot = b->qr_pair_launched ? -1 : b->qr_op_slot;
        b->qr_secret = NULL;
        b->qr_active = false;
        b->qr_pair_launched = false;
        b->qr_op_slot = -1;
        pthread_mutex_unlock(&b->ops_mu);
        tdc_pairing_secret_scrub(old_sec);
        if (old_slot >= 0) {
            release_op_slot(b, old_slot);
        }
        return;
    }

    if (b->qr_pair_launched) {
        pthread_mutex_unlock(&b->ops_mu);
        return;
    }

    uint64_t now_us = tdc_clock_monotonic_ns() / 1000ULL;
    if (b->qr_expires_at_us != 0u && now_us >= b->qr_expires_at_us) {
        TdcPairingSecret *old_sec = b->qr_secret;
        TdcOperationToken tok = b->qr_token;
        int old_slot = b->qr_op_slot;
        b->qr_secret = NULL;
        b->qr_active = false;
        b->qr_pair_launched = false;
        b->qr_op_slot = -1;
        pthread_mutex_unlock(&b->ops_mu);
        tdc_pairing_secret_scrub(old_sec);
        if (old_slot >= 0) {
            release_op_slot(b, old_slot);
        }
        TdcEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.kind = TDC_EVENT_PAIR_COMPLETED;
        ev.origin = TDC_ORIGIN_PAIR_EXECUTOR;
        ev.token = tok;
        ev.error = TDC_ERR_TIMEOUT;
        emit_event_async(b, &ev);
        return;
    }

    if (snap->pairing.method == TDC_PAIR_QR
        && snap->pairing.stage == TDC_PAIR_PAIRING
        && snap->pairing.pairing_endpoint_id != TDC_ENDPOINT_ID_NONE) {
        TdcEndpointId ep_id = snap->pairing.pairing_endpoint_id;
        TdcEndpoint ep;
        bool found = false;
        memset(&ep, 0, sizeof(ep));
        for (size_t i = 0u; i < snap->discovery.count; ++i) {
            if (snap->discovery.services[i].endpoint_id == ep_id
                && snap->discovery.services[i].type == TDC_MDNS_SERVICE_PAIRING
                && snap->discovery.services[i].change == TDC_MDNS_UPSERT) {
                ep = snap->discovery.services[i].endpoint;
                found = true;
                break;
            }
        }
        if (found) {
            TdcPairingSecret *pair_sec = tdc_pairing_secret_take(&b->qr_secret);
            TdcOperationToken tok = b->qr_token;
            int slot = b->qr_op_slot;
            b->qr_pair_launched = true;
            pthread_mutex_unlock(&b->ops_mu);

            TdcRequestData pdata;
            memset(&pdata, 0, sizeof(pdata));
            pdata.pair_code.pairing_endpoint = ep;
            pdata.pair_code.pairing_endpoint_id = ep_id;

            TdcError err = spawn_worker_with_slot(b, slot, TDC_REQ_PAIR_CODE,
                                                  tok, &pdata, pair_sec,
                                                  false, false);
            if (err != TDC_OK) {
                pthread_mutex_lock(&b->ops_mu);
                b->qr_active = false;
                b->qr_pair_launched = false;
                b->qr_op_slot = -1;
                pthread_mutex_unlock(&b->ops_mu);

                TdcEvent ev;
                memset(&ev, 0, sizeof(ev));
                ev.kind = TDC_EVENT_PAIR_COMPLETED;
                ev.origin = TDC_ORIGIN_PAIR_EXECUTOR;
                ev.token = tok;
                ev.data.pair_completed.pairing_endpoint_id = ep_id;
                ev.error = err;
                emit_event_async(b, &ev);
            }
            return;
        }
    }

    pthread_mutex_unlock(&b->ops_mu);
}

static gboolean on_qr_check_idle(gpointer data)
{
    TdcLinuxBackend *b = (TdcLinuxBackend *)data;
    check_qr_wait_on_main(b);
    return G_SOURCE_REMOVE;
}

static gboolean on_poll_tick(gpointer data)
{
    TdcLinuxBackend *b = (TdcLinuxBackend *)data;
    if (atomic_load_explicit(&b->shutting_down, memory_order_acquire)) {
        return G_SOURCE_REMOVE;
    }

    b->poll_tick_count++;
    check_qr_wait_on_main(b);

    if (b->controller == NULL) {
        return G_SOURCE_CONTINUE;
    }
    const TdcStateSnapshot *snap = tdc_controller_snapshot(b->controller);
    if (snap == NULL) {
        return G_SOURCE_CONTINUE;
    }

    TdcPairStage st = snap->pairing.stage;
    bool pair_busy = (st == TDC_PAIR_WAITING_FOR_SERVICE
                      || st == TDC_PAIR_PAIRING
                      || st == TDC_PAIR_CHECKING_AUTO_CONNECT
                      || st == TDC_PAIR_CHOOSING_ENDPOINT
                      || st == TDC_PAIR_CONNECTING
                      || st == TDC_PAIR_WAITING_FOR_AUTHORIZATION);

    if (pair_busy) {
        if (st == TDC_PAIR_WAITING_FOR_SERVICE
            || st == TDC_PAIR_CHECKING_AUTO_CONNECT) {
            trigger_bg_discovery_poll(b);
            if ((b->poll_tick_count % 4u) == 0u && b->avahi != NULL) {
                tdc_avahi_browser_refresh(b->avahi);
            }
        }
        if (st == TDC_PAIR_CHECKING_AUTO_CONNECT
            || st == TDC_PAIR_WAITING_FOR_AUTHORIZATION) {
            trigger_bg_devices_poll(b);
        }
    } else if ((b->poll_tick_count % 5u) == 0u) {
        trigger_bg_discovery_poll(b);
        trigger_bg_devices_poll(b);
    }
    /* Avahi announces a service once, but its record expires after a minute.
     * Browse again every 45 s so a phone that is still there stays listed. */
    if ((b->poll_tick_count % 60u) == 0u && b->avahi != NULL) {
        tdc_avahi_browser_refresh(b->avahi);
    }

    return G_SOURCE_CONTINUE;
}

typedef struct TimerFire {
    TdcLinuxBackend  *backend;
    int               op_slot;
    TdcOperationToken token;
} TimerFire;

static gboolean on_scheduled_timer(gpointer data)
{
    TimerFire *tf = (TimerFire *)data;
    TdcLinuxBackend *b = tf->backend;
    if (!atomic_load_explicit(&b->shutting_down, memory_order_acquire)) {
        TdcEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.origin = TDC_ORIGIN_TIMER;
        ev.token = tf->token;
        ev.observed_at_us = tdc_clock_monotonic_ns() / 1000ULL;
        ev.error = TDC_OK;
        switch (tf->token.kind) {
        case TDC_OP_RECONNECT:     ev.kind = TDC_EVENT_RECONNECT_DUE; break;
        case TDC_OP_RESTART_TIMER: ev.kind = TDC_EVENT_RESTART_DUE; break;
        default:                   ev.kind = TDC_EVENT_WATCHDOG; break;
        }
        ev.sequence = 1u;
        if (b->controller != NULL
            && (unsigned)tf->token.kind < (unsigned)TDC_OP_COUNT) {
            const TdcStateSnapshot *snap = tdc_controller_snapshot(b->controller);
            if (snap != NULL && snap->operations[tf->token.kind].active
                && tdc_operation_token_equal(tf->token, snap->operations[tf->token.kind].token)) {
                ev.sequence = snap->operations[tf->token.kind].last_sequence + 1u;
            }
        }
        if (b->sink != NULL) {
            b->sink(&ev, b->sink_user_data);
        }
        if (b->on_state_event != NULL) {
            b->on_state_event(b->hook_user_data);
        }
    }
    release_op_slot(b, tf->op_slot);
    return G_SOURCE_REMOVE;
}

static void linux_set_event_sink(TdcBackend *backend,
                                 TdcBackendEventSinkFn sink,
                                 void *user_data)
{
    TdcLinuxBackend *b = as_linux(backend);
    b->sink = sink;
    b->sink_user_data = user_data;
}

static void emit_v4l2_state(TdcLinuxBackend *b, const TdcV4l2Report *rep)
{
    if (b == NULL || rep == NULL) {
        return;
    }
    TdcEvent vev;
    memset(&vev, 0, sizeof(vev));
    vev.kind = TDC_EVENT_V4L2_CHANGED;
    vev.origin = TDC_ORIGIN_V4L2;
    vev.token.kind = TDC_OP_V4L2;
    vev.token.operation_rev = UINT64_C(1);
    vev.error = rep->error;
    vev.data.v4l2 = *rep;
    emit_event_async(b, &vev);
}

static void close_v4l2_sink_and_notify(TdcLinuxBackend *b)
{
    if (b == NULL || b->v4l2_sink == NULL) {
        return;
    }
    tdc_v4l2_sink_close(b->v4l2_sink);
    b->v4l2_sink = NULL;

    TdcV4l2Report rep;
    memset(&rep, 0, sizeof(rep));
    rep.state = TDC_V4L2_DISABLED;
    rep.error = TDC_OK;
    emit_v4l2_state(b, &rep);
}

static TdcV4l2Sink *open_v4l2_sink_auto(const char *preferred_dev,
                                        uint32_t width,
                                        uint32_t height,
                                        uint32_t fps,
                                        TdcV4l2Report *out_rep)
{
    TdcV4l2Report rep;
    memset(&rep, 0, sizeof(rep));
    rep.state = TDC_V4L2_UNAVAILABLE;

    TdcV4l2Sink *sink = NULL;
    if (preferred_dev != NULL && preferred_dev[0] != '\0') {
        sink = tdc_v4l2_sink_open_ex(preferred_dev, width, height, fps, &rep);
        if (sink != NULL) {
            if (out_rep != NULL) *out_rep = rep;
            return sink;
        }
    }

    /* If configured path is unavailable (e.g., loopback loaded on another /dev/videoN),
     * auto-discover an available writable v4l2loopback node (preferring TuxDroid Camera). */
    if (rep.state == TDC_V4L2_UNAVAILABLE) {
        TdcV4l2Inventory inv;
        if (tdc_v4l2_probe_inventory(&inv) == TDC_OK && inv.count > 0u) {
            for (int pass = 0; pass < 2 && sink == NULL; ++pass) {
                for (size_t i = 0u; i < inv.count; ++i) {
                    const TdcV4l2DeviceInfo *d = &inv.devices[i];
                    if (!d->writable || d->busy) {
                        continue;
                    }
                    bool is_tux = (strstr(d->card_label, "TuxDroid") != NULL);
                    if ((pass == 0 && !is_tux) || (pass == 1 && is_tux)) {
                        continue;
                    }
                    TdcV4l2Report try_rep;
                    sink = tdc_v4l2_sink_open_ex(d->path, width, height, fps, &try_rep);
                    if (sink != NULL) {
                        rep = try_rep;
                        break;
                    }
                }
            }
        }
    }

    if (out_rep != NULL) {
        *out_rep = rep;
    }
    return sink;
}

static TdcError linux_submit(TdcBackend *backend, const TdcRequest *request)
{
    TdcLinuxBackend *b = as_linux(backend);
    if (request == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    /* Always consume transient secret synchronously even on rejection/shutdown. */
    TdcPairingSecret *sec = NULL;
    if (request->kind == TDC_REQ_PAIR_CODE && request->data.pair_code.secret != NULL) {
        sec = tdc_pairing_secret_take(request->data.pair_code.secret);
    } else if (request->kind == TDC_REQ_PAIR_QR_WAIT && request->data.pair_qr.secret != NULL) {
        sec = tdc_pairing_secret_take(request->data.pair_qr.secret);
    }

    if (atomic_load_explicit(&b->shutting_down, memory_order_acquire)) {
        tdc_pairing_secret_scrub(sec);
        return TDC_ERR_INVALID_STATE;
    }

    /* Synchronous main-context handled requests */
    if (request->kind == TDC_REQ_REFRESH_DISCOVERY) {
        pthread_mutex_lock(&b->ops_mu);
        b->discovery_token = request->token;
        pthread_mutex_unlock(&b->ops_mu);
        if (b->avahi != NULL) {
            tdc_avahi_browser_refresh(b->avahi);
        }
    }

    if (request->kind == TDC_REQ_STOP_SESSION) {
        tdc_pairing_secret_scrub(sec);
        if (b->session != NULL) {
            tdc_media_session_stop_and_destroy(b->session);
            b->session = NULL;
        }
        close_v4l2_sink_and_notify(b);
        TdcEvent sev;
        memset(&sev, 0, sizeof(sev));
        sev.kind = TDC_EVENT_SESSION_STOPPED;
        sev.origin = TDC_ORIGIN_SESSION;
        sev.token = request->token;
        sev.error = TDC_OK;
        emit_event_async(b, &sev);
        return TDC_OK;
    }

    if (request->kind == TDC_REQ_START_SESSION) {
        tdc_pairing_secret_scrub(sec);
        if (b->session != NULL) {
            tdc_media_session_stop_and_destroy(b->session);
            b->session = NULL;
        }
        if (b->v4l2_sink != NULL) {
            tdc_v4l2_sink_close(b->v4l2_sink);
            b->v4l2_sink = NULL;
        }

        const TdcLaunchPlan *plan = &request->data.launch_plan;
        uint32_t out_w = (plan->start_options.preferred_output.width >= 16u)
                             ? plan->start_options.preferred_output.width
                             : 1280u;
        uint32_t out_h = (plan->start_options.preferred_output.height >= 16u)
                             ? plan->start_options.preferred_output.height
                             : 720u;
        uint32_t out_fps = (plan->start_options.preferred_output.fps >= 1u)
                               ? plan->start_options.preferred_output.fps
                               : 30u;

        tdc_outputs_prefer_camera_format(b->outputs, (TdcPreferredOutputFormat){
            .width = out_w, .height = out_h, .fps = out_fps,
        });
        if (plan->start_options.v4l2_enabled) {
            TdcV4l2Report vrep;
            b->v4l2_sink = open_v4l2_sink_auto(plan->start_options.v4l2_device,
                                               out_w, out_h, out_fps, &vrep);
            emit_v4l2_state(b, &vrep);
        }

        TdcGeneration init_video_epoch = UINT64_C(1);
        if (b->controller != NULL) {
            const TdcStateSnapshot *snap = tdc_controller_snapshot(b->controller);
            if (snap != NULL) {
                if (snap->revisions.video_epoch != TDC_GENERATION_NONE) {
                    init_video_epoch = snap->revisions.video_epoch;
                }
                if (snap->revisions.preview_vis_gen != TDC_GENERATION_NONE) {
                    b->preview_vis_gen = snap->revisions.preview_vis_gen;
                }
                if (snap->revisions.composition_rev != TDC_REVISION_NONE) {
                    b->last_composition.composition_rev = snap->revisions.composition_rev;
                }
            }
        }

        TdcMediaSessionDeps deps = {
            .outputs = b->outputs,
            .preview_mailbox = b->mailbox,
            .v4l2_sink = b->v4l2_sink,
            .on_event = on_output_event,
            .event_user_data = b,
            .scrcpy_exe = current_scrcpy_exe(b),
            .scrcpy_server_path = current_scrcpy_server_path(b),
            .adb_exe = current_adb_exe(b),
            .shader_dir = current_shader_dir(b),
            .allow_vaapi = true,
            .prefer_dmabuf_preview = true,
            .output_width = out_w,
            .output_height = out_h,
            .session_token = request->token,
            .initial_video_epoch = init_video_epoch,
        };
        b->session = tdc_media_session_start_process(plan, &b->last_composition, &deps);
        if (b->session == NULL) {
            TdcEvent fev;
            memset(&fev, 0, sizeof(fev));
            fev.kind = TDC_EVENT_SESSION_FAILED;
            fev.origin = TDC_ORIGIN_SESSION;
            fev.token = request->token;
            fev.error = TDC_ERR_LAUNCH_FAILED;
            emit_event_async(b, &fev);
            return TDC_ERR_LAUNCH_FAILED;
        }
        tdc_media_session_set_timing(b->session, b->timing_csv);
        tdc_media_session_set_preview_visibility(b->session,
                                                 b->preview_active,
                                                 b->preview_vis_gen,
                                                 b->preview_canvas);
        return TDC_OK;
    }

    if (request->kind == TDC_REQ_SET_TIMING_TRACE) {
        tdc_pairing_secret_scrub(sec);
        if (b->timing_csv != NULL) {
            tdc_media_session_set_timing(b->session, NULL);
            tdc_timing_csv_close(b->timing_csv);
            b->timing_csv = NULL;
        }
        bool enabled = false;
        TdcError err = TDC_OK;
        if (request->data.timing_trace.enabled) {
            b->timing_csv = tdc_timing_csv_open(request->data.timing_trace.path);
            if (b->timing_csv != NULL) {
                enabled = true;
                tdc_media_session_set_timing(b->session, b->timing_csv);
            } else {
                err = TDC_ERR_IO;
            }
        }
        TdcEvent tev;
        memset(&tev, 0, sizeof(tev));
        tev.kind = TDC_EVENT_TIMING_TRACE_CHANGED;
        tev.origin = TDC_ORIGIN_DIAGNOSTICS;
        tev.token = request->token;
        tev.error = err;
        tev.data.timing_trace.enabled = enabled;
        tev.data.timing_trace.rows = (TdcMetricU64){ TDC_MEASUREMENT_VALUE, 0u };
        emit_event_async(b, &tev);
        return err;
    }

    if (request->kind == TDC_REQ_SCHEDULE_TIMER) {
        tdc_pairing_secret_scrub(sec);
        int slot = alloc_op_slot(b, request->token);
        if (slot < 0) {
            return TDC_ERR_CAPACITY;
        }
        TimerFire *tf = (TimerFire *)calloc(1u, sizeof(*tf));
        if (tf == NULL) {
            release_op_slot(b, slot);
            return TDC_ERR_NO_MEMORY;
        }
        tf->backend = b;
        tf->op_slot = slot;
        tf->token = request->token;
        guint ms = (guint)(request->data.timer.delay_us / 1000ULL);
        if (ms == 0u) ms = 1u;

        GSource *src = g_timeout_source_new(ms);
        g_source_set_callback(src, on_scheduled_timer, tf, free);
        guint sid = g_source_attach(src, b->main_ctx);
        g_source_unref(src);

        pthread_mutex_lock(&b->ops_mu);
        b->ops[slot].timer_source_id = sid;
        pthread_mutex_unlock(&b->ops_mu);
        return TDC_OK;
    }

    if (request->kind == TDC_REQ_APPLY_DEPENDENCIES) {
        b->deps_cfg = request->data.dependencies;
    }

    if (request->kind == TDC_REQ_PAIR_QR_WAIT) {
        if (sec == NULL) {
            return TDC_ERR_INVALID_ARGUMENT;
        }
        int slot = alloc_op_slot(b, request->token);
        if (slot < 0) {
            tdc_pairing_secret_scrub(sec);
            return TDC_ERR_CAPACITY;
        }
        TdcPairingSecret *old_sec = NULL;
        int old_slot = -1;
        pthread_mutex_lock(&b->ops_mu);
        if (b->qr_active) {
            old_sec = b->qr_secret;
            if (!b->qr_pair_launched) {
                old_slot = b->qr_op_slot;
            }
        }
        b->qr_active = true;
        b->qr_pair_launched = false;
        b->qr_token = request->token;
        (void)snprintf(b->qr_instance, sizeof(b->qr_instance), "%s",
                       request->data.pair_qr.qr_instance);
        b->qr_expires_at_us = request->data.pair_qr.expires_at_us;
        b->qr_secret = sec;
        b->qr_op_slot = slot;
        pthread_mutex_unlock(&b->ops_mu);

        tdc_pairing_secret_scrub(old_sec);
        if (old_slot >= 0) {
            release_op_slot(b, old_slot);
        }

        if (b->avahi != NULL) {
            tdc_avahi_browser_refresh(b->avahi);
        }
        trigger_bg_discovery_poll(b);

        GSource *src = g_idle_source_new();
        g_source_set_callback(src, on_qr_check_idle, b, NULL);
        g_source_attach(src, b->main_ctx);
        g_source_unref(src);
        return TDC_OK;
    }

    int slot = alloc_op_slot(b, request->token);
    if (slot < 0) {
        tdc_pairing_secret_scrub(sec);
        return TDC_ERR_CAPACITY;
    }

    return spawn_worker_with_slot(b, slot, request->kind, request->token,
                                  &request->data, sec, false, false);
}

static void linux_cancel(TdcBackend *backend, TdcOperationToken token)
{
    TdcLinuxBackend *b = as_linux(backend);
    TdcPairingSecret *old_sec = NULL;
    int old_slot = -1;

    pthread_mutex_lock(&b->ops_mu);
    if (b->qr_active && tdc_operation_token_equal(b->qr_token, token)) {
        old_sec = b->qr_secret;
        b->qr_secret = NULL;
        if (!b->qr_pair_launched) {
            old_slot = b->qr_op_slot;
        }
        b->qr_active = false;
        b->qr_pair_launched = false;
        b->qr_op_slot = -1;
    }
    for (size_t i = 0u; i < TDC_MAX_INFLIGHT_OPS; ++i) {
        if (b->ops[i].used && tdc_operation_token_equal(b->ops[i].token, token)) {
            b->ops[i].cancel_flag = 1;
            if (b->ops[i].timer_source_id != 0u) {
                GSource *src = g_main_context_find_source_by_id(b->main_ctx, b->ops[i].timer_source_id);
                if (src != NULL) {
                    g_source_destroy(src);
                }
                b->ops[i].timer_source_id = 0u;
                b->ops[i].used = false;
            }
        }
    }
    pthread_mutex_unlock(&b->ops_mu);

    tdc_pairing_secret_scrub(old_sec);
    if (old_slot >= 0) {
        release_op_slot(b, old_slot);
    }
    if (token.kind == TDC_OP_SESSION) {
        if (b->session != NULL) {
            tdc_media_session_stop_and_destroy(b->session);
            b->session = NULL;
        }
        close_v4l2_sink_and_notify(b);
    }
}

static void linux_publish_composition(TdcBackend *backend, const TdcComposition *comp)
{
    TdcLinuxBackend *b = as_linux(backend);
    if (comp == NULL) {
        return;
    }
    b->last_composition = *comp;
    if (b->session != NULL) {
        tdc_media_session_set_composition(b->session, comp);
    }
}

static void linux_set_preview_visibility(TdcBackend *backend,
                                         bool active,
                                         TdcGeneration preview_vis_gen,
                                         TdcSize canvas_size)
{
    TdcLinuxBackend *b = as_linux(backend);
    b->preview_active = active;
    b->preview_vis_gen = preview_vis_gen;
    b->preview_canvas = canvas_size;
    if (!active && b->mailbox != NULL) {
        tdc_preview_mailbox_invalidate(b->mailbox, 0u, 0u, preview_vis_gen);
    }
    if (b->session != NULL) {
        tdc_media_session_set_preview_visibility(b->session, active, preview_vis_gen, canvas_size);
    }
}

static void linux_set_mute(TdcBackend *backend, bool muted)
{
    TdcLinuxBackend *b = as_linux(backend);
    if (b->outputs != NULL) {
        tdc_outputs_set_muted(b->outputs, muted);
    }
}

static void linux_invalidate_session_sync(TdcBackend *backend,
                                          TdcGeneration new_session_gen,
                                          TdcGeneration new_video_epoch,
                                          TdcGeneration new_preview_vis_gen,
                                          TdcVideoContentState next_video_state)
{
    TdcLinuxBackend *b = as_linux(backend);
    tdc_media_session_revoke_video(b->session);
    if (new_preview_vis_gen != TDC_GENERATION_NONE) {
        b->preview_vis_gen = new_preview_vis_gen;
    }
    if (b->mailbox != NULL) {
        tdc_preview_mailbox_invalidate(b->mailbox,
                                       new_session_gen,
                                       new_video_epoch,
                                       new_preview_vis_gen);
    }
    if (b->session != NULL && new_preview_vis_gen != TDC_GENERATION_NONE) {
        tdc_media_session_set_preview_visibility(b->session,
                                                 b->preview_active,
                                                 b->preview_vis_gen,
                                                 b->preview_canvas);
    }
    if (b->outputs != NULL) {
        tdc_outputs_set_video_gate(b->outputs,
                                   new_session_gen,
                                   new_video_epoch,
                                   next_video_state);
        if (next_video_state != TDC_VIDEO_CONTENT_LIVE_FRAME) {
            tdc_outputs_set_audio_gate(b->outputs, false, false);
        }
    }
}

static TdcPreviewMailbox *linux_preview_mailbox(TdcBackend *backend)
{
    return as_linux(backend)->mailbox;
}

static void linux_shutdown(TdcBackend *backend)
{
    TdcLinuxBackend *b = as_linux(backend);
    TdcPairingSecret *old_sec = NULL;
    atomic_store_explicit(&b->shutting_down, true, memory_order_release);

    if (b->poll_source_id != 0u) {
        GSource *psrc = g_main_context_find_source_by_id(b->main_ctx, b->poll_source_id);
        if (psrc != NULL) {
            g_source_destroy(psrc);
        }
        b->poll_source_id = 0u;
    }

    pthread_mutex_lock(&b->ops_mu);
    old_sec = b->qr_secret;
    b->qr_secret = NULL;
    b->qr_active = false;
    b->qr_pair_launched = false;
    b->qr_op_slot = -1;
    for (size_t i = 0u; i < TDC_MAX_INFLIGHT_OPS; ++i) {
        if (b->ops[i].used) {
            b->ops[i].cancel_flag = 1;
            if (b->ops[i].timer_source_id != 0u) {
                GSource *src = g_main_context_find_source_by_id(b->main_ctx, b->ops[i].timer_source_id);
                if (src != NULL) {
                    g_source_destroy(src);
                }
                b->ops[i].timer_source_id = 0u;
                b->ops[i].used = false;
            }
        }
    }
    pthread_mutex_unlock(&b->ops_mu);

    tdc_pairing_secret_scrub(old_sec);

    if (b->session != NULL) {
        tdc_media_session_stop_and_destroy(b->session);
        b->session = NULL;
    }
}

static const TdcBackendVtbl g_linux_vtbl = {
    .set_event_sink = linux_set_event_sink,
    .submit = linux_submit,
    .cancel = linux_cancel,
    .publish_composition = linux_publish_composition,
    .set_preview_visibility = linux_set_preview_visibility,
    .set_mute = linux_set_mute,
    .invalidate_session_sync = linux_invalidate_session_sync,
    .preview_mailbox = linux_preview_mailbox,
    .shutdown = linux_shutdown,
};

TdcLinuxBackend *tdc_linux_backend_create(const TdcLinuxBackendOpts *opts)
{
    TdcLinuxBackend *b = (TdcLinuxBackend *)calloc(1u, sizeof(*b));
    if (b == NULL) {
        return NULL;
    }
    b->base.vtbl = &g_linux_vtbl;
    b->main_ctx = (opts != NULL && opts->main_context != NULL)
                      ? g_main_context_ref(opts->main_context)
                      : g_main_context_ref(g_main_context_default());
    if (opts != NULL) {
        b->on_state_event = opts->on_state_event;
        b->on_preview_ready = opts->on_preview_ready;
        b->hook_user_data = opts->hook_user_data;
        if (opts->config_path != NULL && opts->config_path[0] != '\0') {
            (void)snprintf(b->config_path, sizeof(b->config_path), "%s", opts->config_path);
        }
    }
    if (b->config_path[0] == '\0') {
        char err[TDC_STORE_ERROR_MAX];
        (void)tdc_config_store_default_path(b->config_path, err);
    }

    resolve_bundled_paths(b);

    tdc_composition_defaults(&b->last_composition);
    b->preview_active = true;
    b->preview_vis_gen = 1u;
    b->preview_canvas = (TdcSize){1280u, 720u};

    pthread_mutex_init(&b->ops_mu, NULL);
    b->qr_op_slot = -1;
    atomic_init(&b->mdns_poll_inflight, false);
    atomic_init(&b->devices_poll_inflight, false);
    atomic_init(&b->preview_wake_queued, false);
    atomic_init(&b->event_seq, 0u);
    atomic_init(&b->shutting_down, false);
    atomic_init(&b->active_workers, 0u);

    b->mailbox = tdc_preview_mailbox_create(on_mailbox_wake, b);

    /* Same trace as Diagnostics, from the first frame. */
    const char *trace_dir = getenv("TDC_TIMING_TRACE");
    if (trace_dir != NULL && trace_dir[0] != '\0') {
        b->timing_csv = tdc_timing_csv_open(trace_dir);
    }

    if (opts == NULL || opts->enable_pipewire) {
        TdcOutputConfig ocfg;
        memset(&ocfg, 0, sizeof(ocfg));
        ocfg.preferred_video.width = 1280u;
        ocfg.preferred_video.height = 720u;
        ocfg.preferred_video.fps = 30u;
        b->outputs = tdc_outputs_create(&ocfg, on_output_event, b);
    }

    if (opts == NULL || opts->enable_avahi) {
        b->avahi = tdc_avahi_browser_create(b->main_ctx, on_avahi_batch, b);
    }

    GSource *psrc = g_timeout_source_new(750u);
    g_source_set_callback(psrc, on_poll_tick, b, NULL);
    b->poll_source_id = g_source_attach(psrc, b->main_ctx);
    g_source_unref(psrc);

    return b;
}

void tdc_linux_backend_destroy(TdcLinuxBackend *backend)
{
    if (backend == NULL) {
        return;
    }
    linux_shutdown(&backend->base);

    /* Bounded wait for detached workers to observe cancel_flag and exit cleanly. */
    for (int i = 0; i < 200; ++i) {
        if (atomic_load_explicit(&backend->active_workers, memory_order_acquire) == 0u) {
            break;
        }
        usleep(10000);
    }

    if (backend->avahi != NULL) {
        tdc_avahi_browser_destroy(backend->avahi);
        backend->avahi = NULL;
    }
    if (backend->v4l2_sink != NULL) {
        tdc_v4l2_sink_close(backend->v4l2_sink);
        backend->v4l2_sink = NULL;
    }
    if (backend->outputs != NULL) {
        tdc_outputs_destroy(backend->outputs);
        backend->outputs = NULL;
    }
    if (backend->timing_csv != NULL) {
        tdc_timing_csv_close(backend->timing_csv);
        backend->timing_csv = NULL;
    }
    if (backend->mailbox != NULL) {
        tdc_preview_mailbox_destroy(backend->mailbox);
        backend->mailbox = NULL;
    }
    if (backend->main_ctx != NULL) {
        g_main_context_unref(backend->main_ctx);
        backend->main_ctx = NULL;
    }
    pthread_mutex_destroy(&backend->ops_mu);
    free(backend);
}

TdcBackend *tdc_linux_backend_as_backend(TdcLinuxBackend *backend)
{
    return (backend != NULL) ? &backend->base : NULL;
}

void tdc_linux_backend_bind_controller(TdcLinuxBackend *backend,
                                       const struct TdcController *controller)
{
    if (backend != NULL) {
        backend->controller = controller;
    }
}

TdcOutputManager *tdc_linux_outputs(TdcLinuxBackend *backend)
{
    return backend->outputs;
}
