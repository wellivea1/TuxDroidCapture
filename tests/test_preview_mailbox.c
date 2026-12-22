#include "tdc/preview.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void on_wake(void *ud) {
    int *wakes = (int *)ud;
    (*wakes)++;
}

static void on_release(TdcPreviewFrame *frame, void *ud) {
    (void)frame;
    int *releases = (int *)ud;
    (*releases)++;
}

int main(void) {
    int wakes = 0;
    int releases = 0;
    TdcPreviewMailbox *mb = tdc_preview_mailbox_create(on_wake, &wakes);
    assert(mb != NULL);

    TdcPreviewFrameDesc d1;
    memset(&d1, 0, sizeof(d1));
    d1.token = (TdcPreviewToken){1u, 1u, 1u, 1u};
    d1.frame_sequence = 1u;
    d1.size = (TdcSize){1920u, 1080u};
    d1.kind = TDC_PREVIEW_KIND_CPU_BGRA;

    TdcPreviewFrame *f1 = tdc_preview_frame_create(&d1, on_release, &releases);
    assert(f1 != NULL);
    assert(tdc_preview_mailbox_publish(mb, f1));
    assert(wakes == 1);
    tdc_preview_frame_unref(f1); /* Mailbox holds sole ref now. */
    assert(releases == 0);

    /* Acquire with matching token succeeds; mismatched token returns NULL. */
    TdcPreviewFrame *got = tdc_preview_mailbox_acquire(mb, (TdcPreviewToken){1u, 1u, 1u, 1u});
    assert(got != NULL && tdc_preview_frame_desc(got)->frame_sequence == 1u);
    assert(tdc_preview_mailbox_acquire(mb, (TdcPreviewToken){1u, 2u, 1u, 1u}) == NULL);
    assert(tdc_preview_mailbox_acquire(mb, (TdcPreviewToken){1u, 1u, 1u, 2u}) == NULL);
    tdc_preview_frame_unref(got);

    /* A zoom step does not make the frame stale. */
    got = tdc_preview_mailbox_acquire(mb, (TdcPreviewToken){1u, 1u, 2u, 1u});
    assert(got != NULL);
    tdc_preview_frame_unref(got);
    assert(releases == 0);

    /* Synchronous Stop invalidation drops queued frame and rejects stale re-publish. */
    tdc_preview_mailbox_invalidate(mb, 2u, 1u, 2u);
    assert(releases == 1);
    assert(tdc_preview_mailbox_acquire(mb, (TdcPreviewToken){1u, 1u, 1u, 1u}) == NULL);

    TdcPreviewFrame *stale = tdc_preview_frame_create(&d1, on_release, &releases);
    assert(!tdc_preview_mailbox_publish(mb, stale));
    tdc_preview_frame_unref(stale);
    assert(releases == 2);

    /* New generation frame is accepted cleanly. */
    TdcPreviewFrameDesc d2 = d1;
    d2.token = (TdcPreviewToken){2u, 1u, 1u, 2u};
    d2.frame_sequence = 2u;
    TdcPreviewFrame *f2 = tdc_preview_frame_create(&d2, on_release, &releases);
    assert(tdc_preview_mailbox_publish(mb, f2));
    tdc_preview_frame_unref(f2);
    assert(wakes == 2 && releases == 2);

    tdc_preview_mailbox_destroy(mb);
    assert(releases == 3);
    printf("test_preview_mailbox: PASS\n");
    return 0;
}
