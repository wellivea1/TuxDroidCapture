#define _POSIX_C_SOURCE 200809L

#include "tdc/preview.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

struct TdcPreviewFrame {
    _Atomic uint32_t         refs;
    TdcPreviewFrameDesc      desc;
    TdcPreviewFrameReleaseFn release_fn;
    void                    *release_user_data;
};

struct TdcPreviewMailbox {
    pthread_mutex_t   lock;
    TdcPreviewFrame  *latest;
    TdcGeneration     min_session_gen;
    TdcGeneration     min_video_epoch;
    TdcGeneration     min_preview_vis_gen;
    TdcPreviewWakeFn  wake_fn;
    void             *wake_user_data;
};

TdcPreviewFrame *tdc_preview_frame_create(const TdcPreviewFrameDesc *desc,
                                          TdcPreviewFrameReleaseFn release_fn,
                                          void *release_user_data) {
    if (desc == NULL) {
        return NULL;
    }
    TdcPreviewFrame *f = calloc(1u, sizeof(*f));
    if (f == NULL) {
        return NULL;
    }
    atomic_init(&f->refs, 1u);
    f->desc = *desc;
    f->release_fn = release_fn;
    f->release_user_data = release_user_data;
    return f;
}

TdcPreviewFrame *tdc_preview_frame_ref(TdcPreviewFrame *frame) {
    if (frame == NULL) {
        return NULL;
    }
    atomic_fetch_add_explicit(&frame->refs, 1u, memory_order_relaxed);
    return frame;
}

void tdc_preview_frame_unref(TdcPreviewFrame *frame) {
    if (frame == NULL) {
        return;
    }
    if (atomic_fetch_sub_explicit(&frame->refs, 1u, memory_order_acq_rel) == 1u) {
        if (frame->release_fn != NULL) {
            frame->release_fn(frame, frame->release_user_data);
        }
        free(frame);
    }
}

const TdcPreviewFrameDesc *tdc_preview_frame_desc(const TdcPreviewFrame *frame) {
    return (frame != NULL) ? &frame->desc : NULL;
}

TdcPreviewMailbox *tdc_preview_mailbox_create(TdcPreviewWakeFn wake_fn,
                                              void *wake_user_data) {
    TdcPreviewMailbox *m = calloc(1u, sizeof(*m));
    if (m == NULL) {
        return NULL;
    }
    if (pthread_mutex_init(&m->lock, NULL) != 0) {
        free(m);
        return NULL;
    }
    m->wake_fn = wake_fn;
    m->wake_user_data = wake_user_data;
    return m;
}

void tdc_preview_mailbox_destroy(TdcPreviewMailbox *mailbox) {
    if (mailbox == NULL) {
        return;
    }
    pthread_mutex_lock(&mailbox->lock);
    TdcPreviewFrame *drop = mailbox->latest;
    mailbox->latest = NULL;
    pthread_mutex_unlock(&mailbox->lock);
    tdc_preview_frame_unref(drop);
    pthread_mutex_destroy(&mailbox->lock);
    free(mailbox);
}

static bool token_passes_fence(const TdcPreviewMailbox *m, TdcPreviewToken tok) {
    if (tok.session_gen < m->min_session_gen) {
        return false;
    }
    if (tok.session_gen == m->min_session_gen && tok.video_epoch < m->min_video_epoch) {
        return false;
    }
    if (tok.preview_vis_gen < m->min_preview_vis_gen) {
        return false;
    }
    return true;
}

bool tdc_preview_mailbox_publish(TdcPreviewMailbox *mailbox,
                                 TdcPreviewFrame *frame) {
    if (mailbox == NULL || frame == NULL) {
        return false;
    }
    TdcPreviewWakeFn wake = NULL;
    void *wake_data = NULL;
    TdcPreviewFrame *old = NULL;
    bool accepted = false;

    pthread_mutex_lock(&mailbox->lock);
    if (token_passes_fence(mailbox, frame->desc.token)) {
        old = mailbox->latest;
        mailbox->latest = tdc_preview_frame_ref(frame);
        accepted = true;
        wake = mailbox->wake_fn;
        wake_data = mailbox->wake_user_data;
    }
    pthread_mutex_unlock(&mailbox->lock);

    tdc_preview_frame_unref(old);
    if (accepted && wake != NULL) {
        wake(wake_data);
    }
    return accepted;
}

void tdc_preview_mailbox_invalidate(TdcPreviewMailbox *mailbox,
                                    TdcGeneration min_session_gen,
                                    TdcGeneration min_video_epoch,
                                    TdcGeneration min_preview_vis_gen) {
    if (mailbox == NULL) {
        return;
    }
    pthread_mutex_lock(&mailbox->lock);
    if (min_session_gen > mailbox->min_session_gen) {
        mailbox->min_session_gen = min_session_gen;
        mailbox->min_video_epoch = min_video_epoch;
    } else if (min_session_gen == mailbox->min_session_gen
               && min_video_epoch > mailbox->min_video_epoch) {
        mailbox->min_video_epoch = min_video_epoch;
    }
    if (min_preview_vis_gen > mailbox->min_preview_vis_gen) {
        mailbox->min_preview_vis_gen = min_preview_vis_gen;
    }
    TdcPreviewFrame *drop = mailbox->latest;
    mailbox->latest = NULL;
    pthread_mutex_unlock(&mailbox->lock);

    tdc_preview_frame_unref(drop);
}

TdcPreviewFrame *tdc_preview_mailbox_acquire(TdcPreviewMailbox *mailbox,
                                             TdcPreviewToken expected_token) {
    if (mailbox == NULL) {
        return NULL;
    }
    TdcPreviewFrame *out = NULL;
    pthread_mutex_lock(&mailbox->lock);
    if (mailbox->latest != NULL
        && token_passes_fence(mailbox, mailbox->latest->desc.token)
        && tdc_preview_token_same_stream(mailbox->latest->desc.token, expected_token)) {
        out = tdc_preview_frame_ref(mailbox->latest);
    }
    pthread_mutex_unlock(&mailbox->lock);
    return out;
}
