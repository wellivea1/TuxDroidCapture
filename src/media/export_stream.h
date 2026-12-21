#ifndef TDC_EXPORT_STREAM_H
#define TDC_EXPORT_STREAM_H

#include "tdc/protocol.h"
#include "tdc/types.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Export Protocol v4 AF_UNIX framed stream transport (owned by Agent A;
 * reconciled ARCHITECTURE.md §4.3 / Astra #15).
 *
 * Handles partial read()/writev(), EINTR, EAGAIN (with poll), MSG_NOSIGNAL,
 * strict header & payload size bounds (<= TDC_PACKET_MAX_PAYLOAD), and
 * monotonic wrapping sequence checks.
 */

typedef struct TdcExportReader {
    int      fd;
    bool     has_prev_seq;
    uint32_t prev_seq;
    uint8_t *payload_buf;
    size_t   payload_cap;
} TdcExportReader;

void tdc_export_reader_init(TdcExportReader *reader, int fd);
void tdc_export_reader_destroy(TdcExportReader *reader);

/* Reads next validated protocol v4 packet from AF_UNIX stream with optional
 * timeout_ms (< 0 waits indefinitely) and atomic cancel_flag.
 * Returns:
 *   TDC_OK                  — packet read (*out_hdr valid, *out_payload points into reader buffer)
 *   TDC_ERR_IO              — clean EOF / peer closed
 *   TDC_ERR_TIMEOUT         — timed out before next byte
 *   TDC_ERR_CANCELED        — cancel_flag asserted
 *   TDC_ERR_EXPORT_PROTOCOL — invalid magic/version/bounds/sequence
 */
TdcError tdc_export_read_packet(TdcExportReader *reader,
                                int timeout_ms,
                                const volatile int *cancel_flag,
                                TdcWireHeader *out_hdr,
                                const uint8_t **out_payload);

/* Writes one framed v4 header + payload over AF_UNIX using writev/sendmsg
 * with MSG_NOSIGNAL and full partial-write handling. */
TdcError tdc_export_write_packet(int fd,
                                 const TdcWireHeader *hdr,
                                 const uint8_t *payload);

#endif /* TDC_EXPORT_STREAM_H */
