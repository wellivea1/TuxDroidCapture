#define _GNU_SOURCE

#include "pw_receiver.h"

#include <math.h>
#include <stdatomic.h>
#include <time.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <spa/param/video/format-utils.h>
#include <spa/pod/builder.h>
#pragma GCC diagnostic pop

static pthread_once_t g_rx_pw_once = PTHREAD_ONCE_INIT;

static void rx_pw_init_once(void)
{
    pw_init(NULL, NULL);
}

#define SNAP_WIDTH 384u
#define SNAP_HEIGHT 216u
#define QUEUE 32u
typedef struct {
    int64_t pts, arrival, sequence, width, height, size, dropped, delay_ns, flags, rate;
} Observation;
typedef struct {
    Observation headers[QUEUE];
    _Atomic unsigned write, read;
    unsigned dropped;
    size_t stride;
    uint8_t data[];
} Samples;

struct TdcPwReceiver {
    Samples *samples;
    TdcPcmSink sink;
    void *target;
    _Atomic bool armed;
    bool                   is_video;
    struct pw_thread_loop *loop;
    struct pw_context     *context;
    struct pw_core        *core;
    struct pw_stream      *stream;
    struct spa_hook        listener;

    uint32_t               spa_video_fmt;
    TdcPwVideoRxStats      video;
    TdcPwAudioRxStats      audio;
};

static inline uint8_t clip8(int x) { return (uint8_t)(x<0 ? 0 : x>255 ? 255 : x); }

/* Bounded thumbnail on the independent receiver thread. Never hold a graph buffer
 * across the agent call. All TuxDroid camera outputs are tightly packed. */
static bool thumbnail(TdcPwReceiver *rx, const uint8_t *src, size_t len,
                      uint8_t *dst, Observation *o)
{
    uint32_t w=rx->video.width, h=rx->video.height;
    bool bgra=rx->spa_video_fmt==SPA_VIDEO_FORMAT_BGRA;
    if (!w || !h || w>3840 || h>2160 || (w&1) || (h&1) ||
        len<(bgra?w*h*4:w*h*3/2)) return false;
    uint32_t tw=SNAP_WIDTH, th=h*tw/w;
    if (th>SNAP_HEIGHT) { th=SNAP_HEIGHT; tw=w*th/h; }
    if (!tw || !th) return false;
    o->width=tw; o->height=th; o->size=tw*th*3;
    for (uint32_t j=0;j<th;j++) for (uint32_t i=0;i<tw;i++) {
        unsigned x=i*w/tw,y=j*h/th,p=y*w+x;
        if (bgra) {
            *dst++=src[4*p+2]; *dst++=src[4*p+1]; *dst++=src[4*p];
        } else {
            unsigned k=(y/2)*(w/2)+x/2;
            bool nv=rx->spa_video_fmt==SPA_VIDEO_FORMAT_NV12;
            int u=src[w*h+(nv?2*k:k)]-128;
            int v=src[w*h+(nv?2*k+1:k+w*h/4)]-128;
            int c=(src[p]-16)*298;
            *dst++=clip8((c+409*v+128)>>8);
            *dst++=clip8((c-100*u-208*v+128)>>8);
            *dst++=clip8((c+516*u+128)>>8);
        }
    }
    return true;
}

static void receive(TdcPwReceiver *rx, struct spa_buffer *buf, const void *data, size_t len)
{
    if (!rx->samples && !rx->sink) return;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC,&ts);
    uint64_t now=(uint64_t)ts.tv_sec*1000000000+ts.tv_nsec;
    if (rx->sink) {
        if (atomic_load(&rx->armed) && !rx->is_video && len%4==0)
            rx->sink(rx->target,data,len/2,now);
        return;
    }
    Samples *q=rx->samples;
    unsigned wr=atomic_load(&q->write);
    if (wr-q->read>=QUEUE) { q->dropped++; return; }
    struct spa_meta_header *h=spa_buffer_find_meta_data(buf,SPA_META_Header,sizeof(*h));
    struct pw_time tm={0};
    pw_stream_get_time_n(rx->stream,&tm,sizeof(tm));
    /* PipeWire's audio adapter often consumes the producer SPA header.
     * In that case use the graph clock correlated with the sample position.
     * Keep arrival time separate for continuity and staleness checks. */
    bool graph=!rx->is_video && (!h || h->pts<=0) && tm.now>0 && tm.rate.denom;
    Observation o={.pts=graph?tm.now:(h?h->pts:0),.arrival=now,
        .sequence=graph?(int64_t)tm.ticks:(h?(int64_t)h->seq:-1),
        .flags=(h?h->flags:0)|(graph?0x10000:0),.dropped=q->dropped,
        .rate=rx->audio.sample_rate,
        .delay_ns=tm.rate.denom?(int64_t)(tm.delay*1e9*tm.rate.num/tm.rate.denom):0};
    uint8_t *out=q->data+(wr%QUEUE)*q->stride;
    if (rx->is_video) {
        if (!thumbnail(rx,data,len,out,&o)) { q->dropped++; return; }
    } else {
        if (len>q->stride || len%4) { q->dropped++; return; }
        memcpy(out,data,len); o.size=len;
    }
    q->headers[wr%QUEUE]=o;
    atomic_store(&q->write,wr+1);
}

int tdc_rx_read(TdcPwReceiver *rx, int64_t *header, uint8_t *dst, size_t capacity)
{
    Samples *q=rx->samples;
    if (!q) return -1;
    unsigned rd=q->read;
    if (rd==q->write) return 0;
    Observation o=q->headers[rd%QUEUE];
    if ((size_t)o.size>capacity) return -1;
    memcpy(header,&o,sizeof(o));
    memcpy(dst,q->data+rd%QUEUE*q->stride,(size_t)o.size);
    atomic_store(&q->read,rd+1);
    return 1;
}

uint32_t tdc_rx_node(TdcPwReceiver *rx)
{
    pw_thread_loop_lock(rx->loop);
    uint32_t id=pw_stream_get_node_id(rx->stream);
    pw_thread_loop_unlock(rx->loop);
    return id;
}
void tdc_rx_arm(TdcPwReceiver *rx, bool enable) { rx->armed=enable; }

static uint64_t fnv1a_sample_hash(const uint8_t *data, size_t len)
{
    uint64_t h = 14695981039346656037ULL;
    size_t step = (len > 4096u) ? (len / 4096u) : 1u;
    for (size_t i = 0u; i < len; i += step) {
        h ^= (uint64_t)data[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static void request_timestamps(TdcPwReceiver *rx)
{
    if (!rx->samples) return;
    uint8_t mem[256];
    struct spa_pod_builder b=SPA_POD_BUILDER_INIT(mem,sizeof(mem));
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
    const struct spa_pod *params[]={spa_pod_builder_add_object(&b,
        SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
        SPA_PARAM_META_type, SPA_POD_Id(SPA_META_Header),
        SPA_PARAM_META_size, SPA_POD_Int((int32_t)sizeof(struct spa_meta_header)))};
#pragma GCC diagnostic pop
    pw_stream_update_params(rx->stream,params,1);
}

static void on_rx_video_param_changed(void *userdata, uint32_t id, const struct spa_pod *param)
{
    TdcPwReceiver *rx = (TdcPwReceiver *)userdata;
    if (param == NULL || id != SPA_PARAM_Format) {
        return;
    }
    struct spa_video_info_raw info;
    memset(&info, 0, sizeof(info));
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
    if (spa_format_video_raw_parse(param, &info) < 0) {
        return;
    }
#pragma GCC diagnostic pop

    request_timestamps(rx);
    rx->spa_video_fmt = info.format;
    rx->video.has_format = true;
    rx->video.width = info.size.width;
    rx->video.height = info.size.height;
    rx->video.fps_num = info.framerate.num;
    rx->video.fps_den = info.framerate.denom;
    switch (info.format) {
    case SPA_VIDEO_FORMAT_NV12: rx->video.format = TDC_DIAG_VIDEO_NV12; break;
    case SPA_VIDEO_FORMAT_I420: rx->video.format = TDC_DIAG_VIDEO_I420; break;
    case SPA_VIDEO_FORMAT_BGRA:
    case SPA_VIDEO_FORMAT_BGRx: rx->video.format = TDC_DIAG_VIDEO_BGRA; break;
    default: rx->video.format = TDC_DIAG_VIDEO_UNKNOWN; break;
    }
}

static void on_rx_video_process(void *userdata)
{
    TdcPwReceiver *rx = (TdcPwReceiver *)userdata;
    struct pw_buffer *b = pw_stream_dequeue_buffer(rx->stream);
    if (b == NULL) {
        return;
    }

    struct spa_buffer *buf = b->buffer;
    if (buf != NULL && buf->n_datas > 0u && buf->datas[0].data != NULL
        && buf->datas[0].chunk != NULL
        && buf->datas[0].chunk->offset <= buf->datas[0].maxsize
        && buf->datas[0].chunk->size <= buf->datas[0].maxsize-buf->datas[0].chunk->offset
        && buf->datas[0].chunk->size > 0u) {
        const uint8_t *base = (const uint8_t *)buf->datas[0].data + buf->datas[0].chunk->offset;
        size_t sz = buf->datas[0].chunk->size;
        if (rx->samples) {
            receive(rx,buf,base,sz);
            pw_stream_queue_buffer(rx->stream,b);
            return;
        }
        uint32_t w = rx->video.width;
        uint32_t h = rx->video.height;

        double sum = 0.0;
        double sum_sq = 0.0;
        size_t count = 0u;

        if (w > 0u && h > 0u && (rx->spa_video_fmt == SPA_VIDEO_FORMAT_NV12
                                 || rx->spa_video_fmt == SPA_VIDEO_FORMAT_I420)) {
            size_t y_len = (size_t)w * (size_t)h;
            if (y_len > sz) {
                y_len = sz;
            }
            for (size_t i = 0u; i < y_len; i += 7u) {
                double y = (double)base[i];
                sum += y;
                sum_sq += y * y;
                count++;
            }
        } else if (w > 0u && h > 0u) {
            size_t px_bytes = (size_t)w * (size_t)h * 4u;
            if (px_bytes > sz) {
                px_bytes = sz;
            }
            for (size_t i = 0u; i + 3u < px_bytes; i += 28u) {
                double y = 0.0722 * (double)base[i]
                         + 0.7152 * (double)base[i + 1u]
                         + 0.2126 * (double)base[i + 2u];
                sum += y;
                sum_sq += y * y;
                count++;
            }
        }

        if (count > 0u) {
            double mean = sum / (double)count;
            double var = (sum_sq / (double)count) - mean * mean;
            rx->video.last_luma_mean = mean;
            rx->video.last_luma_stddev = (var > 0.0) ? sqrt(var) : 0.0;
        }
        rx->video.last_frame_hash = fnv1a_sample_hash(base, sz);
        rx->video.frames_received++;
    }

    pw_stream_queue_buffer(rx->stream, b);
}

static void on_rx_audio_param_changed(void *userdata, uint32_t id, const struct spa_pod *param)
{
    TdcPwReceiver *rx = (TdcPwReceiver *)userdata;
    if (param == NULL || id != SPA_PARAM_Format) {
        return;
    }
    struct spa_audio_info_raw info;
    memset(&info, 0, sizeof(info));
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
    if (spa_format_audio_raw_parse(param, &info) < 0) {
        return;
    }
#pragma GCC diagnostic pop

    request_timestamps(rx);
    rx->audio.has_format = true;
    rx->audio.sample_rate = info.rate;
    rx->audio.channels = info.channels;
}

static void on_rx_audio_process(void *userdata)
{
    TdcPwReceiver *rx = (TdcPwReceiver *)userdata;
    struct pw_buffer *b = pw_stream_dequeue_buffer(rx->stream);
    if (b == NULL) {
        return;
    }

    struct spa_buffer *buf = b->buffer;
    if (buf != NULL && buf->n_datas > 0u && buf->datas[0].data != NULL
        && buf->datas[0].chunk != NULL
        && buf->datas[0].chunk->offset <= buf->datas[0].maxsize
        && buf->datas[0].chunk->size <= buf->datas[0].maxsize-buf->datas[0].chunk->offset
        && buf->datas[0].chunk->size >= sizeof(int16_t)) {
        const int16_t *pcm = (const int16_t *)((const uint8_t *)buf->datas[0].data
                                               + buf->datas[0].chunk->offset);
        size_t n = buf->datas[0].chunk->size / sizeof(int16_t);
        if (rx->samples || rx->sink) {
            receive(rx,buf,pcm,n*sizeof(*pcm));
            pw_stream_queue_buffer(rx->stream,b);
            return;
        }
        int32_t max_abs = 0;
        double sum_sq = 0.0;
        for (size_t i = 0u; i < n; ++i) {
            int32_t v = (int32_t)pcm[i];
            int32_t a = (v < 0) ? -v : v;
            if (a > max_abs) {
                max_abs = a;
            }
            double s = (double)v / 32768.0;
            sum_sq += s * s;
        }
        rx->audio.last_buffer_max_abs = (max_abs > 32767) ? 32767 : (int16_t)max_abs;
        rx->audio.last_buffer_rms = (n > 0u) ? sqrt(sum_sq / (double)n) : 0.0;
        rx->audio.buffers_received++;
        rx->audio.samples_received += n;
        if (max_abs == 0) {
            rx->audio.silent_buffers++;
        } else {
            rx->audio.nonzero_buffers++;
        }
    }

    pw_stream_queue_buffer(rx->stream, b);
}

static const struct pw_stream_events g_rx_video_events = {
    PW_VERSION_STREAM_EVENTS,
    .param_changed = on_rx_video_param_changed,
    .process = on_rx_video_process,
};

static const struct pw_stream_events g_rx_audio_events = {
    PW_VERSION_STREAM_EVENTS,
    .param_changed = on_rx_audio_param_changed,
    .process = on_rx_audio_process,
};

static TdcPwReceiver *rx_create_common(bool is_video, const char *target_object, bool observe, TdcPcmSink sink, void *target)
{
    pthread_once(&g_rx_pw_once, rx_pw_init_once);

    TdcPwReceiver *rx = (TdcPwReceiver *)calloc(1u, sizeof(*rx));
    if (rx == NULL) {
        return NULL;
    }
    rx->is_video = is_video;
    rx->sink=sink;
    rx->target=target;
    if (observe && !sink) {
        size_t stride=is_video?SNAP_WIDTH*SNAP_HEIGHT*3:65536;
        rx->samples=calloc(1,sizeof(Samples)+QUEUE*stride);
        if (!rx->samples) {free(rx);return NULL;}
        rx->samples->stride=stride;
    }

    rx->loop = pw_thread_loop_new(is_video ? "tdc-rx-video" : "tdc-rx-audio", NULL);
    if (rx->loop == NULL) {
        free(rx->samples); free(rx);
        return NULL;
    }
    rx->context = pw_context_new(pw_thread_loop_get_loop(rx->loop), NULL, 0);
    if (rx->context == NULL || pw_thread_loop_start(rx->loop) < 0) {
        tdc_pw_receiver_stop(rx);
        return NULL;
    }

    pw_thread_loop_lock(rx->loop);
    rx->core = pw_context_connect(rx->context, NULL, 0);
    if (rx->core == NULL) {
        pw_thread_loop_unlock(rx->loop);
        tdc_pw_receiver_stop(rx);
        return NULL;
    }

    if (is_video) {
        struct pw_properties *props = pw_properties_new(
            PW_KEY_MEDIA_TYPE, "Video",
            PW_KEY_MEDIA_CATEGORY, "Capture",
            PW_KEY_MEDIA_ROLE, "Camera",
            PW_KEY_NODE_NAME, "tuxdroid.receiver.video",
            "node.dont-fallback", "true", PW_KEY_NODE_DONT_RECONNECT, "true",
            PW_KEY_TARGET_OBJECT, (target_object != NULL) ? target_object : "",
            NULL);
        rx->stream = pw_stream_new(rx->core, "TuxDroid Receiver Video", props);
    } else {
        struct pw_properties *props = pw_properties_new(
            PW_KEY_MEDIA_TYPE, "Audio",
            PW_KEY_MEDIA_CATEGORY, "Capture",
            PW_KEY_MEDIA_ROLE, "Communication",
            PW_KEY_NODE_NAME, "tuxdroid.receiver.audio",
            "node.dont-fallback", "true", PW_KEY_NODE_DONT_RECONNECT, "true",
            PW_KEY_TARGET_OBJECT, (target_object != NULL) ? target_object : "",
            NULL);
        rx->stream = pw_stream_new(rx->core, "TuxDroid Receiver Audio", props);
    }
    if (rx->stream == NULL) {
        pw_thread_loop_unlock(rx->loop);
        tdc_pw_receiver_stop(rx);
        return NULL;
    }

    pw_stream_add_listener(rx->stream,
                           &rx->listener,
                           is_video ? &g_rx_video_events : &g_rx_audio_events,
                           rx);

    uint8_t buffer[1024];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
    const struct spa_pod *params[1];

    if (is_video) {
        struct spa_rectangle def_size = SPA_RECTANGLE(1280, 720);
        struct spa_rectangle min_size = SPA_RECTANGLE(160, 120);
        struct spa_rectangle max_size = SPA_RECTANGLE(3840, 2160);
        struct spa_fraction def_fps = SPA_FRACTION(30, 1);
        struct spa_fraction min_fps = SPA_FRACTION(1, 1);
        struct spa_fraction max_fps = SPA_FRACTION(60, 1);
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
        params[0] = (const struct spa_pod *)spa_pod_builder_add_object(
            &b,
            SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
            SPA_FORMAT_mediaType,      SPA_POD_Id(SPA_MEDIA_TYPE_video),
            SPA_FORMAT_mediaSubtype,   SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
            SPA_FORMAT_VIDEO_format,   SPA_POD_CHOICE_ENUM_Id(4,
                                                              SPA_VIDEO_FORMAT_NV12,
                                                              SPA_VIDEO_FORMAT_NV12,
                                                              SPA_VIDEO_FORMAT_I420,
                                                              SPA_VIDEO_FORMAT_BGRA),
            SPA_FORMAT_VIDEO_size,     SPA_POD_CHOICE_RANGE_Rectangle(&def_size, &min_size, &max_size),
            SPA_FORMAT_VIDEO_framerate, SPA_POD_CHOICE_RANGE_Fraction(&def_fps, &min_fps, &max_fps));
#pragma GCC diagnostic pop
    } else {
        struct spa_audio_info_raw raw;
        memset(&raw, 0, sizeof(raw));
        raw.format = SPA_AUDIO_FORMAT_S16_LE;
        raw.rate = 48000u;
        raw.channels = 2u;
        raw.position[0] = SPA_AUDIO_CHANNEL_FL;
        raw.position[1] = SPA_AUDIO_CHANNEL_FR;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
        params[0] = spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &raw);
#pragma GCC diagnostic pop
    }

    int res = pw_stream_connect(
        rx->stream,
        PW_DIRECTION_INPUT,
        PW_ID_ANY,
        (enum pw_stream_flags)(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS),
        params,
        1u);
    pw_thread_loop_unlock(rx->loop);

    if (res < 0) {
        tdc_pw_receiver_stop(rx);
        return NULL;
    }
    return rx;
}

TdcPwReceiver *tdc_pw_receiver_start_video(const char *target_object)
{
    return rx_create_common(true, target_object,false,NULL,NULL);
}

TdcPwReceiver *tdc_pw_receiver_start_audio(const char *target_object)
{
    return rx_create_common(false, target_object,false,NULL,NULL);
}

TdcPwReceiver *tdc_rx_open(bool video,const char *serial,TdcPcmSink sink,void *target)
{
    if (!serial || !*serial || strspn(serial,"0123456789")!=strlen(serial)) return NULL;
    return rx_create_common(video,serial,true,sink,target);
}

void tdc_pw_receiver_stop(TdcPwReceiver *rx)
{
    if (rx == NULL) {
        return;
    }
    if (rx->loop != NULL) {
        pw_thread_loop_lock(rx->loop);
        if (rx->stream != NULL) {
            spa_hook_remove(&rx->listener);
            pw_stream_destroy(rx->stream);
            rx->stream = NULL;
        }
        if (rx->core != NULL) {
            pw_core_disconnect(rx->core);
            rx->core = NULL;
        }
        pw_thread_loop_unlock(rx->loop);

        pw_thread_loop_stop(rx->loop);
        if (rx->context != NULL) {
            pw_context_destroy(rx->context);
            rx->context = NULL;
        }
        pw_thread_loop_destroy(rx->loop);
        rx->loop = NULL;
    }
    if (rx->samples) {
        explicit_bzero(rx->samples->data,rx->samples->stride*QUEUE);
        free(rx->samples);
    }
    free(rx);
}

bool tdc_pw_receiver_video_stats(TdcPwReceiver *rx, TdcPwVideoRxStats *out_stats)
{
    if (rx == NULL || !rx->is_video || out_stats == NULL || rx->loop == NULL) {
        return false;
    }
    pw_thread_loop_lock(rx->loop);
    *out_stats = rx->video;
    pw_thread_loop_unlock(rx->loop);
    return true;
}

bool tdc_pw_receiver_audio_stats(TdcPwReceiver *rx, TdcPwAudioRxStats *out_stats)
{
    if (rx == NULL || rx->is_video || out_stats == NULL || rx->loop == NULL) {
        return false;
    }
    pw_thread_loop_lock(rx->loop);
    *out_stats = rx->audio;
    pw_thread_loop_unlock(rx->loop);
    return true;
}
