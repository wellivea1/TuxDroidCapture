#include "tdc/protocol.h"

#include <string.h>

static void put_u32_le(uint8_t *dst, uint32_t v) {
    dst[0] = (uint8_t)(v & 0xFFu);
    dst[1] = (uint8_t)((v >> 8) & 0xFFu);
    dst[2] = (uint8_t)((v >> 16) & 0xFFu);
    dst[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint32_t get_u32_le(const uint8_t *src) {
    return (uint32_t)src[0]
         | ((uint32_t)src[1] << 8)
         | ((uint32_t)src[2] << 16)
         | ((uint32_t)src[3] << 24);
}

static void put_u64_le(uint8_t *dst, uint64_t v) {
    put_u32_le(dst, (uint32_t)(v & 0xFFFFFFFFu));
    put_u32_le(dst + 4, (uint32_t)((v >> 32) & 0xFFFFFFFFu));
}

static uint64_t get_u64_le(const uint8_t *src) {
    return (uint64_t)get_u32_le(src) | ((uint64_t)get_u32_le(src + 4) << 32);
}

bool tdc_wire_frame_shape_valid(uint32_t width, uint32_t height) {
    if (width < TDC_FRAME_MIN_DIM || height < TDC_FRAME_MIN_DIM) {
        return false;
    }
    if (width > TDC_FRAME_MAX_DIM || height > TDC_FRAME_MAX_DIM) {
        return false;
    }
    if ((width & 1u) != 0u || (height & 1u) != 0u) {
        return false;
    }
    return (uint64_t)width * (uint64_t)height <= (uint64_t)TDC_FRAME_MAX_PIXELS;
}

static bool wire_codec_valid_for_stream(uint32_t stream, uint32_t codec) {
    if (stream == TDC_WIRE_STREAM_VIDEO) {
        return codec == TDC_WIRE_CODEC_H264
            || codec == TDC_WIRE_CODEC_H265
            || codec == TDC_WIRE_CODEC_AV1;
    }
    if (stream == TDC_WIRE_STREAM_AUDIO) {
        return codec == TDC_WIRE_CODEC_PCM_S16LE;
    }
    return false;
}

bool tdc_wire_header_valid(const TdcWireHeader *hdr) {
    if (hdr == NULL) {
        return false;
    }
    if (hdr->magic != TDC_EXPORT_MAGIC || hdr->version != TDC_EXPORT_VERSION) {
        return false;
    }
    if (hdr->stream > TDC_WIRE_STREAM_AUDIO || hdr->size > TDC_PACKET_MAX_PAYLOAD) {
        return false;
    }
    switch (hdr->type) {
    case TDC_WIRE_MSG_OPEN:
        if (!wire_codec_valid_for_stream(hdr->stream, hdr->codec)) {
            return false;
        }
        if (hdr->stream == TDC_WIRE_STREAM_VIDEO) {
            return tdc_wire_frame_shape_valid(hdr->width, hdr->height);
        }
        return hdr->sample_rate >= TDC_AUDIO_MIN_RATE
            && hdr->sample_rate <= TDC_AUDIO_MAX_RATE
            && hdr->channels >= 1u
            && hdr->channels <= TDC_AUDIO_MAX_CHANNELS;

    case TDC_WIRE_MSG_PACKET:
        return hdr->size > 0u;

    case TDC_WIRE_MSG_CLOSE:
    case TDC_WIRE_MSG_DISABLED:
        return hdr->size == 0u;

    case TDC_WIRE_MSG_HEARTBEAT:
        return hdr->size == 0u && hdr->stream == TDC_WIRE_STREAM_VIDEO;

    case TDC_WIRE_MSG_SESSION:
        return hdr->stream == TDC_WIRE_STREAM_VIDEO
            && hdr->size == 0u
            && tdc_wire_frame_shape_valid(hdr->width, hdr->height);

    default:
        return false;
    }
}

bool tdc_wire_sequence_next(bool has_prev, uint32_t prev_seq, uint32_t next_seq) {
    if (!has_prev) {
        return next_seq == 1u;
    }
    return next_seq == (uint32_t)(prev_seq + 1u);
}

void tdc_wire_header_encode(const TdcWireHeader *hdr, uint8_t buf[TDC_PACKET_HEADER_BYTES]) {
    put_u32_le(buf + 0,  hdr->magic);
    put_u32_le(buf + 4,  hdr->version);
    put_u32_le(buf + 8,  hdr->type);
    put_u32_le(buf + 12, hdr->stream);
    put_u32_le(buf + 16, hdr->codec);
    put_u32_le(buf + 20, hdr->width);
    put_u32_le(buf + 24, hdr->height);
    put_u32_le(buf + 28, hdr->sample_rate);
    put_u32_le(buf + 32, hdr->channels);
    put_u32_le(buf + 36, hdr->flags);
    put_u32_le(buf + 40, hdr->size);
    put_u32_le(buf + 44, hdr->sequence);
    put_u64_le(buf + 48, (uint64_t)hdr->pts_us);
}

void tdc_wire_header_decode(const uint8_t buf[TDC_PACKET_HEADER_BYTES], TdcWireHeader *out) {
    memset(out, 0, sizeof(*out));
    out->magic       = get_u32_le(buf + 0);
    out->version     = get_u32_le(buf + 4);
    out->type        = get_u32_le(buf + 8);
    out->stream      = get_u32_le(buf + 12);
    out->codec       = get_u32_le(buf + 16);
    out->width       = get_u32_le(buf + 20);
    out->height      = get_u32_le(buf + 24);
    out->sample_rate = get_u32_le(buf + 28);
    out->channels    = get_u32_le(buf + 32);
    out->flags       = get_u32_le(buf + 36);
    out->size        = get_u32_le(buf + 40);
    out->sequence    = get_u32_le(buf + 44);
    out->pts_us      = (int64_t)get_u64_le(buf + 48);
}
