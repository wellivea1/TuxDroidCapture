#ifndef TDC_FAKE_BACKEND_H
#define TDC_FAKE_BACKEND_H

#include "tdc/backend.h"

/*
 * Deterministic test double for TdcBackend (owned by Agent A).
 *
 * Used to test src/core/controller.c and src/ui/ without touching live ADB,
 * Avahi, PipeWire, or GPU drivers. Enforces all backend contract invariants:
 *   - Copies TdcRequest synchronously on submit().
 *   - Consumes & immediately scrubs TdcPairingSecret via tdc_pairing_secret_take()
 *     and tdc_pairing_secret_scrub() without retaining secret plaintext.
 *   - Synchronously invalidates the owned TdcPreviewMailbox inside
 *     invalidate_session_sync().
 */

#define TDC_FAKE_MAX_REQUESTS 64u
#define TDC_FAKE_MAX_CANCELS  64u

typedef struct TdcFakeSubmittedRequest {
    TdcRequestKind    kind;
    TdcOperationToken token;
    TdcRequestData    data;
    bool              consumed_secret;
} TdcFakeSubmittedRequest;

typedef struct TdcFakeBackend {
    TdcBackend              base;
    TdcBackendEventSinkFn   sink;
    void                   *sink_user_data;
    TdcPreviewMailbox      *mailbox;

    size_t                  request_count;
    TdcFakeSubmittedRequest requests[TDC_FAKE_MAX_REQUESTS];

    size_t                  cancel_count;
    TdcOperationToken       cancels[TDC_FAKE_MAX_CANCELS];

    uint32_t                composition_count;
    TdcComposition          last_composition;

    uint32_t                preview_vis_count;
    bool                    preview_active;
    TdcGeneration           preview_vis_gen;
    TdcSize                 preview_canvas;

    uint32_t                mute_count;
    bool                    muted;

    uint32_t                invalidate_count;
    TdcGeneration           last_session_gen;
    TdcGeneration           last_video_epoch;
    TdcGeneration           last_invalidate_vis_gen;
    TdcVideoContentState    last_video_content_state;

    bool                    shutdown_called;
    TdcError                next_submit_error;
} TdcFakeBackend;

void tdc_fake_backend_init(TdcFakeBackend *fake);
void tdc_fake_backend_destroy(TdcFakeBackend *fake);
void tdc_fake_backend_reset_log(TdcFakeBackend *fake);

/* Dispatches an event into the controller's registered event sink. */
void tdc_fake_backend_emit(TdcFakeBackend *fake, const TdcEvent *event);

/* Returns the most recently submitted request (or NULL if none). */
const TdcFakeSubmittedRequest *tdc_fake_backend_last_request(const TdcFakeBackend *fake);

#endif /* TDC_FAKE_BACKEND_H */
