#include "tdc/protocol.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_roundtrip(void) {
    TdcWireHeader in;
    memset(&in, 0, sizeof(in));
    in.magic       = TDC_EXPORT_MAGIC;
    in.version     = TDC_EXPORT_VERSION;
    in.type        = TDC_WIRE_MSG_OPEN;
    in.stream      = TDC_WIRE_STREAM_VIDEO;
    in.codec       = TDC_WIRE_CODEC_H264;
    in.width       = 1920u;
    in.height      = 1080u;
    in.flags       = TDC_WIRE_FLAG_CONFIG;
    in.size        = 42u;
    in.sequence    = 1u;
    in.pts_us      = -1234567890123LL;

    assert(tdc_wire_header_valid(&in));

    uint8_t wire[TDC_PACKET_HEADER_BYTES];
    tdc_wire_header_encode(&in, wire);

    /* Explicit LE magic bytes: "TDC4" */
    assert(wire[0] == 'T' && wire[1] == 'D' && wire[2] == 'C' && wire[3] == '4');

    TdcWireHeader out;
    tdc_wire_header_decode(wire, &out);
    assert(memcmp(&in, &out, sizeof(in)) == 0);
}

static void test_validation_edges(void) {
    TdcWireHeader h;
    memset(&h, 0, sizeof(h));
    h.magic   = TDC_EXPORT_MAGIC;
    h.version = TDC_EXPORT_VERSION;

    /* Valid heartbeat */
    h.type = TDC_WIRE_MSG_HEARTBEAT;
    assert(tdc_wire_header_valid(&h));
    h.size = 1u;
    assert(!tdc_wire_header_valid(&h));

    /* Oversized payload rejected before allocation */
    h.type = TDC_WIRE_MSG_PACKET;
    h.size = TDC_PACKET_MAX_PAYLOAD + 1u;
    assert(!tdc_wire_header_valid(&h));
    h.size = 0u;
    assert(!tdc_wire_header_valid(&h));
    h.size = 1024u;
    assert(tdc_wire_header_valid(&h));

    /* Odd dimensions / >4K pixels rejected */
    assert(tdc_wire_frame_shape_valid(3840u, 2160u));
    assert(tdc_wire_frame_shape_valid(2160u, 3840u));
    assert(!tdc_wire_frame_shape_valid(3840u, 3840u));
    assert(!tdc_wire_frame_shape_valid(1921u, 1080u));
    assert(!tdc_wire_frame_shape_valid(14u, 16u));

    /* Audio OPEN validation */
    memset(&h, 0, sizeof(h));
    h.magic       = TDC_EXPORT_MAGIC;
    h.version     = TDC_EXPORT_VERSION;
    h.type        = TDC_WIRE_MSG_OPEN;
    h.stream      = TDC_WIRE_STREAM_AUDIO;
    h.codec       = TDC_WIRE_CODEC_PCM_S16LE;
    h.sample_rate = 48000u;
    h.channels    = 2u;
    assert(tdc_wire_header_valid(&h));
    h.codec = TDC_WIRE_CODEC_H264;
    assert(!tdc_wire_header_valid(&h));

    /* Wrapping sequence progression */
    assert(tdc_wire_sequence_next(false, 0u, 1u));
    assert(!tdc_wire_sequence_next(false, 0u, 0u));
    assert(tdc_wire_sequence_next(true, 1u, 2u));
    assert(tdc_wire_sequence_next(true, 0xFFFFFFFFu, 0u));
    assert(tdc_wire_sequence_next(true, 0u, 1u));
    assert(!tdc_wire_sequence_next(true, 5u, 7u));
}

int main(void) {
    test_roundtrip();
    test_validation_edges();
    printf("test_protocol: PASS\n");
    return 0;
}
