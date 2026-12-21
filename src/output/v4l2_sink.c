#define _GNU_SOURCE

#include "v4l2_sink.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

struct TdcV4l2Sink {
    int            fd;
    uint32_t       width;
    uint32_t       height;
    uint32_t       pixelformat;
    uint32_t       bytesperline;
    uint32_t       sizeimage;
    TdcV4l2Report  report;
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

TdcV4l2Sink *tdc_v4l2_sink_open(const char *device_path,
                                uint32_t width,
                                uint32_t height,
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

    int fd = open(device_path, O_RDWR | O_CLOEXEC);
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

    /* Try NV12 first, then I420 (YUV420). */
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
    sink->pixelformat = fmt.fmt.pix.pixelformat;
    sink->bytesperline = (fmt.fmt.pix.bytesperline >= sink->width)
                             ? fmt.fmt.pix.bytesperline
                             : sink->width;
    sink->sizeimage = fmt.fmt.pix.sizeimage;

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

void tdc_v4l2_sink_close(TdcV4l2Sink *sink)
{
    if (sink == NULL) {
        return;
    }
    if (sink->fd >= 0) {
        close(sink->fd);
        sink->fd = -1;
    }
    free(sink->pack_buf);
    free(sink);
}

TdcError tdc_v4l2_sink_write_frame(TdcV4l2Sink *sink,
                                   const uint8_t *pixels,
                                   size_t size,
                                   TdcSlateFormat fmt)
{
    if (sink == NULL || sink->fd < 0 || pixels == NULL || size == 0u) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    bool match = (sink->pixelformat == V4L2_PIX_FMT_NV12 && fmt == TDC_SLATE_FMT_NV12)
                 || (sink->pixelformat == V4L2_PIX_FMT_YUV420 && fmt == TDC_SLATE_FMT_I420);
    if (!match) {
        return TDC_ERR_FORMAT;
    }

    const uint8_t *src = pixels;
    size_t to_write = sink->sizeimage;

    /* If kernel negotiated padded bytesperline > width, repack cleanly. */
    if (sink->bytesperline > sink->width || size < sink->sizeimage) {
        if (sink->pack_cap < sink->sizeimage) {
            uint8_t *nb = (uint8_t *)realloc(sink->pack_buf, sink->sizeimage);
            if (nb == NULL) {
                return TDC_ERR_NO_MEMORY;
            }
            sink->pack_buf = nb;
            sink->pack_cap = sink->sizeimage;
        }
        memset(sink->pack_buf, 0, sink->sizeimage);
        size_t y_stride = sink->bytesperline;
        for (uint32_t y = 0u; y < sink->height; ++y) {
            size_t dst_off = (size_t)y * y_stride;
            size_t src_off = (size_t)y * sink->width;
            if (dst_off + sink->width <= sink->sizeimage && src_off + sink->width <= size) {
                memcpy(sink->pack_buf + dst_off, pixels + src_off, sink->width);
            }
        }
        size_t uv_src = (size_t)sink->width * sink->height;
        size_t uv_dst = y_stride * sink->height;
        size_t uv_rem_src = (size > uv_src) ? (size - uv_src) : 0u;
        size_t uv_rem_dst = (sink->sizeimage > uv_dst) ? (sink->sizeimage - uv_dst) : 0u;
        size_t copy = (uv_rem_src < uv_rem_dst) ? uv_rem_src : uv_rem_dst;
        if (copy > 0u) {
            memcpy(sink->pack_buf + uv_dst, pixels + uv_src, copy);
        }
        src = sink->pack_buf;
    }

    ssize_t w;
    do {
        w = write(sink->fd, src, to_write);
    } while (w < 0 && errno == EINTR);

    if (w != (ssize_t)to_write) {
        sink->report.state = TDC_V4L2_FAILED;
        sink->report.error = TDC_ERR_V4L2;
        return TDC_ERR_V4L2;
    }

    sink->report.state = TDC_V4L2_STREAMING;
    sink->report.error = TDC_OK;
    return TDC_OK;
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
