#define _GNU_SOURCE

#include "v4l2_sink.h"
#include "platform_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#define TDC_V4L2_MMAP_BUFS 2u

typedef struct TdcV4l2MmapBuf {
    void    *ptr;
    uint32_t length;
} TdcV4l2MmapBuf;

struct TdcV4l2Sink {
    int            fd;
    uint32_t       width;
    uint32_t       height;
    uint32_t       fps;
    uint32_t       pixelformat;
    TdcSlateFormat slate_fmt;
    uint32_t       bytesperline;
    uint32_t       sizeimage;
    TdcV4l2Report  report;

    /* Zero-copy 2-buffer MMAP output ring (eliminates copy_from_user). */
    bool           use_mmap;
    bool           streaming_on;
    uint32_t       buf_count;
    uint32_t       initial_queued;
    int32_t        held_buf_idx; /* >= 0 while leased by begin_frame() */
    TdcV4l2MmapBuf bufs[TDC_V4L2_MMAP_BUFS];
    uint32_t       sequence;

    uint8_t       *pack_buf;
    size_t         pack_cap;
};

static int xioctl(int fd, unsigned long req, void *arg)
{
    int r;
    do {
        r = ioctl(fd, req, arg);
    } while (r == -1 && errno == EINTR);
    return r;
}

static void unmap_all_bufs(TdcV4l2Sink *sink)
{
    if (sink->streaming_on && sink->fd >= 0) {
        enum v4l2_buf_type bt = V4L2_BUF_TYPE_VIDEO_OUTPUT;
        (void)xioctl(sink->fd, VIDIOC_STREAMOFF, &bt);
        sink->streaming_on = false;
    }
    for (uint32_t i = 0u; i < TDC_V4L2_MMAP_BUFS; ++i) {
        if (sink->bufs[i].ptr != NULL && sink->bufs[i].ptr != MAP_FAILED) {
            (void)munmap(sink->bufs[i].ptr, sink->bufs[i].length);
        }
        sink->bufs[i].ptr = NULL;
        sink->bufs[i].length = 0u;
    }
    sink->buf_count = 0u;
    sink->initial_queued = 0u;
    sink->held_buf_idx = -1;
    sink->use_mmap = false;
}

static bool init_mmap_ring(TdcV4l2Sink *sink)
{
    struct v4l2_requestbuffers req;
    memset(&req, 0, sizeof(req));
    req.count = TDC_V4L2_MMAP_BUFS;
    req.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    req.memory = V4L2_MEMORY_MMAP;
    if (xioctl(sink->fd, VIDIOC_REQBUFS, &req) != 0 || req.count == 0u) {
        return false;
    }
    if (req.count > TDC_V4L2_MMAP_BUFS) {
        req.count = TDC_V4L2_MMAP_BUFS;
    }

    for (uint32_t i = 0u; i < req.count; ++i) {
        struct v4l2_buffer b;
        memset(&b, 0, sizeof(b));
        b.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
        b.memory = V4L2_MEMORY_MMAP;
        b.index = i;
        if (xioctl(sink->fd, VIDIOC_QUERYBUF, &b) != 0 || b.length < sink->sizeimage) {
            unmap_all_bufs(sink);
            return false;
        }
        void *p = mmap(NULL, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, sink->fd, b.m.offset);
        if (p == MAP_FAILED) {
            unmap_all_bufs(sink);
            return false;
        }
        sink->bufs[i].ptr = p;
        sink->bufs[i].length = b.length;
    }

    enum v4l2_buf_type bt = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    if (xioctl(sink->fd, VIDIOC_STREAMON, &bt) != 0) {
        unmap_all_bufs(sink);
        return false;
    }

    sink->buf_count = req.count;
    sink->initial_queued = 0u;
    sink->held_buf_idx = -1;
    sink->streaming_on = true;
    sink->use_mmap = true;
    return true;
}

static int32_t acquire_mmap_buf_index(TdcV4l2Sink *sink)
{
    if (!sink->use_mmap || sink->buf_count == 0u) {
        return -1;
    }
    if (sink->held_buf_idx >= 0) {
        return sink->held_buf_idx;
    }
    if (sink->initial_queued < sink->buf_count) {
        int32_t idx = (int32_t)sink->initial_queued;
        sink->initial_queued++;
        sink->held_buf_idx = idx;
        return idx;
    }

    struct v4l2_buffer dq;
    memset(&dq, 0, sizeof(dq));
    dq.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    dq.memory = V4L2_MEMORY_MMAP;
    if (xioctl(sink->fd, VIDIOC_DQBUF, &dq) != 0) {
        if (errno == EAGAIN) {
            /* Wait up to 8 ms for output buffer readiness, never blocking preview. */
            struct pollfd pfd = { .fd = sink->fd, .events = POLLOUT, .revents = 0 };
            if (poll(&pfd, 1u, 8) <= 0 || xioctl(sink->fd, VIDIOC_DQBUF, &dq) != 0) {
                return -1;
            }
        } else {
            return -1;
        }
    }
    if (dq.index >= sink->buf_count) {
        return -1;
    }
    sink->held_buf_idx = (int32_t)dq.index;
    return sink->held_buf_idx;
}

static TdcError queue_mmap_buf_index(TdcV4l2Sink *sink, uint32_t idx, uint64_t pts_ns)
{
    struct v4l2_buffer q;
    memset(&q, 0, sizeof(q));
    q.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    q.memory = V4L2_MEMORY_MMAP;
    q.index = idx;
    q.bytesused = sink->sizeimage;
    q.field = V4L2_FIELD_NONE;
    if (pts_ns == 0u) {
        pts_ns = tdc_clock_monotonic_ns();
    }
    q.timestamp.tv_sec = (time_t)(pts_ns / 1000000000ULL);
    q.timestamp.tv_usec = (suseconds_t)((pts_ns % 1000000000ULL) / 1000ULL);

    if (xioctl(sink->fd, VIDIOC_QBUF, &q) != 0) {
        sink->report.state = TDC_V4L2_FAILED;
        sink->report.error = TDC_ERR_V4L2;
        return TDC_ERR_V4L2;
    }
    sink->sequence++;
    sink->report.state = TDC_V4L2_STREAMING;
    sink->report.error = TDC_OK;
    return TDC_OK;
}

static void repack_frame_into(const TdcV4l2Sink *sink,
                              const uint8_t *pixels,
                              size_t size,
                              TdcSlateFormat src_fmt,
                              uint8_t *dst)
{
    uint32_t w = sink->width;
    uint32_t h = sink->height;
    size_t y_stride = sink->bytesperline;
    size_t y_src_bytes = (size_t)w * (size_t)h;

    if (src_fmt == sink->slate_fmt && y_stride == w && size >= sink->sizeimage) {
        memcpy(dst, pixels, sink->sizeimage);
        return;
    }

    /* Copy Y plane (tight or row-padded). */
    if (y_stride == w && y_src_bytes <= size && y_src_bytes <= sink->sizeimage) {
        memcpy(dst, pixels, y_src_bytes);
    } else {
        for (uint32_t y = 0u; y < h; ++y) {
            size_t dst_off = (size_t)y * y_stride;
            size_t src_off = (size_t)y * w;
            if (dst_off + w <= sink->sizeimage && src_off + w <= size) {
                memcpy(dst + dst_off, pixels + src_off, w);
            }
        }
    }

    size_t uv_dst_off = y_stride * (size_t)h;
    if (src_fmt == TDC_SLATE_FMT_NV12 && sink->slate_fmt == TDC_SLATE_FMT_I420) {
        /* Deinterleave NV12 UV -> planar I420 U + V. */
        uint32_t cw = w / 2u;
        uint32_t ch = h / 2u;
        size_t c_stride = y_stride / 2u;
        size_t u_off = uv_dst_off;
        size_t v_off = u_off + c_stride * (size_t)ch;
        const uint8_t *uv_src = pixels + y_src_bytes;
        for (uint32_t y = 0u; y < ch; ++y) {
            const uint8_t *row = uv_src + (size_t)y * (size_t)w;
            uint8_t *du = dst + u_off + (size_t)y * c_stride;
            uint8_t *dv = dst + v_off + (size_t)y * c_stride;
            if (v_off + (size_t)y * c_stride + cw <= sink->sizeimage
                && y_src_bytes + (size_t)(y + 1u) * (size_t)w <= size) {
                for (uint32_t x = 0u; x < cw; ++x) {
                    du[x] = row[2u * x];
                    dv[x] = row[2u * x + 1u];
                }
            }
        }
    } else if (src_fmt == sink->slate_fmt) {
        size_t uv_rem_src = (size > y_src_bytes) ? (size - y_src_bytes) : 0u;
        size_t uv_rem_dst = (sink->sizeimage > uv_dst_off) ? (sink->sizeimage - uv_dst_off) : 0u;
        if (y_stride == w) {
            size_t copy = (uv_rem_src < uv_rem_dst) ? uv_rem_src : uv_rem_dst;
            if (copy > 0u) {
                memcpy(dst + uv_dst_off, pixels + y_src_bytes, copy);
            }
        } else if (sink->slate_fmt == TDC_SLATE_FMT_NV12) {
            uint32_t ch = h / 2u;
            for (uint32_t y = 0u; y < ch; ++y) {
                size_t d_off = uv_dst_off + (size_t)y * y_stride;
                size_t s_off = y_src_bytes + (size_t)y * w;
                if (d_off + w <= sink->sizeimage && s_off + w <= size) {
                    memcpy(dst + d_off, pixels + s_off, w);
                }
            }
        } else {
            size_t copy = (uv_rem_src < uv_rem_dst) ? uv_rem_src : uv_rem_dst;
            if (copy > 0u) {
                memcpy(dst + uv_dst_off, pixels + y_src_bytes, copy);
            }
        }
    }
}

TdcV4l2Sink *tdc_v4l2_sink_open_ex(const char *device_path,
                                   uint32_t width,
                                   uint32_t height,
                                   uint32_t fps,
                                   TdcV4l2Report *out_report)
{
    TdcV4l2Report rep;
    memset(&rep, 0, sizeof(rep));
    rep.state = TDC_V4L2_UNAVAILABLE;

    if (device_path == NULL || device_path[0] == '\0' || width < 16u || height < 16u) {
        rep.error = TDC_ERR_INVALID_ARGUMENT;
        if (out_report != NULL) *out_report = rep;
        return NULL;
    }

    int fd = open(device_path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        rep.state = (errno == EBUSY) ? TDC_V4L2_BUSY : TDC_V4L2_UNAVAILABLE;
        rep.error = (errno == EACCES) ? TDC_ERR_PERMISSION
                                      : ((errno == EBUSY) ? TDC_ERR_BUSY : TDC_ERR_V4L2);
        if (out_report != NULL) *out_report = rep;
        return NULL;
    }

    struct v4l2_capability cap;
    memset(&cap, 0, sizeof(cap));
    if (xioctl(fd, VIDIOC_QUERYCAP, &cap) != 0
        || strncmp((const char *)cap.driver, "v4l2 loopback", 13) != 0) {
        close(fd);
        rep.state = TDC_V4L2_FAILED;
        rep.error = TDC_ERR_V4L2;
        if (out_report != NULL) *out_report = rep;
        return NULL;
    }

    uint32_t dcaps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS)
                         ? cap.device_caps
                         : cap.capabilities;
    if ((dcaps & V4L2_CAP_VIDEO_OUTPUT) == 0u) {
        close(fd);
        rep.state = TDC_V4L2_BUSY;
        rep.error = TDC_ERR_BUSY;
        if (out_report != NULL) *out_report = rep;
        return NULL;
    }

    /* Try NV12 first (zero-conversion GPU native, verified in Chromium/Firefox/VLC/OBS),
     * then I420 (YUV420) fallback. */
    const uint32_t candidates[2] = { V4L2_PIX_FMT_NV12, V4L2_PIX_FMT_YUV420 };
    struct v4l2_format fmt;
    bool configured = false;
    for (int i = 0; i < 2; ++i) {
        memset(&fmt, 0, sizeof(fmt));
        fmt.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
        fmt.fmt.pix.width = width & ~1u;
        fmt.fmt.pix.height = height & ~1u;
        fmt.fmt.pix.pixelformat = candidates[i];
        fmt.fmt.pix.field = V4L2_FIELD_NONE;
        fmt.fmt.pix.colorspace = V4L2_COLORSPACE_REC709;
        fmt.fmt.pix.ycbcr_enc = V4L2_YCBCR_ENC_709;
        fmt.fmt.pix.quantization = V4L2_QUANTIZATION_LIM_RANGE;
        if (xioctl(fd, VIDIOC_S_FMT, &fmt) == 0
            && (fmt.fmt.pix.pixelformat == V4L2_PIX_FMT_NV12
                || fmt.fmt.pix.pixelformat == V4L2_PIX_FMT_YUV420)) {
            configured = true;
            break;
        }
    }

    if (!configured || fmt.fmt.pix.sizeimage == 0u) {
        close(fd);
        rep.state = TDC_V4L2_FAILED;
        rep.error = TDC_ERR_FORMAT;
        if (out_report != NULL) *out_report = rep;
        return NULL;
    }

    /* Advertise nominal output framerate to capture consumers (browsers/VLC/OBS). */
    uint32_t eff_fps = (fps >= 1u && fps <= 240u) ? fps : 30u;
    struct v4l2_streamparm parm;
    memset(&parm, 0, sizeof(parm));
    parm.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    parm.parm.output.timeperframe.numerator = 1u;
    parm.parm.output.timeperframe.denominator = eff_fps;
    (void)xioctl(fd, VIDIOC_S_PARM, &parm);

    TdcV4l2Sink *sink = (TdcV4l2Sink *)calloc(1u, sizeof(*sink));
    if (sink == NULL) {
        close(fd);
        rep.state = TDC_V4L2_FAILED;
        rep.error = TDC_ERR_NO_MEMORY;
        if (out_report != NULL) *out_report = rep;
        return NULL;
    }

    sink->fd = fd;
    sink->width = fmt.fmt.pix.width;
    sink->height = fmt.fmt.pix.height;
    sink->fps = eff_fps;
    sink->pixelformat = fmt.fmt.pix.pixelformat;
    sink->slate_fmt = (sink->pixelformat == V4L2_PIX_FMT_NV12)
                          ? TDC_SLATE_FMT_NV12
                          : TDC_SLATE_FMT_I420;
    sink->bytesperline = (fmt.fmt.pix.bytesperline >= sink->width)
                             ? fmt.fmt.pix.bytesperline
                             : sink->width;
    sink->sizeimage = fmt.fmt.pix.sizeimage;
    sink->held_buf_idx = -1;

    /* Prefer 2-buffer MMAP streaming when supported (zero copy_from_user);
     * gracefully fall back to write() otherwise. */
    if ((dcaps & V4L2_CAP_STREAMING) != 0u) {
        (void)init_mmap_ring(sink);
    }

    rep.state = TDC_V4L2_READY;
    rep.has_format = true;
    rep.size.width = sink->width;
    rep.size.height = sink->height;
    rep.format = (sink->pixelformat == V4L2_PIX_FMT_NV12)
                     ? TDC_DIAG_VIDEO_NV12
                     : TDC_DIAG_VIDEO_I420;
    rep.bytes_per_line = sink->bytesperline;
    rep.size_image = sink->sizeimage;
    rep.error = TDC_OK;
    sink->report = rep;

    if (out_report != NULL) {
        *out_report = rep;
    }
    return sink;
}

TdcV4l2Sink *tdc_v4l2_sink_open(const char *device_path,
                                uint32_t width,
                                uint32_t height,
                                TdcV4l2Report *out_report)
{
    return tdc_v4l2_sink_open_ex(device_path, width, height, 30u, out_report);
}

void tdc_v4l2_sink_close(TdcV4l2Sink *sink)
{
    if (sink == NULL) {
        return;
    }
    unmap_all_bufs(sink);
    if (sink->fd >= 0) {
        close(sink->fd);
        sink->fd = -1;
    }
    free(sink->pack_buf);
    free(sink);
}

void tdc_v4l2_sink_get_format(const TdcV4l2Sink *sink,
                              uint32_t *out_width,
                              uint32_t *out_height,
                              TdcSlateFormat *out_fmt)
{
    if (sink == NULL) {
        return;
    }
    if (out_width != NULL) *out_width = sink->width;
    if (out_height != NULL) *out_height = sink->height;
    if (out_fmt != NULL) *out_fmt = sink->slate_fmt;
}

uint8_t *tdc_v4l2_sink_begin_frame(TdcV4l2Sink *sink,
                                   size_t *out_size,
                                   TdcSlateFormat *out_fmt)
{
    if (sink == NULL || sink->fd < 0 || !sink->use_mmap
        || sink->bytesperline != sink->width) {
        return NULL;
    }
    int32_t idx = acquire_mmap_buf_index(sink);
    if (idx < 0 || (uint32_t)idx >= sink->buf_count || sink->bufs[idx].ptr == NULL) {
        return NULL;
    }
    if (out_size != NULL) *out_size = sink->sizeimage;
    if (out_fmt != NULL) *out_fmt = sink->slate_fmt;
    return (uint8_t *)sink->bufs[idx].ptr;
}

TdcError tdc_v4l2_sink_commit_frame(TdcV4l2Sink *sink, uint64_t pts_ns)
{
    if (sink == NULL || sink->fd < 0 || !sink->use_mmap || sink->held_buf_idx < 0) {
        return TDC_ERR_INVALID_STATE;
    }
    uint32_t idx = (uint32_t)sink->held_buf_idx;
    sink->held_buf_idx = -1;
    return queue_mmap_buf_index(sink, idx, pts_ns);
}

void tdc_v4l2_sink_abort_frame(TdcV4l2Sink *sink)
{
    if (sink == NULL || sink->held_buf_idx < 0) {
        return;
    }
    /* Keep held_buf_idx reusable on the next begin_frame()/write_frame() so
     * we never leak a dequeued MMAP buffer slot on cancel. */
}

TdcError tdc_v4l2_sink_write_frame_ts(TdcV4l2Sink *sink,
                                      const uint8_t *pixels,
                                      size_t size,
                                      TdcSlateFormat fmt,
                                      uint64_t pts_ns)
{
    if (sink == NULL || sink->fd < 0 || pixels == NULL || size == 0u) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    bool supported = (fmt == sink->slate_fmt)
                     || (fmt == TDC_SLATE_FMT_NV12 && sink->slate_fmt == TDC_SLATE_FMT_I420);
    if (!supported) {
        return TDC_ERR_FORMAT;
    }

    if (sink->use_mmap) {
        int32_t idx = acquire_mmap_buf_index(sink);
        if (idx >= 0 && (uint32_t)idx < sink->buf_count && sink->bufs[idx].ptr != NULL) {
            repack_frame_into(sink, pixels, size, fmt, (uint8_t *)sink->bufs[idx].ptr);
            sink->held_buf_idx = -1;
            return queue_mmap_buf_index(sink, (uint32_t)idx, pts_ns);
        }
        /* Transient EAGAIN: drop this frame cleanly without stalling preview. */
        return TDC_OK;
    }

    const uint8_t *src = pixels;
    size_t to_write = sink->sizeimage;

    if (fmt != sink->slate_fmt || sink->bytesperline > sink->width || size < sink->sizeimage) {
        if (sink->pack_cap < sink->sizeimage) {
            uint8_t *nb = (uint8_t *)realloc(sink->pack_buf, sink->sizeimage);
            if (nb == NULL) {
                return TDC_ERR_NO_MEMORY;
            }
            sink->pack_buf = nb;
            sink->pack_cap = sink->sizeimage;
        }
        memset(sink->pack_buf, 0, sink->sizeimage);
        repack_frame_into(sink, pixels, size, fmt, sink->pack_buf);
        src = sink->pack_buf;
    }

    ssize_t w;
    do {
        w = write(sink->fd, src, to_write);
    } while (w < 0 && errno == EINTR);

    if (w < 0 && errno == EAGAIN) {
        return TDC_OK;
    }
    if (w != (ssize_t)to_write) {
        sink->report.state = TDC_V4L2_FAILED;
        sink->report.error = TDC_ERR_V4L2;
        return TDC_ERR_V4L2;
    }

    sink->sequence++;
    sink->report.state = TDC_V4L2_STREAMING;
    sink->report.error = TDC_OK;
    return TDC_OK;
}

TdcError tdc_v4l2_sink_write_frame(TdcV4l2Sink *sink,
                                   const uint8_t *pixels,
                                   size_t size,
                                   TdcSlateFormat fmt)
{
    return tdc_v4l2_sink_write_frame_ts(sink, pixels, size, fmt, 0u);
}

void tdc_v4l2_sink_report(const TdcV4l2Sink *sink, TdcV4l2Report *out_report)
{
    if (out_report == NULL) {
        return;
    }
    if (sink == NULL) {
        memset(out_report, 0, sizeof(*out_report));
        out_report->state = TDC_V4L2_DISABLED;
        return;
    }
    *out_report = sink->report;
}
