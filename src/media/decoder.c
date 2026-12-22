#define _GNU_SOURCE

#include "decoder.h"

#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_drm.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixfmt.h>

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

typedef struct TdcHwFrameObj {
    _Atomic uint32_t refs;
    AVFrame         *va_frame;
    AVFrame         *drm_frame;
    TdcHwDmaBufPlanes planes;
} TdcHwFrameObj;

struct TdcVideoDecoder {
    TdcWireCodec        codec;
    AVCodecContext     *ctx;
    AVBufferRef        *hw_device_ctx;
    AVPacket           *pkt;
    AVFrame            *frame;
    AVFrame            *sw_frame;

    uint8_t            *config_buf;
    size_t              config_len;
    bool                prepend_config;
    bool                awaiting_keyframe;
    bool                prefer_dmabuf;

    uint8_t            *pack_buf;
    size_t              pack_cap;

    TdcDiagDecodePath   decode_path;
    TdcDiagTransferPath transfer_path;
    TdcFallbackReason   fallback_reason;
};

static enum AVPixelFormat select_vaapi_format(AVCodecContext *ctx,
                                              const enum AVPixelFormat *pix_fmts)
{
    (void)ctx;
    for (const enum AVPixelFormat *p = pix_fmts; *p != AV_PIX_FMT_NONE; ++p) {
        if (*p == AV_PIX_FMT_VAAPI) {
            return AV_PIX_FMT_VAAPI;
        }
    }
    return pix_fmts[0];
}

static enum AVCodecID map_wire_video_codec(TdcWireCodec codec)
{
    switch (codec) {
    case TDC_WIRE_CODEC_H264: return AV_CODEC_ID_H264;
    case TDC_WIRE_CODEC_H265: return AV_CODEC_ID_HEVC;
    case TDC_WIRE_CODEC_AV1:  return AV_CODEC_ID_AV1;
    default:                  return AV_CODEC_ID_NONE;
    }
}

TdcVideoDecoder *tdc_video_decoder_create(const TdcDecoderConfig *cfg)
{
    if (cfg == NULL) {
        return NULL;
    }
    enum AVCodecID cid = map_wire_video_codec(cfg->codec);
    if (cid == AV_CODEC_ID_NONE) {
        return NULL;
    }

    const AVCodec *codec = avcodec_find_decoder(cid);
    if (codec == NULL) {
        return NULL;
    }

    TdcVideoDecoder *dec = (TdcVideoDecoder *)calloc(1u, sizeof(*dec));
    if (dec == NULL) {
        return NULL;
    }
    dec->codec = cfg->codec;
    dec->awaiting_keyframe = true;
    dec->prefer_dmabuf = cfg->prefer_dmabuf;
    dec->decode_path = TDC_DIAG_DECODE_CPU;
    dec->transfer_path = TDC_DIAG_TRANSFER_CPU;
    dec->fallback_reason = TDC_FALLBACK_NONE;

    dec->ctx = avcodec_alloc_context3(codec);
    dec->pkt = av_packet_alloc();
    dec->frame = av_frame_alloc();
    dec->sw_frame = av_frame_alloc();
    if (dec->ctx == NULL || dec->pkt == NULL || dec->frame == NULL || dec->sw_frame == NULL) {
        tdc_video_decoder_destroy(dec);
        return NULL;
    }

    dec->ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
    dec->ctx->flags2 |= AV_CODEC_FLAG2_FAST;
    /* Never use FF_THREAD_FRAME: frame-level multithreading buffers 1-2 extra
     * frames inside libavcodec, adding 33-66 ms of preview latency. */
    dec->ctx->thread_type = FF_THREAD_SLICE;
    dec->ctx->thread_count = 1;

    if (cfg->allow_vaapi) {
        const char *dev = (cfg->vaapi_device != NULL && cfg->vaapi_device[0] != '\0')
                              ? cfg->vaapi_device
                              : "/dev/dri/renderD128";
        if (av_hwdevice_ctx_create(&dec->hw_device_ctx, AV_HWDEVICE_TYPE_VAAPI, dev, NULL, 0) == 0) {
            dec->ctx->hw_device_ctx = av_buffer_ref(dec->hw_device_ctx);
            dec->ctx->get_format = select_vaapi_format;
            /* Reserve extra VA-API surfaces (like mpv hwdec=vaapi) so zero-copy
             * queued/in-flight frames never exhaust the decoder's DPB pool. */
            dec->ctx->extra_hw_frames = cfg->prefer_dmabuf ? 16 : 4;
            dec->decode_path = TDC_DIAG_DECODE_VAAPI;
            dec->transfer_path = cfg->prefer_dmabuf
                                     ? TDC_DIAG_TRANSFER_DMABUF
                                     : TDC_DIAG_TRANSFER_GPU_READBACK;
        } else {
            dec->ctx->thread_count = 4;
            dec->fallback_reason = TDC_FALLBACK_UNSUPPORTED;
        }
    } else {
        dec->ctx->thread_count = 4;
        dec->fallback_reason = TDC_FALLBACK_SOFTWARE;
    }

    if (avcodec_open2(dec->ctx, codec, NULL) < 0) {
        /* If VA-API open failed, cleanly retry pure CPU software decode. */
        if (dec->hw_device_ctx != NULL) {
            avcodec_free_context(&dec->ctx);
            av_buffer_unref(&dec->hw_device_ctx);
            dec->ctx = avcodec_alloc_context3(codec);
            if (dec->ctx == NULL) {
                tdc_video_decoder_destroy(dec);
                return NULL;
            }
            dec->ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
            dec->ctx->flags2 |= AV_CODEC_FLAG2_FAST;
            dec->ctx->thread_type = FF_THREAD_SLICE;
            dec->ctx->thread_count = 4;
            dec->decode_path = TDC_DIAG_DECODE_CPU;
            dec->transfer_path = TDC_DIAG_TRANSFER_CPU;
            dec->fallback_reason = TDC_FALLBACK_DRIVER;
            if (avcodec_open2(dec->ctx, codec, NULL) < 0) {
                tdc_video_decoder_destroy(dec);
                return NULL;
            }
        } else {
            tdc_video_decoder_destroy(dec);
            return NULL;
        }
    }

    return dec;
}

void tdc_video_decoder_destroy(TdcVideoDecoder *dec)
{
    if (dec == NULL) {
        return;
    }
    if (dec->frame != NULL) {
        av_frame_free(&dec->frame);
    }
    if (dec->sw_frame != NULL) {
        av_frame_free(&dec->sw_frame);
    }
    if (dec->pkt != NULL) {
        av_packet_free(&dec->pkt);
    }
    if (dec->ctx != NULL) {
        avcodec_free_context(&dec->ctx);
    }
    if (dec->hw_device_ctx != NULL) {
        av_buffer_unref(&dec->hw_device_ctx);
    }
    free(dec->config_buf);
    free(dec->pack_buf);
    free(dec);
}

bool tdc_video_decoder_set_config(TdcVideoDecoder *dec,
                                  const uint8_t *config_data,
                                  size_t config_size)
{
    if (dec == NULL || config_data == NULL || config_size == 0u || config_size > 1048576u) {
        return false;
    }
    uint8_t *nb = (uint8_t *)realloc(dec->config_buf, config_size);
    if (nb == NULL) {
        return false;
    }
    memcpy(nb, config_data, config_size);
    dec->config_buf = nb;
    dec->config_len = config_size;
    dec->prepend_config = true;
    dec->awaiting_keyframe = true;
    return true;
}

void tdc_video_decoder_request_keyframe(TdcVideoDecoder *dec)
{
    if (dec != NULL) {
        dec->awaiting_keyframe = true;
        if (dec->ctx != NULL) {
            avcodec_flush_buffers(dec->ctx);
        }
    }
}

static bool pack_cpu_frame(TdcVideoDecoder *dec,
                           const AVFrame *f,
                           TdcDecodedFrame *out)
{
    if (f->width < 2 || f->height < 2) {
        return false;
    }
    uint32_t w = (uint32_t)f->width;
    uint32_t h = (uint32_t)f->height;
    size_t y_size = (size_t)w * (size_t)h;
    size_t uv_h = (size_t)(h + 1u) / 2u;
    size_t uv_w = (size_t)(w + 1u) / 2u;
    size_t needed = y_size + 2u * uv_w * uv_h;

    if (dec->pack_cap < needed) {
        uint8_t *nb = (uint8_t *)realloc(dec->pack_buf, needed);
        if (nb == NULL) {
            return false;
        }
        dec->pack_buf = nb;
        dec->pack_cap = needed;
    }

    if (f->format == AV_PIX_FMT_NV12) {
        if ((uint32_t)f->linesize[0] == w) {
            memcpy(dec->pack_buf, f->data[0], y_size);
        } else {
            for (uint32_t y = 0u; y < h; ++y) {
                memcpy(dec->pack_buf + (size_t)y * w,
                       f->data[0] + (size_t)y * (size_t)f->linesize[0],
                       w);
            }
        }
        uint8_t *dst_uv = dec->pack_buf + y_size;
        if ((uint32_t)f->linesize[1] == w) {
            memcpy(dst_uv, f->data[1], uv_h * (size_t)w);
        } else {
            for (size_t y = 0u; y < uv_h; ++y) {
                memcpy(dst_uv + y * w,
                       f->data[1] + y * (size_t)f->linesize[1],
                       w);
            }
        }
        out->format = TDC_DIAG_VIDEO_NV12;
    } else if (f->format == AV_PIX_FMT_YUV420P || f->format == AV_PIX_FMT_YUVJ420P) {
        if ((uint32_t)f->linesize[0] == w) {
            memcpy(dec->pack_buf, f->data[0], y_size);
        } else {
            for (uint32_t y = 0u; y < h; ++y) {
                memcpy(dec->pack_buf + (size_t)y * w,
                       f->data[0] + (size_t)y * (size_t)f->linesize[0],
                       w);
            }
        }
        uint8_t *dst_u = dec->pack_buf + y_size;
        uint8_t *dst_v = dst_u + uv_w * uv_h;
        if ((uint32_t)f->linesize[1] == uv_w && (uint32_t)f->linesize[2] == uv_w) {
            memcpy(dst_u, f->data[1], uv_w * uv_h);
            memcpy(dst_v, f->data[2], uv_w * uv_h);
        } else {
            for (size_t y = 0u; y < uv_h; ++y) {
                memcpy(dst_u + y * uv_w, f->data[1] + y * (size_t)f->linesize[1], uv_w);
                memcpy(dst_v + y * uv_w, f->data[2] + y * (size_t)f->linesize[2], uv_w);
            }
        }
        out->format = TDC_DIAG_VIDEO_I420;
    } else {
        return false;
    }

    out->width = w;
    out->height = h;
    out->pts_us = f->pts;
    out->keyframe = ((f->flags & AV_FRAME_FLAG_KEY) != 0);
    out->data = dec->pack_buf;
    out->size = needed;
    out->hw_frame = NULL;
    return true;
}

static bool extract_nv12_drm_planes(const AVFrame *drm_frame,
                                    uint32_t width,
                                    uint32_t height,
                                    TdcHwDmaBufPlanes *out)
{
    if (drm_frame == NULL || drm_frame->format != AV_PIX_FMT_DRM_PRIME
        || drm_frame->data[0] == NULL || out == NULL) {
        return false;
    }
    const AVDRMFrameDescriptor *desc = (const AVDRMFrameDescriptor *)drm_frame->data[0];
    if (desc->nb_objects <= 0 || desc->nb_layers <= 0) {
        return false;
    }

    memset(out, 0, sizeof(*out));
    out->width = width;
    out->height = height;
    out->fds[0] = -1;
    out->fds[1] = -1;

    uint32_t p_idx = 0u;
    for (int l = 0; l < desc->nb_layers && p_idx < 2u; ++l) {
        for (int p = 0; p < desc->layers[l].nb_planes && p_idx < 2u; ++p) {
            int oi = desc->layers[l].planes[p].object_index;
            if (oi < 0 || oi >= desc->nb_objects || desc->objects[oi].fd < 0) {
                return false;
            }
            out->fds[p_idx] = desc->objects[oi].fd;
            out->offsets[p_idx] = (uint32_t)desc->layers[l].planes[p].offset;
            out->pitches[p_idx] = (uint32_t)desc->layers[l].planes[p].pitch;
            out->modifiers[p_idx] = desc->objects[oi].format_modifier;
            out->obj_sizes[p_idx] = (uint64_t)desc->objects[oi].size;
            out->obj_indices[p_idx] = (uint32_t)oi;
            p_idx++;
        }
    }
    if (p_idx != 2u || out->pitches[0] < width || out->pitches[1] < width) {
        return false;
    }
    out->plane_count = 2u;
    return true;
}

static TdcHwFrameObj *create_hw_drm_frame(const AVFrame *va_src)
{
    if (va_src == NULL || va_src->format != AV_PIX_FMT_VAAPI
        || va_src->width < 2 || va_src->height < 2) {
        return NULL;
    }
    TdcHwFrameObj *obj = (TdcHwFrameObj *)calloc(1u, sizeof(*obj));
    if (obj == NULL) {
        return NULL;
    }
    atomic_init(&obj->refs, 1u);
    obj->va_frame = av_frame_clone(va_src);
    obj->drm_frame = av_frame_alloc();
    if (obj->va_frame == NULL || obj->drm_frame == NULL) {
        tdc_hw_frame_unref(obj);
        return NULL;
    }
    obj->drm_frame->format = AV_PIX_FMT_DRM_PRIME;
    if (av_hwframe_map(obj->drm_frame, obj->va_frame,
                       AV_HWFRAME_MAP_READ | AV_HWFRAME_MAP_DIRECT) < 0) {
        tdc_hw_frame_unref(obj);
        return NULL;
    }
    if (!extract_nv12_drm_planes(obj->drm_frame,
                                 (uint32_t)va_src->width,
                                 (uint32_t)va_src->height,
                                 &obj->planes)) {
        tdc_hw_frame_unref(obj);
        return NULL;
    }
    return obj;
}

void *tdc_hw_frame_ref(void *hw_frame)
{
    if (hw_frame == NULL) {
        return NULL;
    }
    TdcHwFrameObj *obj = (TdcHwFrameObj *)hw_frame;
    atomic_fetch_add_explicit(&obj->refs, 1u, memory_order_relaxed);
    return obj;
}

void tdc_hw_frame_unref(void *hw_frame)
{
    if (hw_frame == NULL) {
        return;
    }
    TdcHwFrameObj *obj = (TdcHwFrameObj *)hw_frame;
    if (atomic_fetch_sub_explicit(&obj->refs, 1u, memory_order_acq_rel) == 1u) {
        if (obj->drm_frame != NULL) {
            av_frame_free(&obj->drm_frame);
        }
        if (obj->va_frame != NULL) {
            av_frame_free(&obj->va_frame);
        }
        free(obj);
    }
}

bool tdc_hw_frame_get_dmabuf(const void *hw_frame, TdcHwDmaBufPlanes *out_planes)
{
    if (hw_frame == NULL || out_planes == NULL) {
        return false;
    }
    const TdcHwFrameObj *obj = (const TdcHwFrameObj *)hw_frame;
    if (obj->planes.plane_count != 2u) {
        return false;
    }
    *out_planes = obj->planes;
    return true;
}

bool tdc_hw_frame_transfer_cpu_nv12(const void *hw_frame,
                                    uint8_t **io_buf,
                                    size_t *io_cap,
                                    size_t *out_size)
{
    if (hw_frame == NULL || io_buf == NULL || io_cap == NULL || out_size == NULL) {
        return false;
    }
    const TdcHwFrameObj *obj = (const TdcHwFrameObj *)hw_frame;
    if (obj->va_frame == NULL) {
        return false;
    }
    AVFrame *sw = av_frame_alloc();
    if (sw == NULL) {
        return false;
    }
    sw->format = AV_PIX_FMT_NV12;
    if (av_hwframe_transfer_data(sw, obj->va_frame, 0) < 0) {
        av_frame_free(&sw);
        return false;
    }
    uint32_t w = (uint32_t)sw->width;
    uint32_t h = (uint32_t)sw->height;
    size_t y_size = (size_t)w * (size_t)h;
    size_t uv_h = (size_t)(h + 1u) / 2u;
    size_t uv_w = (size_t)(w + 1u) / 2u;
    size_t needed = y_size + 2u * uv_w * uv_h;
    if (*io_cap < needed) {
        uint8_t *nb = (uint8_t *)realloc(*io_buf, needed);
        if (nb == NULL) {
            av_frame_free(&sw);
            return false;
        }
        *io_buf = nb;
        *io_cap = needed;
    }
    if ((uint32_t)sw->linesize[0] == w) {
        memcpy(*io_buf, sw->data[0], y_size);
    } else {
        for (uint32_t y = 0u; y < h; ++y) {
            memcpy(*io_buf + (size_t)y * w,
                   sw->data[0] + (size_t)y * (size_t)sw->linesize[0],
                   w);
        }
    }
    uint8_t *dst_uv = *io_buf + y_size;
    if ((uint32_t)sw->linesize[1] == w) {
        memcpy(dst_uv, sw->data[1], uv_h * (size_t)w);
    } else {
        for (size_t y = 0u; y < uv_h; ++y) {
            memcpy(dst_uv + y * w,
                   sw->data[1] + y * (size_t)sw->linesize[1],
                   w);
        }
    }
    *out_size = needed;
    av_frame_free(&sw);
    return true;
}

int tdc_video_decoder_decode(TdcVideoDecoder *dec,
                             const uint8_t *packet,
                             size_t packet_size,
                             int64_t pts_us,
                             bool is_keyframe,
                             TdcDecodedFrameFn on_frame,
                             void *user_data)
{
    if (dec == NULL || packet == NULL || packet_size == 0u) {
        return -1;
    }

    if (dec->awaiting_keyframe && !is_keyframe) {
        return 0; /* Drop delta frames cleanly until keyframe arrives. */
    }

    size_t prefix = (dec->prepend_config && dec->config_buf != NULL && dec->config_len > 0u)
                        ? dec->config_len
                        : 0u;
    size_t total = prefix + packet_size;

    av_packet_unref(dec->pkt);
    if (av_new_packet(dec->pkt, (int)total) < 0) {
        return -1;
    }
    if (prefix > 0u) {
        memcpy(dec->pkt->data, dec->config_buf, prefix);
        dec->prepend_config = false;
    }
    memcpy(dec->pkt->data + prefix, packet, packet_size);
    dec->pkt->pts = pts_us;
    if (is_keyframe) {
        dec->pkt->flags |= AV_PKT_FLAG_KEY;
    }

    int rc = avcodec_send_packet(dec->ctx, dec->pkt);
    av_packet_unref(dec->pkt);
    if (rc < 0) {
        dec->awaiting_keyframe = true;
        return -1;
    }

    int emitted = 0;
    for (;;) {
        rc = avcodec_receive_frame(dec->ctx, dec->frame);
        if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF) {
            break;
        }
        if (rc < 0) {
            dec->awaiting_keyframe = true;
            return -1;
        }

        if (dec->frame->format == AV_PIX_FMT_VAAPI && dec->prefer_dmabuf) {
            TdcHwFrameObj *hw_obj = create_hw_drm_frame(dec->frame);
            if (hw_obj != NULL) {
                dec->awaiting_keyframe = false;
                dec->decode_path = TDC_DIAG_DECODE_VAAPI;
                dec->transfer_path = TDC_DIAG_TRANSFER_DMABUF;

                TdcDecodedFrame out;
                memset(&out, 0, sizeof(out));
                out.width = (uint32_t)dec->frame->width;
                out.height = (uint32_t)dec->frame->height;
                out.pts_us = dec->frame->pts;
                out.format = TDC_DIAG_VIDEO_NV12;
                out.keyframe = ((dec->frame->flags & AV_FRAME_FLAG_KEY) != 0);
                out.hw_frame = hw_obj;

                if (on_frame != NULL) {
                    on_frame(&out, user_data);
                }
                tdc_hw_frame_unref(hw_obj);
                emitted++;
                av_frame_unref(dec->frame);
                continue;
            }
            /* Mapping to DRM_PRIME failed: fall through cleanly to CPU readback. */
            dec->transfer_path = TDC_DIAG_TRANSFER_GPU_READBACK;
        }

        const AVFrame *src = dec->frame;
        if (dec->frame->format == AV_PIX_FMT_VAAPI) {
            av_frame_unref(dec->sw_frame);
            dec->sw_frame->format = AV_PIX_FMT_NV12;
            if (av_hwframe_transfer_data(dec->sw_frame, dec->frame, 0) < 0) {
                av_frame_unref(dec->frame);
                return -1;
            }
            dec->sw_frame->pts = dec->frame->pts;
            dec->sw_frame->flags = dec->frame->flags;
            src = dec->sw_frame;
        } else {
            /* Update reported path if decoder selected software pixels. */
            if (dec->decode_path == TDC_DIAG_DECODE_VAAPI) {
                dec->decode_path = TDC_DIAG_DECODE_CPU;
                dec->transfer_path = TDC_DIAG_TRANSFER_CPU;
                dec->fallback_reason = TDC_FALLBACK_FORMAT;
            }
        }

        dec->awaiting_keyframe = false;

        TdcDecodedFrame out;
        if (pack_cpu_frame(dec, src, &out)) {
            if (on_frame != NULL) {
                on_frame(&out, user_data);
            }
            emitted++;
        }

        av_frame_unref(dec->sw_frame);
        av_frame_unref(dec->frame);
    }
    return emitted;
}

TdcDiagDecodePath tdc_video_decoder_path(const TdcVideoDecoder *dec)
{
    return (dec != NULL) ? dec->decode_path : TDC_DIAG_DECODE_UNKNOWN;
}

TdcDiagTransferPath tdc_video_decoder_transfer_path(const TdcVideoDecoder *dec)
{
    return (dec != NULL) ? dec->transfer_path : TDC_DIAG_TRANSFER_UNKNOWN;
}

TdcFallbackReason tdc_video_decoder_fallback_reason(const TdcVideoDecoder *dec)
{
    return (dec != NULL) ? dec->fallback_reason : TDC_FALLBACK_NONE;
}

bool tdc_video_decoder_awaiting_keyframe(const TdcVideoDecoder *dec)
{
    return (dec != NULL) ? dec->awaiting_keyframe : true;
}
