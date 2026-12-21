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
    uint8_t           *data;   /* Tight packed NV12 or I420 plane buffer */
    size_t             size;
} TdcDecodedFrame;

typedef struct TdcDecoderConfig {
    TdcWireCodec codec;
    bool         allow_vaapi;
    const char  *vaapi_device; /* NULL -> auto (/dev/dri/renderD128) */
} TdcDecoderConfig;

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
