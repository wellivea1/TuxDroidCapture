/*
 * TuxDroid Capture Export Protocol v4 adapter for scrcpy-tdc (owned by Agent A).
 *
 * Replaces upstream scrcpy's file recorder with a pure AF_UNIX SOCK_STREAM
 * exporter (`tdc-fd:<N>` / `--export-fd=<N>`):
 *   - Never writes media files or plays speaker audio.
 *   - Uses canonical TdcWireCodec IDs and fixed-offset little-endian headers
 *     (never raw FFmpeg AVCodecID or struct padding on the wire).
 *   - Handles partial sendmsg() / EINTR / EAGAIN / MSG_NOSIGNAL cleanly.
 *   - Emits 250 ms idle heartbeats only when no media packet was sent recently.
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "recorder.h"
#include "util/log.h"
#include "util/tick.h"
#include "tdc/protocol.h"

#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>

typedef struct TdcExporter {
    int      fd;
    uint32_t sequence;
    bool     failed;
    sc_tick  last_send_tick;
} TdcExporter;

static TdcExporter *tdc_exporter(struct sc_recorder *r)
{
    return (TdcExporter *)(void *)r->ctx;
}

static uint32_t map_codec_id(enum AVCodecID cid)
{
    switch (cid) {
    case AV_CODEC_ID_H264:      return (uint32_t)TDC_WIRE_CODEC_H264;
    case AV_CODEC_ID_HEVC:      return (uint32_t)TDC_WIRE_CODEC_H265;
    case AV_CODEC_ID_AV1:       return (uint32_t)TDC_WIRE_CODEC_AV1;
    case AV_CODEC_ID_PCM_S16LE: return (uint32_t)TDC_WIRE_CODEC_PCM_S16LE;
    default:                    return (uint32_t)TDC_WIRE_CODEC_NONE;
    }
}

static bool send_packet_fd(int fd, const TdcWireHeader *hdr, const uint8_t *payload)
{
    uint8_t raw_hdr[TDC_PACKET_HEADER_BYTES];
    tdc_wire_header_encode(hdr, raw_hdr);

    struct iovec iov[2];
    iov[0].iov_base = raw_hdr;
    iov[0].iov_len = sizeof(raw_hdr);
    iov[1].iov_base = (void *)(uintptr_t)payload;
    iov[1].iov_len = hdr->size;
    size_t iov_cnt = (hdr->size > 0u) ? 2u : 1u;

    size_t total = sizeof(raw_hdr) + hdr->size;
    size_t sent = 0u;
    while (sent < total) {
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
        struct msghdr msg;
        memset(&msg, 0, sizeof(msg));
        msg.msg_iov = cur;
        msg.msg_iovlen = cur_cnt;

        ssize_t w = sendmsg(fd, &msg, MSG_NOSIGNAL);
        if (w > 0) {
            sent += (size_t)w;
        } else if (w < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd pfd = { .fd = fd, .events = POLLOUT, .revents = 0 };
            if (poll(&pfd, 1u, 5000) <= 0) {
                return false;
            }
        } else {
            return false;
        }
    }
    return true;
}

static bool send_locked(struct sc_recorder *r, TdcWireHeader *h, const uint8_t *data)
{
    TdcExporter *e = tdc_exporter(r);
    if (r->stopped || e->failed || e->fd < 0) {
        return false;
    }
    h->magic = TDC_EXPORT_MAGIC;
    h->version = TDC_EXPORT_VERSION;
    e->sequence++;
    if (e->sequence == 0u) {
        e->sequence = 1u;
    }
    h->sequence = e->sequence;

    bool ok = send_packet_fd(e->fd, h, data);
    if (ok) {
        e->last_send_tick = sc_tick_now();
    } else {
        e->failed = true;
        r->stopped = true;
        sc_cond_signal(&r->cond);
    }
    return ok;
}

static struct sc_recorder *from_sink(struct sc_packet_sink *s, bool audio)
{
    return (struct sc_recorder *)(void *)(
        (char *)s - (audio ? offsetof(struct sc_recorder, audio_packet_sink)
                           : offsetof(struct sc_recorder, video_packet_sink)));
}

static bool open_sink(struct sc_packet_sink *s,
                      const AVCodecParameters *p,
                      const struct sc_stream_session *session,
                      bool audio)
{
    struct sc_recorder *r = from_sink(s, audio);
    TdcWireHeader h;
    memset(&h, 0, sizeof(h));
    h.type = TDC_WIRE_MSG_OPEN;
    h.stream = audio ? TDC_WIRE_STREAM_AUDIO : TDC_WIRE_STREAM_VIDEO;
    h.codec = map_codec_id(p->codec_id);
    h.width = (!audio && session != NULL) ? (uint32_t)session->video.width : (uint32_t)p->width;
    h.height = (!audio && session != NULL) ? (uint32_t)session->video.height : (uint32_t)p->height;
    h.sample_rate = (uint32_t)p->sample_rate;
    h.channels = (uint32_t)p->ch_layout.nb_channels;
    h.size = (uint32_t)((p->extradata_size > 0) ? p->extradata_size : 0);

    sc_mutex_lock(&r->mutex);
    bool ok = (h.size <= TDC_PACKET_MAX_PAYLOAD) && send_locked(r, &h, p->extradata);
    sc_mutex_unlock(&r->mutex);
    return ok;
}

static bool video_open(struct sc_packet_sink *s,
                       const AVCodecParameters *p,
                       const struct sc_stream_session *v)
{
    return open_sink(s, p, v, false);
}

static bool audio_open(struct sc_packet_sink *s,
                       const AVCodecParameters *p,
                       const struct sc_stream_session *v)
{
    return open_sink(s, p, v, true);
}

static enum sc_sink_result push_sink(struct sc_packet_sink *s, const AVPacket *p, bool audio)
{
    struct sc_recorder *r = from_sink(s, audio);
    TdcWireHeader h;
    memset(&h, 0, sizeof(h));
    h.type = TDC_WIRE_MSG_PACKET;
    h.stream = audio ? TDC_WIRE_STREAM_AUDIO : TDC_WIRE_STREAM_VIDEO;
    if ((p->flags & AV_PKT_FLAG_KEY) != 0) {
        h.flags |= TDC_WIRE_FLAG_KEYFRAME;
    }
    if (p->pts == AV_NOPTS_VALUE) {
        h.flags |= TDC_WIRE_FLAG_CONFIG;
    }
    h.pts_us = (p->pts == AV_NOPTS_VALUE) ? 0 : p->pts;
    h.size = (p->size > 0) ? (uint32_t)p->size : 0u;

    sc_mutex_lock(&r->mutex);
    bool ok = (h.size > 0u && h.size <= TDC_PACKET_MAX_PAYLOAD) && send_locked(r, &h, p->data);
    sc_mutex_unlock(&r->mutex);
    return ok ? SC_SINK_OK : SC_SINK_KO;
}

static enum sc_sink_result video_push(struct sc_packet_sink *s, const AVPacket *p)
{
    return push_sink(s, p, false);
}

static enum sc_sink_result audio_push(struct sc_packet_sink *s, const AVPacket *p)
{
    return push_sink(s, p, true);
}

static enum sc_sink_result video_session(struct sc_packet_sink *s,
                                         const struct sc_stream_session *v)
{
    struct sc_recorder *r = from_sink(s, false);
    TdcWireHeader h;
    memset(&h, 0, sizeof(h));
    h.type = TDC_WIRE_MSG_SESSION;
    h.stream = TDC_WIRE_STREAM_VIDEO;
    h.width = (uint32_t)v->video.width;
    h.height = (uint32_t)v->video.height;
    h.flags = v->video.client_resized ? TDC_WIRE_FLAG_CLIENT_RESIZED : 0u;

    sc_mutex_lock(&r->mutex);
    bool ok = send_locked(r, &h, NULL);
    sc_mutex_unlock(&r->mutex);
    return ok ? SC_SINK_OK : SC_SINK_KO;
}

static void close_sink(struct sc_packet_sink *s, bool audio)
{
    struct sc_recorder *r = from_sink(s, audio);
    TdcWireHeader h;
    memset(&h, 0, sizeof(h));
    h.type = TDC_WIRE_MSG_CLOSE;
    h.stream = audio ? TDC_WIRE_STREAM_AUDIO : TDC_WIRE_STREAM_VIDEO;

    sc_mutex_lock(&r->mutex);
    (void)send_locked(r, &h, NULL);
    r->stopped = true;
    sc_cond_signal(&r->cond);
    sc_mutex_unlock(&r->mutex);
}

static void video_close(struct sc_packet_sink *s) { close_sink(s, false); }
static void audio_close(struct sc_packet_sink *s) { close_sink(s, true); }

static void audio_disable(struct sc_packet_sink *s)
{
    struct sc_recorder *r = from_sink(s, true);
    TdcWireHeader h;
    memset(&h, 0, sizeof(h));
    h.type = TDC_WIRE_MSG_DISABLED;
    h.stream = TDC_WIRE_STREAM_AUDIO;
    sc_mutex_lock(&r->mutex);
    (void)send_locked(r, &h, NULL);
    sc_mutex_unlock(&r->mutex);
}

static int monitor_thread(void *ptr)
{
    struct sc_recorder *r = (struct sc_recorder *)ptr;
    TdcExporter *e = tdc_exporter(r);
    sc_mutex_lock(&r->mutex);
    while (!r->stopped) {
        sc_cond_timedwait(&r->cond, &r->mutex, sc_tick_now() + SC_TICK_FROM_MS(250));
        if (!r->stopped && sc_tick_now() - e->last_send_tick >= SC_TICK_FROM_MS(250)) {
            TdcWireHeader h;
            memset(&h, 0, sizeof(h));
            h.type = TDC_WIRE_MSG_HEARTBEAT;
            h.stream = TDC_WIRE_STREAM_VIDEO;
            (void)send_locked(r, &h, NULL);
        }
    }
    bool ok = !e->failed;
    sc_mutex_unlock(&r->mutex);
    r->cbs->on_ended(r, ok, r->cbs_userdata);
    return 0;
}

bool sc_recorder_init(struct sc_recorder *r,
                      const char *name,
                      enum sc_record_format format,
                      bool video,
                      bool audio,
                      enum sc_orientation orientation,
                      const struct sc_recorder_callbacks *cbs,
                      void *userdata)
{
    (void)format;
    (void)orientation;

    static const char prefix[] = "tdc-fd:";
    if (name == NULL || strncmp(name, prefix, sizeof(prefix) - 1u) != 0) {
        LOGE("scrcpy-tdc only accepts an inherited AF_UNIX tdc-fd:<N> target");
        return false;
    }

    char *endptr = NULL;
    long fd_val = strtol(name + (sizeof(prefix) - 1u), &endptr, 10);
    if (endptr == name + (sizeof(prefix) - 1u) || *endptr != '\0' || fd_val < 3L || fd_val > 65535L) {
        LOGE("Invalid --export-fd value: %s", name);
        return false;
    }

    int sock_type = 0;
    socklen_t opt_len = (socklen_t)sizeof(sock_type);
    if (getsockopt((int)fd_val, SOL_SOCKET, SO_TYPE, &sock_type, &opt_len) != 0
        || sock_type != SOCK_STREAM) {
        LOGE("Inherited fd %ld is not a valid SOCK_STREAM socket", fd_val);
        return false;
    }

    memset(r, 0, sizeof(*r));
    TdcExporter *e = (TdcExporter *)calloc(1u, sizeof(*e));
    if (e == NULL) {
        return false;
    }
    e->fd = (int)fd_val;
    r->ctx = (AVFormatContext *)(void *)e;

    if (!sc_mutex_init(&r->mutex)) {
        free(e);
        r->ctx = NULL;
        return false;
    }
    if (!sc_cond_init(&r->cond)) {
        sc_mutex_destroy(&r->mutex);
        free(e);
        r->ctx = NULL;
        return false;
    }

    r->video = video;
    r->audio = audio;
    r->cbs = cbs;
    r->cbs_userdata = userdata;

    static const struct sc_packet_sink_ops vops = {
        .open = video_open,
        .close = video_close,
        .push = video_push,
        .push_session = video_session,
    };
    static const struct sc_packet_sink_ops aops = {
        .open = audio_open,
        .close = audio_close,
        .push = audio_push,
        .disable = audio_disable,
    };
    r->video_packet_sink.ops = &vops;
    r->audio_packet_sink.ops = &aops;
    return true;
}

bool sc_recorder_start(struct sc_recorder *r)
{
    TdcExporter *e = tdc_exporter(r);
    e->last_send_tick = sc_tick_now();
    LOGI("TuxDroid Capture export protocol v4 active on fd %d", e->fd);
    return sc_thread_create(&r->thread, monitor_thread, "tdc-export", r);
}

void sc_recorder_stop(struct sc_recorder *r)
{
    sc_mutex_lock(&r->mutex);
    r->stopped = true;
    sc_cond_signal(&r->cond);
    sc_mutex_unlock(&r->mutex);
}

void sc_recorder_join(struct sc_recorder *r)
{
    sc_thread_join(&r->thread, NULL);
}

void sc_recorder_destroy(struct sc_recorder *r)
{
    TdcExporter *e = tdc_exporter(r);
    if (e != NULL) {
        if (e->fd >= 0) {
            close(e->fd);
            e->fd = -1;
        }
        free(e);
        r->ctx = NULL;
    }
    sc_cond_destroy(&r->cond);
    sc_mutex_destroy(&r->mutex);
}
