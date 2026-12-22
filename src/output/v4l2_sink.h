#ifndef TDC_V4L2_SINK_H
#define TDC_V4L2_SINK_H

#include "tdc/events.h"
#include "tdc/types.h"
#include "slate.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * v4l2loopback compatibility video sink (owned by Agent A;
 * reconciled ARCHITECTURE.md §4.2 / Astra #19).
 *
 * Safety & latency invariants:
 *   - Verifies VIDIOC_QUERYCAP driver == "v4l2 loopback" and V4L2_CAP_VIDEO_OUTPUT
 *     via device_caps before writing a single byte (never touches physical webcams).
 *   - Configures VIDIOC_S_FMT (BT.709 limited-range NV12/YUV420) and VIDIOC_S_PARM
 *     so browsers/VLC/OBS immediately observe accurate resolution, colorspace, and FPS.
 *   - Uses 2-buffer V4L2_MEMORY_MMAP streaming (zero copy_from_user, ~3 us wake
 *     to capture readers, explicit CLOCK_MONOTONIC timestamps) with clean write() fallback.
 */

typedef struct TdcV4l2Sink TdcV4l2Sink;

TdcV4l2Sink *tdc_v4l2_sink_open(const char *device_path,
                                uint32_t width,
                                uint32_t height,
                                TdcV4l2Report *out_report);

TdcV4l2Sink *tdc_v4l2_sink_open_ex(const char *device_path,
                                   uint32_t width,
                                   uint32_t height,
                                   uint32_t fps,
                                   TdcV4l2Report *out_report);

void tdc_v4l2_sink_close(TdcV4l2Sink *sink);

/* Queries kernel-negotiated dimensions and pixel format. */
void tdc_v4l2_sink_get_format(const TdcV4l2Sink *sink,
                              uint32_t *out_width,
                              uint32_t *out_height,
                              TdcSlateFormat *out_fmt);

/* Zero-extra-copy MMAP direct-write path:
 *   1. Call begin_frame() to obtain a mapped kernel buffer (only when MMAP is
 *      active and bytesperline == width for tight NV12/I420). Returns NULL if
 *      caller should use tdc_v4l2_sink_write_frame() instead.
 *   2. Write exact frame bytes directly into the returned pointer.
 *   3. Call commit_frame(sink, pts_ns) at the paced publish instant, or
 *      abort_frame(sink) on cancellation. */
uint8_t *tdc_v4l2_sink_begin_frame(TdcV4l2Sink *sink,
                                   size_t *out_size,
                                   TdcSlateFormat *out_fmt);

TdcError tdc_v4l2_sink_commit_frame(TdcV4l2Sink *sink, uint64_t pts_ns);
void     tdc_v4l2_sink_abort_frame(TdcV4l2Sink *sink);

/* Writes one tight NV12 or I420 frame (converting NV12->I420 or repacking
 * padded bytesperline automatically when needed) using MMAP or write().
 * TDC_ERR_BUSY means skip this picture and try the next one. */
TdcError tdc_v4l2_sink_write_frame(TdcV4l2Sink *sink,
                                   const uint8_t *pixels,
                                   size_t size,
                                   TdcSlateFormat fmt);

TdcError tdc_v4l2_sink_write_frame_ts(TdcV4l2Sink *sink,
                                      const uint8_t *pixels,
                                      size_t size,
                                      TdcSlateFormat fmt,
                                      uint64_t pts_ns);

void tdc_v4l2_sink_report(const TdcV4l2Sink *sink, TdcV4l2Report *out_report);

#endif /* TDC_V4L2_SINK_H */
