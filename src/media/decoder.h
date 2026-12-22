#ifndef TDC_DECODER_H
#define TDC_DECODER_H

#include "tdc/diagnostics.h"
#include "tdc/protocol.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Video decoder supporting VA-API hardware acceleration with deterministic
 * CPU software fallback (owned by Agent A; reconciled ARCHITECTURE.md §5.1).
 *
 * Key invariants:
 *   - Supports H.264, H.265 (HEVC), and AV1 from export protocol v4.
 *   - Tracks `awaiting_keyframe` cleanly across codec config / packet drops so
 *     corrupted reference slices are never published.
 *   - Always emits tight NV12 or I420 CPU-accessible frames in Phase 5/6 mode
 *     (via av_hwframe_transfer_data when VA-API is active), with explicit
 *     path/fallback reporting for Diagnostics.
 */

typedef struct TdcVideoDecoder TdcVideoDecoder;

typedef struct TdcDecodedFrame {
    uint32_t           width;
    uint32_t           height;
    int64_t            pts_us;
    TdcDiagVideoFormat format; /* TDC_DIAG_VIDEO_NV12 or TDC_DIAG_VIDEO_I420 */
    bool               keyframe;
    uint8_t           *data;   /* Tight packed NV12/I420 CPU buffer, or NULL when hw_frame != NULL */
    size_t             size;
    void              *hw_frame; /* Opaque ref-counted VA-API/DRM_PRIME handle (tdc_hw_frame_ref/unref) */
} TdcDecodedFrame;

typedef struct TdcDecoderConfig {
    TdcWireCodec codec;
    bool         allow_vaapi;
    bool         prefer_dmabuf; /* When true + VA-API active, emit zero-copy DRM_PRIME hw_frame */
    const char  *vaapi_device; /* NULL -> auto (/dev/dri/renderD128) */
} TdcDecoderConfig;

typedef struct TdcHwDmaBufPlanes {
    uint32_t width;
    uint32_t height;
    uint32_t plane_count; /* 2 for NV12 (Y + UV) */
    int      fds[2];      /* Borrowed DMA-BUF fds valid while hw_frame ref is held */
    uint32_t offsets[2];
    uint32_t pitches[2];
    uint64_t modifiers[2];
    uint64_t obj_sizes[2];
    uint32_t obj_indices[2];
} TdcHwDmaBufPlanes;

/* Reference-counted zero-copy hardware frame helpers (safe across threads). */
void *tdc_hw_frame_ref(void *hw_frame);
void  tdc_hw_frame_unref(void *hw_frame);
bool  tdc_hw_frame_get_dmabuf(const void *hw_frame, TdcHwDmaBufPlanes *out_planes);
bool  tdc_hw_frame_transfer_cpu_nv12(const void *hw_frame,
                                     uint8_t **io_buf,
                                     size_t *io_cap,
                                     size_t *out_size);

typedef void (*TdcDecodedFrameFn)(const TdcDecodedFrame *frame, void *user_data);

TdcVideoDecoder *tdc_video_decoder_create(const TdcDecoderConfig *cfg);
void             tdc_video_decoder_destroy(TdcVideoDecoder *dec);

/* Feeds an Annex-B / AV1 config packet (SPS/PPS/VPS/seq_hdr). Resets keyframe gate. */
bool tdc_video_decoder_set_config(TdcVideoDecoder *dec,
                                  const uint8_t *config_data,
                                  size_t config_size);

/* Marks stream discontinuous (e.g. packet drop); decoder drops delta frames until IDR. */
void tdc_video_decoder_request_keyframe(TdcVideoDecoder *dec);

/* Decodes one compressed video packet. Invokes on_frame for each produced frame.
 * Returns >= 0 (number of frames emitted) or < 0 on decode error. */
int tdc_video_decoder_decode(TdcVideoDecoder *dec,
                             const uint8_t *packet,
                             size_t packet_size,
                             int64_t pts_us,
                             bool is_keyframe,
                             TdcDecodedFrameFn on_frame,
                             void *user_data);

TdcDiagDecodePath   tdc_video_decoder_path(const TdcVideoDecoder *dec);
TdcDiagTransferPath tdc_video_decoder_transfer_path(const TdcVideoDecoder *dec);
TdcFallbackReason   tdc_video_decoder_fallback_reason(const TdcVideoDecoder *dec);
bool                tdc_video_decoder_awaiting_keyframe(const TdcVideoDecoder *dec);

#endif /* TDC_DECODER_H */
