#define _GNU_SOURCE

#include "pw_receiver.h"

#include <math.h>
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

struct TdcPwReceiver {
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
        && buf->datas[0].chunk != NULL && buf->datas[0].chunk->size > 0u) {
        const uint8_t *base = (const uint8_t *)buf->datas[0].data + buf->datas[0].chunk->offset;
        size_t sz = buf->datas[0].chunk->size;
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
        && buf->datas[0].chunk != NULL && buf->datas[0].chunk->size >= sizeof(int16_t)) {
        const int16_t *pcm = (const int16_t *)((const uint8_t *)buf->datas[0].data
                                               + buf->datas[0].chunk->offset);
        size_t n = buf->datas[0].chunk->size / sizeof(int16_t);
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

static TdcPwReceiver *rx_create_common(bool is_video, const char *target_object)
{
    pthread_once(&g_rx_pw_once, rx_pw_init_once);

    TdcPwReceiver *rx = (TdcPwReceiver *)calloc(1u, sizeof(*rx));
    if (rx == NULL) {
        return NULL;
    }
    rx->is_video = is_video;

    rx->loop = pw_thread_loop_new(is_video ? "tdc-rx-video" : "tdc-rx-audio", NULL);
    if (rx->loop == NULL) {
        free(rx);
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
            PW_KEY_TARGET_OBJECT, (target_object != NULL) ? target_object : "",
            NULL);
        rx->stream = pw_stream_new(rx->core, "TuxDroid Receiver Video", props);
    } else {
        struct pw_properties *props = pw_properties_new(
            PW_KEY_MEDIA_TYPE, "Audio",
            PW_KEY_MEDIA_CATEGORY, "Capture",
            PW_KEY_MEDIA_ROLE, "Communication",
            PW_KEY_NODE_NAME, "tuxdroid.receiver.audio",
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
    return rx_create_common(true, target_object);
}

TdcPwReceiver *tdc_pw_receiver_start_audio(const char *target_object)
{
    return rx_create_common(false, target_object);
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
