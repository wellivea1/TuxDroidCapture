#ifndef TDC_PROTOCOL_H
#define TDC_PROTOCOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * TuxDroid Capture Export Protocol v4 (scrcpy-tdc -> tuxdroid-capture).
 *
 * Transport: anonymous AF_UNIX SOCK_STREAM socketpair (SOCK_CLOEXEC, explicit
 * dup2 to --export-fd in child). Single serialized writer in scrcpy-tdc, single
 * reader in tuxdroid-capture.
 *
 * All multi-byte fields use explicit fixed-offset little-endian encoding.
 * No raw FFmpeg enum values, pointers, or compiler-dependent struct layouts
 * cross the process boundary.
 */

#define TDC_EXPORT_MAGIC          0x34434454u /* "TDC4" little-endian */
#define TDC_EXPORT_VERSION        4u
#define TDC_PACKET_HEADER_BYTES   56u
#define TDC_PACKET_MAX_PAYLOAD    (16u * 1024u * 1024u)
#define TDC_COALESCE_WRITE_MAX    (256u * 1024u)

#define TDC_FRAME_MIN_DIM         16u
#define TDC_FRAME_MAX_DIM         3840u
#define TDC_FRAME_MAX_PIXELS      (3840u * 2160u)
#define TDC_AUDIO_MIN_RATE        8000u
#define TDC_AUDIO_MAX_RATE        192000u
#define TDC_AUDIO_MAX_CHANNELS    8u

typedef enum TdcWireMsgType {
    TDC_WIRE_MSG_OPEN      = 1,
    TDC_WIRE_MSG_PACKET    = 2,
    TDC_WIRE_MSG_CLOSE     = 3,
    TDC_WIRE_MSG_DISABLED  = 4,
    TDC_WIRE_MSG_HEARTBEAT = 5,
    TDC_WIRE_MSG_SESSION   = 6
} TdcWireMsgType;

typedef enum TdcWireStream {
    TDC_WIRE_STREAM_VIDEO = 0,
    TDC_WIRE_STREAM_AUDIO = 1
} TdcWireStream;

typedef enum TdcWireCodec {
    TDC_WIRE_CODEC_NONE      = 0,
    TDC_WIRE_CODEC_H264      = 1,
    TDC_WIRE_CODEC_H265      = 2,
    TDC_WIRE_CODEC_AV1       = 3,
    TDC_WIRE_CODEC_PCM_S16LE = 16
} TdcWireCodec;

/* Bitflags for TdcWireHeader.flags */
#define TDC_WIRE_FLAG_KEYFRAME       0x00000001u
#define TDC_WIRE_FLAG_CLIENT_RESIZED 0x00000002u
#define TDC_WIRE_FLAG_CONFIG         0x80000000u

typedef struct TdcWireHeader {
    uint32_t magic;
    uint32_t version;
    uint32_t type;
    uint32_t stream;
    uint32_t codec;
    uint32_t width;
    uint32_t height;
    uint32_t sample_rate;
    uint32_t channels;
    uint32_t flags;
    uint32_t size;
    uint32_t sequence;
    int64_t  pts_us;
} TdcWireHeader;

/* Returns true if dimensions are even, within bounds, and <= 3840*2160 pixels. */
bool tdc_wire_frame_shape_valid(uint32_t width, uint32_t height);

/* Validates header invariants before allocating any payload buffer. */
bool tdc_wire_header_valid(const TdcWireHeader *hdr);

/* Validates wrapping monotonic sequence progression (first packet has seq==1). */
bool tdc_wire_sequence_next(bool has_prev, uint32_t prev_seq, uint32_t next_seq);

/* Fixed-offset little-endian serialization (buf must be >= TDC_PACKET_HEADER_BYTES). */
void tdc_wire_header_encode(const TdcWireHeader *hdr, uint8_t buf[TDC_PACKET_HEADER_BYTES]);
void tdc_wire_header_decode(const uint8_t buf[TDC_PACKET_HEADER_BYTES], TdcWireHeader *out);

#endif /* TDC_PROTOCOL_H */
