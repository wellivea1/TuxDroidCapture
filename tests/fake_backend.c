#include "fake_backend.h"

#include <string.h>

static TdcFakeBackend *as_fake(TdcBackend *backend)
{
    return (TdcFakeBackend *)backend;
}

static void fake_set_event_sink(TdcBackend *backend,
                                TdcBackendEventSinkFn sink,
                                void *user_data)
{
    TdcFakeBackend *f = as_fake(backend);
    f->sink = sink;
    f->sink_user_data = user_data;
}

static TdcError fake_submit(TdcBackend *backend, const TdcRequest *request)
{
    TdcFakeBackend *f = as_fake(backend);
    if (request == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    /* Always consume & scrub transient pairing secret even on injected failure. */
    bool consumed_secret = false;
    if (request->kind == TDC_REQ_PAIR_CODE && request->data.pair_code.secret != NULL) {
        TdcPairingSecret *sec = tdc_pairing_secret_take(request->data.pair_code.secret);
        if (sec != NULL) {
            consumed_secret = true;
            tdc_pairing_secret_scrub(sec);
        }
    } else if (request->kind == TDC_REQ_PAIR_QR_WAIT && request->data.pair_qr.secret != NULL) {
        TdcPairingSecret *sec = tdc_pairing_secret_take(request->data.pair_qr.secret);
        if (sec != NULL) {
            consumed_secret = true;
            tdc_pairing_secret_scrub(sec);
        }
    }

    if (f->next_submit_error != TDC_OK) {
        TdcError err = f->next_submit_error;
        f->next_submit_error = TDC_OK;
        return err;
    }

    if (f->request_count < TDC_FAKE_MAX_REQUESTS) {
        TdcFakeSubmittedRequest *slot = &f->requests[f->request_count++];
        memset(slot, 0, sizeof(*slot));
        slot->kind = request->kind;
        slot->token = request->token;
        slot->data = request->data;
        if (slot->kind == TDC_REQ_PAIR_CODE) {
            slot->data.pair_code.secret = NULL;
        } else if (slot->kind == TDC_REQ_PAIR_QR_WAIT) {
            slot->data.pair_qr.secret = NULL;
        }
        slot->consumed_secret = consumed_secret;
    }
    return TDC_OK;
}

static void fake_cancel(TdcBackend *backend, TdcOperationToken token)
{
    TdcFakeBackend *f = as_fake(backend);
    if (f->cancel_count < TDC_FAKE_MAX_CANCELS) {
        f->cancels[f->cancel_count++] = token;
    }
}

static void fake_publish_composition(TdcBackend *backend,
                                     const TdcComposition *composition)
{
    TdcFakeBackend *f = as_fake(backend);
    if (composition != NULL) {
        f->last_composition = *composition;
        f->composition_count++;
    }
}

static void fake_set_preview_visibility(TdcBackend *backend,
                                        bool active,
                                        TdcGeneration preview_vis_gen,
                                        TdcSize canvas_size)
{
    TdcFakeBackend *f = as_fake(backend);
    f->preview_active = active;
    f->preview_vis_gen = preview_vis_gen;
    f->preview_canvas = canvas_size;
    f->preview_vis_count++;
}

static void fake_set_mute(TdcBackend *backend, bool muted)
{
    TdcFakeBackend *f = as_fake(backend);
    f->muted = muted;
    f->mute_count++;
}

static void fake_invalidate_session_sync(TdcBackend *backend,
                                         TdcGeneration new_session_gen,
                                         TdcGeneration new_video_epoch,
                                         TdcGeneration new_preview_vis_gen,
                                         TdcVideoContentState next_video_state)
{
    TdcFakeBackend *f = as_fake(backend);
    f->invalidate_count++;
    f->last_session_gen = new_session_gen;
    f->last_video_epoch = new_video_epoch;
    f->last_invalidate_vis_gen = new_preview_vis_gen;
    f->last_video_content_state = next_video_state;

    if (f->mailbox != NULL) {
        tdc_preview_mailbox_invalidate(f->mailbox,
                                       new_session_gen,
                                       new_video_epoch,
                                       new_preview_vis_gen);
    }
}

static TdcPreviewMailbox *fake_preview_mailbox(TdcBackend *backend)
{
    TdcFakeBackend *f = as_fake(backend);
    return f->mailbox;
}

static void fake_shutdown(TdcBackend *backend)
{
    TdcFakeBackend *f = as_fake(backend);
    f->shutdown_called = true;
}

static const TdcBackendVtbl g_fake_vtbl = {
    .set_event_sink = fake_set_event_sink,
    .submit = fake_submit,
    .cancel = fake_cancel,
    .publish_composition = fake_publish_composition,
    .set_preview_visibility = fake_set_preview_visibility,
    .set_mute = fake_set_mute,
    .invalidate_session_sync = fake_invalidate_session_sync,
    .preview_mailbox = fake_preview_mailbox,
    .shutdown = fake_shutdown,
};

void tdc_fake_backend_init(TdcFakeBackend *fake)
{
    if (fake == NULL) {
        return;
    }
    memset(fake, 0, sizeof(*fake));
    fake->base.vtbl = &g_fake_vtbl;
    fake->mailbox = tdc_preview_mailbox_create(NULL, NULL);
}

void tdc_fake_backend_destroy(TdcFakeBackend *fake)
{
    if (fake == NULL) {
        return;
    }
    tdc_preview_mailbox_destroy(fake->mailbox);
    fake->mailbox = NULL;
}

void tdc_fake_backend_reset_log(TdcFakeBackend *fake)
{
    if (fake == NULL) {
        return;
    }
    fake->request_count = 0u;
    fake->cancel_count = 0u;
    fake->composition_count = 0u;
    fake->preview_vis_count = 0u;
    fake->mute_count = 0u;
    fake->invalidate_count = 0u;
}

void tdc_fake_backend_emit(TdcFakeBackend *fake, const TdcEvent *event)
{
    if (fake != NULL && fake->sink != NULL && event != NULL) {
        fake->sink(event, fake->sink_user_data);
    }
}

const TdcFakeSubmittedRequest *tdc_fake_backend_last_request(const TdcFakeBackend *fake)
{
    if (fake == NULL || fake->request_count == 0u) {
        return NULL;
    }
    return &fake->requests[fake->request_count - 1u];
}
