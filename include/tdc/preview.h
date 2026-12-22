#ifndef TDC_PREVIEW_H
#define TDC_PREVIEW_H

#include "tdc/types.h"
#include "tdc/revisions.h"
#include "tdc/diagnostics.h"

/*
 * Immutable refcounted preview frame contract (owned by Agent A).
 *
 * Producers (GPU submission owner or CPU reference composer) allocate and
 * publish TdcPreviewFrame instances into a latest-frame mailbox.
 * Consumers (GTK4 preview widget) retain a reference during snapshot and
 * release via tdc_preview_frame_unref(); the release callback returns GPU
 * resources/FDs to the owning backend thread for deferred retirement.
 *
 * No GTK, Vulkan, EGL, or PipeWire headers are exposed here.
 */

#define TDC_PREVIEW_MAX_PLANES 4u

typedef enum TdcPreviewKind {
    TDC_PREVIEW_KIND_CPU_BGRA = 0,
    TDC_PREVIEW_KIND_DMABUF,
    TDC_PREVIEW_KIND_GL_TEXTURE
} TdcPreviewKind;

typedef struct TdcPreviewPlane {
    int      fd;     /* DMA-BUF fd (>=0) for TDC_PREVIEW_KIND_DMABUF, else -1 */
    uint32_t offset;
    uint32_t stride;
} TdcPreviewPlane;

typedef struct TdcPreviewCpuData {
    const uint8_t *pixels; /* Tight or strided BGRA8888 (B,G,R,A in memory) */
    uint32_t       stride;
    size_t         bytes;
} TdcPreviewCpuData;

typedef struct TdcPreviewDmabufData {
    uint32_t        drm_fourcc;
    uint64_t        drm_modifier;
    uint32_t        plane_count;
    TdcPreviewPlane planes[TDC_PREVIEW_MAX_PLANES];
    int             acquire_sync_fd; /* >=0 if explicit sync file present, else -1 */
} TdcPreviewDmabufData;

typedef struct TdcPreviewGlData {
    uint32_t texture_id;
    uint32_t target;
    bool     y_inverted;
} TdcPreviewGlData;

typedef union TdcPreviewPayload {
    TdcPreviewCpuData    cpu;
    TdcPreviewDmabufData dmabuf;
    TdcPreviewGlData     gl;
} TdcPreviewPayload;

typedef struct TdcPreviewFrame TdcPreviewFrame;

typedef void (*TdcPreviewFrameReleaseFn)(TdcPreviewFrame *frame, void *user_data);

typedef struct TdcPreviewFrameDesc {
    TdcPreviewToken   token;
    uint64_t          frame_sequence;
    uint64_t          ready_at_us;
    TdcSize           size;
    TdcPreviewKind    kind;
    TdcDiagPreviewPath path;
    TdcPreviewPayload payload;
} TdcPreviewFrameDesc;

/* Allocates an immutable refcounted preview frame (initial refcount = 1). */
TdcPreviewFrame *tdc_preview_frame_create(const TdcPreviewFrameDesc *desc,
                                          TdcPreviewFrameReleaseFn release_fn,
                                          void *release_user_data);

/* Thread-safe atomic reference counting. */
TdcPreviewFrame *tdc_preview_frame_ref(TdcPreviewFrame *frame);
void             tdc_preview_frame_unref(TdcPreviewFrame *frame);

/* Immutable descriptor access (valid while caller holds a ref). */
const TdcPreviewFrameDesc *tdc_preview_frame_desc(const TdcPreviewFrame *frame);

/* Latest-frame mailbox shared between render producer and GTK preview consumer.
 * Publishing replaces any unread older frame immediately.
 * Invalidation clears the mailbox synchronously (e.g., on Stop/Hide/epoch bump).
 */
typedef struct TdcPreviewMailbox TdcPreviewMailbox;

typedef void (*TdcPreviewWakeFn)(void *user_data);

TdcPreviewMailbox *tdc_preview_mailbox_create(TdcPreviewWakeFn wake_fn,
                                              void *wake_user_data);
void               tdc_preview_mailbox_destroy(TdcPreviewMailbox *mailbox);

/* Producer submits a frame (takes a ref; rejects frames whose token is older
 * than the active minimum generation fence). */
bool tdc_preview_mailbox_publish(TdcPreviewMailbox *mailbox,
                                 TdcPreviewFrame *frame);

/* Synchronously invalidates the mailbox, drops any queued frame, and updates
 * the minimum eligible (session_gen, video_epoch, preview_vis_gen) fence. */
void tdc_preview_mailbox_invalidate(TdcPreviewMailbox *mailbox,
                                    TdcGeneration min_session_gen,
                                    TdcGeneration min_video_epoch,
                                    TdcGeneration min_preview_vis_gen);

/* Consumer takes a new ref to the latest eligible frame of the same stream as
 * expected_token, whatever its composition revision (returns NULL if none or if
 * fenced out). Caller releases via unref(). */
TdcPreviewFrame *tdc_preview_mailbox_acquire(TdcPreviewMailbox *mailbox,
                                             TdcPreviewToken expected_token);

#endif /* TDC_PREVIEW_H */
