#define _GNU_SOURCE

#include "audio_pipe.h"

#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libavutil/samplefmt.h>
#include <libswresample/swresample.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define TDC_AUDIO_OUT_RATE     48000
#define TDC_AUDIO_OUT_CHANNELS 2

struct TdcAudioPipe {
    TdcAudioInputCodec codec;
    AVCodecContext  *dec_ctx;
    AVPacket        *pkt;
    AVFrame         *frame;
    SwrContext      *swr;

    enum AVSampleFormat swr_in_fmt;
    int                 swr_in_rate;
    int                 swr_in_channels;

    int16_t         *out_buf;
    size_t           out_buf_samples; /* total int16 elements */
    double           last_comp_ppm;
};

static bool ensure_swr(TdcAudioPipe *p,
                       enum AVSampleFormat in_fmt,
                       int in_rate,
                       const AVChannelLayout *in_layout)
{
    int in_ch = in_layout->nb_channels;
    if (p->swr != NULL
        && p->swr_in_fmt == in_fmt
        && p->swr_in_rate == in_rate
        && p->swr_in_channels == in_ch) {
        return true;
    }

    if (p->swr != NULL) {
        swr_free(&p->swr);
    }

    AVChannelLayout out_layout;
    av_channel_layout_default(&out_layout, TDC_AUDIO_OUT_CHANNELS);

    int rc = swr_alloc_set_opts2(&p->swr,
                                 &out_layout,
                                 AV_SAMPLE_FMT_S16,
                                 TDC_AUDIO_OUT_RATE,
                                 in_layout,
                                 in_fmt,
                                 in_rate,
                                 0,
                                 NULL);
    av_channel_layout_uninit(&out_layout);
    if (rc < 0 || p->swr == NULL) {
        return false;
    }

    /* Always force resampling enabled even when in_rate == out_rate so
     * swr_set_compensation() never fails with EINVAL on equal-rate streams. */
    (void)av_opt_set_int(p->swr, "flags", SWR_FLAG_RESAMPLE, 0);

    if (swr_init(p->swr) < 0) {
        swr_free(&p->swr);
        return false;
    }

    p->swr_in_fmt = in_fmt;
    p->swr_in_rate = in_rate;
    p->swr_in_channels = in_ch;
    return true;
}

static bool ensure_out_buf(TdcAudioPipe *p, size_t needed_samples)
{
    if (p->out_buf_samples >= needed_samples) {
        return true;
    }
    int16_t *nb = (int16_t *)realloc(p->out_buf, needed_samples * sizeof(int16_t));
    if (nb == NULL) {
        return false;
    }
    p->out_buf = nb;
    p->out_buf_samples = needed_samples;
    return true;
}

TdcAudioPipe *tdc_audio_pipe_create(const TdcAudioPipeConfig *cfg)
{
    if (cfg == NULL) {
        return NULL;
    }

    TdcAudioPipe *p = (TdcAudioPipe *)calloc(1u, sizeof(*p));
    if (p == NULL) {
        return NULL;
    }
    p->codec = cfg->codec;
    int in_rate = (cfg->in_sample_rate > 0u) ? (int)cfg->in_sample_rate : TDC_AUDIO_OUT_RATE;
    int in_ch = (cfg->in_channels > 0u) ? (int)cfg->in_channels : TDC_AUDIO_OUT_CHANNELS;

    if (cfg->codec == TDC_AUDIO_IN_PCM_S16LE) {
        AVChannelLayout in_layout;
        av_channel_layout_default(&in_layout, in_ch);
        bool ok = ensure_swr(p, AV_SAMPLE_FMT_S16, in_rate, &in_layout);
        av_channel_layout_uninit(&in_layout);
        if (!ok) {
            tdc_audio_pipe_destroy(p);
            return NULL;
        }
        return p;
    }

    enum AVCodecID cid = AV_CODEC_ID_NONE;
    switch (cfg->codec) {
    case TDC_AUDIO_IN_OPUS: cid = AV_CODEC_ID_OPUS; break;
    case TDC_AUDIO_IN_AAC:  cid = AV_CODEC_ID_AAC;  break;
    default:
        tdc_audio_pipe_destroy(p);
        return NULL;
    }

    const AVCodec *codec = avcodec_find_decoder(cid);
    if (codec == NULL) {
        tdc_audio_pipe_destroy(p);
        return NULL;
    }

    p->dec_ctx = avcodec_alloc_context3(codec);
    p->pkt = av_packet_alloc();
    p->frame = av_frame_alloc();
    if (p->dec_ctx == NULL || p->pkt == NULL || p->frame == NULL) {
        tdc_audio_pipe_destroy(p);
        return NULL;
    }

    p->dec_ctx->sample_rate = in_rate;
    av_channel_layout_default(&p->dec_ctx->ch_layout, in_ch);

    if (cfg->extradata != NULL && cfg->extradata_size > 0u) {
        p->dec_ctx->extradata = (uint8_t *)av_mallocz(cfg->extradata_size + AV_INPUT_BUFFER_PADDING_SIZE);
        if (p->dec_ctx->extradata == NULL) {
            tdc_audio_pipe_destroy(p);
            return NULL;
        }
        memcpy(p->dec_ctx->extradata, cfg->extradata, cfg->extradata_size);
        p->dec_ctx->extradata_size = (int)cfg->extradata_size;
    }

    if (avcodec_open2(p->dec_ctx, codec, NULL) < 0) {
        tdc_audio_pipe_destroy(p);
        return NULL;
    }

    /* Pre-initialize swr cleanly for default format; reconfigures if decoded frame differs. */
    enum AVSampleFormat init_fmt = (p->dec_ctx->sample_fmt != AV_SAMPLE_FMT_NONE)
                                       ? p->dec_ctx->sample_fmt
                                       : AV_SAMPLE_FMT_FLTP;
    if (!ensure_swr(p, init_fmt, in_rate, &p->dec_ctx->ch_layout)) {
        tdc_audio_pipe_destroy(p);
        return NULL;
    }
    return p;
}

void tdc_audio_pipe_destroy(TdcAudioPipe *pipe)
{
    if (pipe == NULL) {
        return;
    }
    if (pipe->swr != NULL) {
        swr_free(&pipe->swr);
    }
    if (pipe->frame != NULL) {
        av_frame_free(&pipe->frame);
    }
    if (pipe->pkt != NULL) {
        av_packet_free(&pipe->pkt);
    }
    if (pipe->dec_ctx != NULL) {
        avcodec_free_context(&pipe->dec_ctx);
    }
    free(pipe->out_buf);
    free(pipe);
}

bool tdc_audio_pipe_set_compensation_ppm(TdcAudioPipe *pipe, double ppm)
{
    if (pipe == NULL || pipe->swr == NULL || !isfinite(ppm)) {
        return false;
    }
    if (ppm > 500.0) {
        ppm = 500.0;
    } else if (ppm < -500.0) {
        ppm = -500.0;
    }
    /* Apply over a 1-second window (48000 samples). */
    const int dist = TDC_AUDIO_OUT_RATE;
    int delta = (int)llround((ppm / 1000000.0) * (double)dist);
    if (swr_set_compensation(pipe->swr, delta, dist) < 0) {
        return false;
    }
    pipe->last_comp_ppm = ppm;
    return true;
}

static int resample_and_push(TdcAudioPipe *p,
                             const uint8_t *const *in_data,
                             int in_frames,
                             uint64_t now_ns,
                             TdcAudioRing *ring)
{
    int64_t delay = swr_get_delay(p->swr, p->swr_in_rate);
    int64_t out_frames_est = av_rescale_rnd(delay + in_frames,
                                            TDC_AUDIO_OUT_RATE,
                                            p->swr_in_rate,
                                            AV_ROUND_UP) + 64;
    if (out_frames_est <= 0) {
        return 0;
    }

    size_t needed = (size_t)out_frames_est * TDC_AUDIO_OUT_CHANNELS;
    if (!ensure_out_buf(p, needed)) {
        return -1;
    }

    uint8_t *out_planes[1] = { (uint8_t *)p->out_buf };
    int converted = swr_convert(p->swr, out_planes, (int)out_frames_est, in_data, in_frames);
    if (converted < 0) {
        return -1;
    }
    if (converted == 0) {
        return 0;
    }

    uint32_t total_samples = (uint32_t)converted * TDC_AUDIO_OUT_CHANNELS;
    if (ring != NULL) {
        (void)tdc_audio_ring_push(ring, p->out_buf, total_samples, now_ns);
    }
    return (int)total_samples;
}

int tdc_audio_pipe_ingest(TdcAudioPipe *pipe,
                          const uint8_t *packet,
                          size_t packet_size,
                          int64_t pts_us,
                          uint64_t now_ns,
                          TdcAudioRing *ring)
{
    if (pipe == NULL || packet == NULL || packet_size == 0u) {
        return -1;
    }

    if (pipe->codec == TDC_AUDIO_IN_PCM_S16LE) {
        size_t frame_bytes = (size_t)pipe->swr_in_channels * sizeof(int16_t);
        if (frame_bytes == 0u || packet_size < frame_bytes) {
            return 0;
        }
        int in_frames = (int)(packet_size / frame_bytes);
        const uint8_t *in_planes[1] = { packet };
        return resample_and_push(pipe, in_planes, in_frames, now_ns, ring);
    }

    av_packet_unref(pipe->pkt);
    if (av_new_packet(pipe->pkt, (int)packet_size) < 0) {
        return -1;
    }
    memcpy(pipe->pkt->data, packet, packet_size);
    pipe->pkt->pts = pts_us;

    if (avcodec_send_packet(pipe->dec_ctx, pipe->pkt) < 0) {
        av_packet_unref(pipe->pkt);
        return -1;
    }
    av_packet_unref(pipe->pkt);

    int total_pushed = 0;
    for (;;) {
        int rc = avcodec_receive_frame(pipe->dec_ctx, pipe->frame);
        if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF) {
            break;
        }
        if (rc < 0) {
            return -1;
        }

        if (!ensure_swr(pipe,
                        (enum AVSampleFormat)pipe->frame->format,
                        pipe->frame->sample_rate,
                        &pipe->frame->ch_layout)) {
            av_frame_unref(pipe->frame);
            return -1;
        }

        int pushed = resample_and_push(pipe,
                                       (const uint8_t *const *)pipe->frame->extended_data,
                                       pipe->frame->nb_samples,
                                       now_ns,
                                       ring);
        av_frame_unref(pipe->frame);
        if (pushed < 0) {
            return -1;
        }
        total_pushed += pushed;
    }
    return total_pushed;
}

uint64_t tdc_audio_pipe_delay_us(const TdcAudioPipe *pipe)
{
    if (pipe == NULL || pipe->swr == NULL) {
        return 0u;
    }
    int64_t d = swr_get_delay(pipe->swr, 1000000);
    return (d > 0) ? (uint64_t)d : 0u;
}
