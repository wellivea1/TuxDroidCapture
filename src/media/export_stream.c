#define _GNU_SOURCE

#include "export_stream.h"
#include "platform_internal.h"

#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>

void tdc_export_reader_init(TdcExportReader *reader, int fd)
{
    if (reader == NULL) {
        return;
    }
    memset(reader, 0, sizeof(*reader));
    reader->fd = fd;
}

void tdc_export_reader_destroy(TdcExportReader *reader)
{
    if (reader == NULL) {
        return;
    }
    free(reader->payload_buf);
    reader->payload_buf = NULL;
    reader->payload_cap = 0u;
    reader->fd = -1;
}

static TdcError read_exact(int fd,
                           uint8_t *dst,
                           size_t len,
                           int timeout_ms,
                           const volatile int *cancel_flag)
{
    size_t got = 0u;
    uint64_t deadline_ns = 0u;
    if (timeout_ms > 0) {
        deadline_ns = tdc_clock_monotonic_ns() + (uint64_t)timeout_ms * 1000000ULL;
    }

    while (got < len) {
        if (cancel_flag != NULL && *cancel_flag != 0) {
            return TDC_ERR_CANCELED;
        }

        int wait_ms = 50;
        if (timeout_ms == 0) {
            wait_ms = 0;
        } else if (timeout_ms > 0) {
            uint64_t now = tdc_clock_monotonic_ns();
            if (now >= deadline_ns) {
                return TDC_ERR_TIMEOUT;
            }
            uint64_t rem = (deadline_ns - now) / 1000000ULL;
            wait_ms = (rem > 50ULL) ? 50 : (rem > 0 ? (int)rem : 1);
        }

        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int pr = poll(&pfd, 1u, wait_ms);
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            return TDC_ERR_IO;
        }
        if (pr == 0) {
            if (timeout_ms == 0) {
                return TDC_ERR_TIMEOUT;
            }
            continue;
        }

        ssize_t r = read(fd, dst + got, len - got);
        if (r > 0) {
            got += (size_t)r;
        } else if (r == 0) {
            return (got == 0u) ? TDC_ERR_IO : TDC_ERR_EXPORT_PROTOCOL;
        } else {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
                continue;
            }
            return TDC_ERR_IO;
        }
    }
    return TDC_OK;
}

TdcError tdc_export_read_packet(TdcExportReader *reader,
                                int timeout_ms,
                                const volatile int *cancel_flag,
                                TdcWireHeader *out_hdr,
                                const uint8_t **out_payload)
{
    if (out_payload != NULL) {
        *out_payload = NULL;
    }
    if (reader == NULL || reader->fd < 0 || out_hdr == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    uint8_t raw_hdr[TDC_PACKET_HEADER_BYTES];
    TdcError err = read_exact(reader->fd, raw_hdr, sizeof(raw_hdr), timeout_ms, cancel_flag);
    if (err != TDC_OK) {
        return err;
    }

    tdc_wire_header_decode(raw_hdr, out_hdr);
    if (!tdc_wire_header_valid(out_hdr)) {
        return TDC_ERR_EXPORT_PROTOCOL;
    }
    if (!tdc_wire_sequence_next(reader->has_prev_seq, reader->prev_seq, out_hdr->sequence)) {
        return TDC_ERR_EXPORT_PROTOCOL;
    }

    if (out_hdr->size > 0u) {
        if (out_hdr->size > TDC_PACKET_MAX_PAYLOAD) {
            return TDC_ERR_EXPORT_PROTOCOL;
        }
        if (reader->payload_cap < out_hdr->size) {
            uint8_t *nb = (uint8_t *)realloc(reader->payload_buf, out_hdr->size);
            if (nb == NULL) {
                return TDC_ERR_NO_MEMORY;
            }
            reader->payload_buf = nb;
            reader->payload_cap = out_hdr->size;
        }
        err = read_exact(reader->fd, reader->payload_buf, out_hdr->size, timeout_ms, cancel_flag);
        if (err != TDC_OK) {
            return err;
        }
        if (out_payload != NULL) {
            *out_payload = reader->payload_buf;
        }
    }

    reader->has_prev_seq = true;
    reader->prev_seq = out_hdr->sequence;
    return TDC_OK;
}

TdcError tdc_export_write_packet(int fd,
                                 const TdcWireHeader *hdr,
                                 const uint8_t *payload)
{
    if (fd < 0 || hdr == NULL || !tdc_wire_header_valid(hdr)) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    if (hdr->size > 0u && payload == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    uint8_t raw_hdr[TDC_PACKET_HEADER_BYTES];
    tdc_wire_header_encode(hdr, raw_hdr);

    /* Coalesce small payloads into one send() to minimize syscalls. */
    if (hdr->size <= TDC_COALESCE_WRITE_MAX) {
        struct iovec iov[2];
        iov[0].iov_base = raw_hdr;
        iov[0].iov_len = sizeof(raw_hdr);
        iov[1].iov_base = (void *)(uintptr_t)payload;
        iov[1].iov_len = hdr->size;
        size_t iov_cnt = (hdr->size > 0u) ? 2u : 1u;

        size_t total = sizeof(raw_hdr) + hdr->size;
        size_t sent = 0u;
        while (sent < total) {
            struct msghdr msg;
            memset(&msg, 0, sizeof(msg));

            /* Advance iovecs past already-sent bytes. */
            struct iovec cur[2];
            size_t cur_cnt = 0u;
            size_t off = sent;
            for (size_t i = 0u; i < iov_cnt; ++i) {
                if (off >= iov[i].iov_len) {
                    off -= iov[i].iov_len;
                    continue;
                }
                cur[cur_cnt].iov_base = (uint8_t *)iov[i].iov_base + off;
                cur[cur_cnt].iov_len = iov[i].iov_len - off;
                cur_cnt++;
                off = 0u;
            }
            msg.msg_iov = cur;
            msg.msg_iovlen = cur_cnt;

            ssize_t w = sendmsg(fd, &msg, MSG_NOSIGNAL);
            if (w > 0) {
                sent += (size_t)w;
            } else if (w < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
                struct pollfd pfd = { .fd = fd, .events = POLLOUT, .revents = 0 };
                (void)poll(&pfd, 1u, 100);
            } else {
                return TDC_ERR_IO;
            }
        }
        return TDC_OK;
    }

    /* Large payload (> 256 KiB): send header then payload chunked. */
    const uint8_t *parts[2] = { raw_hdr, payload };
    size_t lens[2] = { sizeof(raw_hdr), hdr->size };
    for (int p = 0; p < 2; ++p) {
        size_t sent = 0u;
        while (sent < lens[p]) {
            ssize_t w = send(fd, parts[p] + sent, lens[p] - sent, MSG_NOSIGNAL);
            if (w > 0) {
                sent += (size_t)w;
            } else if (w < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
                struct pollfd pfd = { .fd = fd, .events = POLLOUT, .revents = 0 };
                (void)poll(&pfd, 1u, 100);
            } else {
                return TDC_ERR_IO;
            }
        }
    }
    return TDC_OK;
}
