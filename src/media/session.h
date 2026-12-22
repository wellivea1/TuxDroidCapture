#ifndef TDC_MEDIA_SESSION_H
#define TDC_MEDIA_SESSION_H

#include "tdc/composition.h"
#include "tdc/events.h"
#include "tdc/preview.h"
#include "tdc/profiles.h"
#include "pw_internal.h"
#include "v4l2_sink.h"

#include <stdbool.h>
#include <stdint.h>

/*
 * Real Linux media capture session runner (Wave 4; owned by Agent A).
 *
 * Bridges Export Protocol v4 (from either a spawned scrcpy-tdc child process
 * OR an injected AF_UNIX fd for end-to-end testing) into:
 *   - FFmpeg video decode (VA-API / CPU fallback)
 *   - Stable-anchor av_clock + CLOCK_MONOTONIC timerfd pacing
 *   - Reference CPU composer (Agent B's TdcComposition math)
 *   - Generation-fenced TdcPreviewMailbox (BGRA preview frames)
 *   - Live PipeWire tuxdroid.camera (NV12) + tuxdroid.microphone (S16_LE 48kHz)
 *   - Optional v4l2loopback sink
 */

typedef struct TdcMediaSession TdcMediaSession;
struct TdcTimingCsv;

typedef void (*TdcSessionEventFn)(const TdcEvent *event, void *user_data);

typedef struct TdcMediaSessionDeps {
    TdcOutputManager  *outputs;            /* Borrowed, optional */
    TdcPreviewMailbox *preview_mailbox;    /* Borrowed, optional */
    TdcV4l2Sink       *v4l2_sink;          /* Borrowed, optional */
    TdcSessionEventFn  on_event;
    void              *event_user_data;
    const char        *scrcpy_exe;         /* Used only by tdc_media_session_start_process */
    const char        *scrcpy_server_path; /* Optional SCRCPY_SERVER_PATH override */
    const char        *adb_exe;            /* Optional ADB env override for scrcpy-tdc */
    const char        *shader_dir;         /* Optional dir containing *.spv for Vulkan GPU */
    bool               allow_vaapi;
    bool               prefer_dmabuf_preview; /* Opt-in zero-copy Vulkan -> GTK4 DMA-BUF preview */
    uint32_t           output_width;       /* Negotiated PipeWire target W (default 1280) */
    uint32_t           output_height;      /* Negotiated PipeWire target H (default 720) */
    TdcOperationToken  session_token;      /* Active TDC_OP_SESSION token (optional in tests) */
    TdcGeneration      initial_video_epoch;/* Starting video_epoch (defaults to 1 if 0) */
} TdcMediaSessionDeps;

/* Starts a session reading Export Protocol v4 packets from an already-connected
 * AF_UNIX fd (takes ownership of export_fd and closes it on stop/destroy). */
TdcMediaSession *tdc_media_session_start_fd(const TdcLaunchPlan *plan,
                                            const TdcComposition *initial_comp,
                                            const TdcMediaSessionDeps *deps,
                                            int export_fd);

/* Spawns scrcpy-tdc over an anonymous AF_UNIX SOCK_CLOEXEC socketpair (dup2 to fd 7)
 * and starts the media session. */
TdcMediaSession *tdc_media_session_start_process(const TdcLaunchPlan *plan,
                                                 const TdcComposition *initial_comp,
                                                 const TdcMediaSessionDeps *deps);

/* Opt-in numeric trace of every frame. Borrowed. Pass NULL before closing it. */
void tdc_media_session_set_timing(TdcMediaSession *session, struct TdcTimingCsv *timing);

/* Live zero-restart composition update (picked up on next rendered frame). */
void tdc_media_session_set_composition(TdcMediaSession *session,
                                       const TdcComposition *comp);

/* Fence both immediate and delayed handoffs before replacing the live gate. */
void tdc_media_session_revoke_video(TdcMediaSession *session);

/* Live preview visibility update (stops composing preview frames when hidden;
 * NEVER pauses PipeWire camera or microphone outputs). */
void tdc_media_session_set_preview_visibility(TdcMediaSession *session,
                                              bool active,
                                              TdcGeneration preview_vis_gen,
                                              TdcSize canvas_size);

/* Requests bounded stop, wakes reader/pacer immediately, terminates child if any,
 * joins worker thread, and frees resources. */
void tdc_media_session_stop_and_destroy(TdcMediaSession *session);

#endif /* TDC_MEDIA_SESSION_H */
