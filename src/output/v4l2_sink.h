#ifndef TDC_V4L2_SINK_H
#define TDC_V4L2_SINK_H

#include "tdc/events.h"
#include "tdc/types.h"
#include "slate.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Optional v4l2loopback compatibility video sink (owned by Agent A;
 * reconciled ARCHITECTURE.md §4.2 / Astra #19).
 *
 * Safety invariants:
 *   - Verifies VIDIOC_QUERYCAP driver == "v4l2 loopback" and V4L2_CAP_VIDEO_OUTPUT
 *     via device_caps before writing a single byte (never touches physical webcams).
 *   - Reads back kernel-negotiated bytesperline and sizeimage from VIDIOC_S_FMT.
 */

typedef struct TdcV4l2Sink TdcV4l2Sink;

TdcV4l2Sink *tdc_v4l2_sink_open(const char *device_path,
                                uint32_t width,
                                uint32_t height,
                                TdcV4l2Report *out_report);

void tdc_v4l2_sink_close(TdcV4l2Sink *sink);

/* Writes one tight NV12 or I420 frame (matching sink's negotiated format) respecting
 * driver-reported bytesperline and sizeimage. */
TdcError tdc_v4l2_sink_write_frame(TdcV4l2Sink *sink,
                                   const uint8_t *pixels,
                                   size_t size,
                                   TdcSlateFormat fmt);

void tdc_v4l2_sink_report(const TdcV4l2Sink *sink, TdcV4l2Report *out_report);

#endif /* TDC_V4L2_SINK_H */
