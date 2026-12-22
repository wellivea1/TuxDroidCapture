#define _GNU_SOURCE

#include "pw_internal.h"
#include "platform_internal.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

static void camera_publish_neg_format(TdcPwCamera *cam, bool has_fmt)
{
    uint32_t seq = atomic_load_explicit(&cam->neg_seq, memory_order_relaxed);
    atomic_store_explicit(&cam->neg_seq, seq + 1u, memory_order_release);
    atomic_store_explicit(&cam->neg_has_format, has_fmt ? 1u : 0u, memory_order_relaxed);
    if (has_fmt) {
        atomic_store_explicit(&cam->neg_width, cam->width, memory_order_relaxed);
        atomic_store_explicit(&cam->neg_height, cam->height, memory_order_relaxed);
        atomic_store_explicit(&cam->neg_slate_fmt, (uint32_t)cam->slate_fmt, memory_order_relaxed);
        atomic_store_explicit(&cam->neg_fps_num, cam->fps_num, memory_order_relaxed);
        atomic_store_explicit(&cam->neg_fps_den, cam->fps_den, memory_order_relaxed);
    }
    atomic_store_explicit(&cam->neg_seq, seq + 2u, memory_order_release);
}

static uint64_t camera_frame_period_ns(const TdcPwCamera *cam)
{
    uint32_t num = (cam->fps_num > 0u) ? cam->fps_num : TDC_PW_CAMERA_DEFAULT_FPS;
    uint32_t den = (cam->fps_den > 0u) ? cam->fps_den : 1u;
    uint64_t period_ns = ((uint64_t)den * 1000000000ULL) / (uint64_t)num;
    if (period_ns < 4000000ULL) {
        period_ns = 4000000ULL; /* cap at 250 Hz safety */
    }
    return period_ns;
}

static void camera_emit_state(TdcPwCamera *cam, TdcError err)
{
    TdcPwNodeReport rep;
    memset(&rep, 0, sizeof(rep));
    rep.output = TDC_OUTPUT_CAMERA;
    rep.registration = cam->reg_state;
    rep.activity = cam->act_state;
    rep.node_id = cam->node_id;
    rep.negotiated_format_gen = cam->negotiated_format_gen;
    rep.has_negotiated_format = cam->has_format;
    if (cam->has_format) {
        rep.format.camera.format = cam->diag_fmt;
        rep.format.camera.size.width = cam->width;
        rep.format.camera.size.height = cam->height;
        rep.format.camera.fps.numerator = cam->fps_num;
        rep.format.camera.fps.denominator = cam->fps_den;
        rep.format.camera.transfer = TDC_DIAG_TRANSFER_MEMFD;
        rep.format.camera.sync = TDC_DIAG_SYNC_CPU_COMPLETE;
    }
    rep.error = err;
    tdc_pw_emit_node_event(cam->mgr, &rep);
}

static void camera_update_timer_delay(TdcPwCamera *cam, bool enable, uint64_t initial_delay_ns)
{
    if (cam->timer == NULL || cam->mgr == NULL || cam->mgr->loop == NULL) {
        return;
    }
    struct pw_loop *l = pw_thread_loop_get_loop(cam->mgr->loop);
    struct timespec value;
    struct timespec interval;
    memset(&value, 0, sizeof(value));
    memset(&interval, 0, sizeof(interval));

    if (enable) {
        uint64_t period_ns = camera_frame_period_ns(cam);
        uint64_t first_ns = (initial_delay_ns > period_ns) ? initial_delay_ns : period_ns;
        value.tv_sec = (time_t)(first_ns / 1000000000ULL);
        value.tv_nsec = (long)(first_ns % 1000000000ULL);
        interval.tv_sec = (time_t)(period_ns / 1000000000ULL);
        interval.tv_nsec = (long)(period_ns % 1000000000ULL);
    }
    pw_loop_update_timer(l, cam->timer, &value, &interval, false);
}

static void camera_update_timer(TdcPwCamera *cam, bool enable)
{
    camera_update_timer_delay(cam, enable, 0u);
}

/* Phase-locked wakeup fired immediately by tdc_outputs_commit_video_slot()
 * so live frames trigger PipeWire processing with zero timer beat jitter. */
static void on_camera_frame_event(void *userdata, uint64_t count)
{
    (void)count;
    TdcPwCamera *cam = (TdcPwCamera *)userdata;
    if (cam->stream == NULL || cam->act_state != TDC_PW_ACTIVITY_STREAMING) {
        return;
    }
    /* Scale fallback heartbeat delay dynamically behind active live cadence
     * (~2.5x frame interval, min 75 ms) so live frames never collide with timer ticks. */
    uint64_t period_ns = camera_frame_period_ns(cam);
    uint64_t fallback_ns = (period_ns * 5ULL) / 2ULL;
    if (fallback_ns < 75000000ULL) {
        fallback_ns = 75000000ULL;
    }
    camera_update_timer_delay(cam, true, fallback_ns);
    if (pw_stream_is_driving(cam->stream)) {
        pw_stream_trigger_process(cam->stream);
    }
}

static void on_camera_timer(void *userdata, uint64_t expirations)
{
    (void)expirations;
    TdcPwCamera *cam = (TdcPwCamera *)userdata;
    if (cam->stream == NULL || cam->act_state != TDC_PW_ACTIVITY_STREAMING) {
        return;
    }
    if (pw_stream_is_driving(cam->stream)) {
        pw_stream_trigger_process(cam->stream);
    }
}

static void apply_preference(TdcPwCamera *cam);

static void on_camera_state_changed(void *userdata,
                                    enum pw_stream_state old_state,
                                    enum pw_stream_state state,
                                    const char *error)
{
    (void)old_state;
    TdcPwCamera *cam = (TdcPwCamera *)userdata;
    TdcError err = TDC_OK;

    atomic_store_explicit(&cam->streaming,
                          (state == PW_STREAM_STATE_STREAMING),
                          memory_order_release);

    switch (state) {
    case PW_STREAM_STATE_ERROR:
        cam->reg_state = TDC_PW_REG_FAILED;
        cam->act_state = TDC_PW_ACTIVITY_IDLE;
        cam->node_id = TDC_NODE_ID_INVALID;
        cam->has_format = false;
        camera_publish_neg_format(cam, false);
        camera_update_timer(cam, false);
        err = (error != NULL) ? TDC_ERR_PIPEWIRE : TDC_ERR_PIPEWIRE;
        break;
    case PW_STREAM_STATE_UNCONNECTED:
        cam->reg_state = TDC_PW_REG_UNAVAILABLE;
        cam->act_state = TDC_PW_ACTIVITY_IDLE;
        cam->node_id = TDC_NODE_ID_INVALID;
        cam->has_format = false;
        camera_publish_neg_format(cam, false);
        camera_update_timer(cam, false);
        break;
    case PW_STREAM_STATE_CONNECTING:
        cam->reg_state = TDC_PW_REG_REGISTERING;
        cam->act_state = TDC_PW_ACTIVITY_IDLE;
        camera_update_timer(cam, false);
        break;
    case PW_STREAM_STATE_PAUSED: {
        uint32_t id = pw_stream_get_node_id(cam->stream);
        if (id != SPA_ID_INVALID) {
            cam->node_id = id;
            cam->reg_state = TDC_PW_REG_REGISTERED;
        }
        cam->act_state = TDC_PW_ACTIVITY_IDLE;
        camera_update_timer(cam, false);
        apply_preference(cam);
        break;
    }
    case PW_STREAM_STATE_STREAMING: {
        uint32_t id = pw_stream_get_node_id(cam->stream);
        if (id != SPA_ID_INVALID) {
            cam->node_id = id;
            cam->reg_state = TDC_PW_REG_REGISTERED;
        }
        cam->act_state = TDC_PW_ACTIVITY_STREAMING;
        camera_update_timer(cam, true);
        break;
    }
    }

    camera_emit_state(cam, err);
}

static bool map_spa_video_format(uint32_t spa_fmt,
                                 TdcSlateFormat *out_slate,
                                 TdcDiagVideoFormat *out_diag,
                                 uint32_t width,
                                 uint32_t *out_stride)
{
    switch (spa_fmt) {
    case SPA_VIDEO_FORMAT_NV12:
        *out_slate = TDC_SLATE_FMT_NV12;
        *out_diag = TDC_DIAG_VIDEO_NV12;
        *out_stride = width;
        return true;
    case SPA_VIDEO_FORMAT_I420:
        *out_slate = TDC_SLATE_FMT_I420;
        *out_diag = TDC_DIAG_VIDEO_I420;
        *out_stride = width;
        return true;
    case SPA_VIDEO_FORMAT_BGRA:
    case SPA_VIDEO_FORMAT_BGRx:
        *out_slate = TDC_SLATE_FMT_BGRA;
        *out_diag = TDC_DIAG_VIDEO_BGRA;
        *out_stride = width * 4u;
        return true;
    default:
        return false;
    }
}

static void on_camera_param_changed(void *userdata, uint32_t id, const struct spa_pod *param)
{
    TdcPwCamera *cam = (TdcPwCamera *)userdata;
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

    uint32_t w = (info.size.width >= 2u) ? (info.size.width & ~1u) : TDC_PW_CAMERA_DEFAULT_W;
    uint32_t h = (info.size.height >= 2u) ? (info.size.height & ~1u) : TDC_PW_CAMERA_DEFAULT_H;

    TdcSlateFormat sfmt;
    TdcDiagVideoFormat dfmt;
    uint32_t stride = 0u;
    if (!map_spa_video_format(info.format, &sfmt, &dfmt, w, &stride)) {
        return;
    }

    size_t frame_bytes = tdc_slate_buffer_size(w, h, sfmt);
    if (frame_bytes == 0u) {
        return;
    }

    /* Pre-render both neutral slates here on the control loop thread (never in RT process). */
    uint8_t *stopped = (uint8_t *)malloc(frame_bytes);
    uint8_t *reconfig = (uint8_t *)malloc(frame_bytes);
    if (stopped == NULL || reconfig == NULL) {
        free(stopped);
        free(reconfig);
        return;
    }
    if (!tdc_slate_render(TDC_SLATE_STOPPED, w, h, sfmt, stopped, frame_bytes)
        || !tdc_slate_render(TDC_SLATE_RECONFIGURING, w, h, sfmt, reconfig, frame_bytes)) {
        free(stopped);
        free(reconfig);
        return;
    }

    free(cam->slate_stopped);
    free(cam->slate_reconfig);
    cam->slate_stopped = stopped;
    cam->slate_reconfig = reconfig;
    cam->slate_bytes = frame_bytes;

    cam->spa_format = info.format;
    cam->slate_fmt = sfmt;
    cam->diag_fmt = dfmt;
    cam->width = w;
    cam->height = h;
    cam->stride = stride;
    cam->frame_bytes = frame_bytes;
    cam->fps_num = (info.framerate.num > 0u) ? info.framerate.num : TDC_PW_CAMERA_DEFAULT_FPS;
    cam->fps_den = (info.framerate.denom > 0u) ? info.framerate.denom : 1u;
    cam->has_format = true;
    cam->negotiated_format_gen++;
    camera_publish_neg_format(cam, true);

    uint8_t buffer[1024];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
    const struct spa_pod *params[3];
    struct spa_latency_info lat;
    memset(&lat, 0, sizeof(lat));
    lat.direction = SPA_DIRECTION_OUTPUT;
    lat.min_ns = 0;
    lat.max_ns = (int64_t)camera_frame_period_ns(cam);

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
    /* Default 2 buffers (range 2..4) prevents 4-8 frame downstream queue lag. */
    params[0] = (const struct spa_pod *)spa_pod_builder_add_object(
        &b,
        SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
        SPA_PARAM_BUFFERS_buffers,  SPA_POD_CHOICE_RANGE_Int(2, 2, 4),
        SPA_PARAM_BUFFERS_blocks,   SPA_POD_Int(1),
        SPA_PARAM_BUFFERS_size,     SPA_POD_Int((int32_t)frame_bytes),
        SPA_PARAM_BUFFERS_stride,   SPA_POD_Int((int32_t)stride),
        SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int(1 << SPA_DATA_MemFd));

    params[1] = (const struct spa_pod *)spa_pod_builder_add_object(
        &b,
        SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
        SPA_PARAM_META_type, SPA_POD_Id(SPA_META_Header),
        SPA_PARAM_META_size, SPA_POD_Int((int32_t)sizeof(struct spa_meta_header)));

    params[2] = spa_latency_build(&b, SPA_PARAM_Latency, &lat);
#pragma GCC diagnostic pop

    pw_stream_update_params(cam->stream, params, 3u);
    if (cam->act_state == TDC_PW_ACTIVITY_STREAMING) {
        camera_update_timer(cam, true);
    }
    camera_emit_state(cam, TDC_OK);
}

/* Video stream process callback: zero malloc, zero Cairo, zero mutex locks. */
static void on_camera_process(void *userdata)
{
    TdcPwCamera *cam = (TdcPwCamera *)userdata;
    struct pw_buffer *b = pw_stream_dequeue_buffer(cam->stream);
    if (b == NULL) {
        return;
    }

    struct spa_buffer *buf = b->buffer;
    if (buf == NULL || buf->n_datas == 0u || buf->datas[0].data == NULL || !cam->has_format) {
        pw_stream_queue_buffer(cam->stream, b);
        return;
    }

    uint8_t *dst = (uint8_t *)buf->datas[0].data;
    size_t maxsize = buf->datas[0].maxsize;
    if (maxsize < cam->frame_bytes) {
        pw_stream_queue_buffer(cam->stream, b);
        return;
    }

    uint32_t content_state = atomic_load_explicit(&cam->gate_content_state, memory_order_acquire);
    TdcGeneration req_session = atomic_load_explicit(&cam->gate_session_gen, memory_order_acquire);
    TdcGeneration req_epoch = atomic_load_explicit(&cam->gate_video_epoch, memory_order_acquire);

    bool wrote_live = false;
    uint64_t frame_pts_ns = 0u;
    if (content_state == (uint32_t)TDC_VIDEO_CONTENT_LIVE_FRAME) {
        uint32_t idx = atomic_load_explicit(&cam->published_slot, memory_order_acquire);
        if (idx < TDC_PW_VIDEO_SLOTS) {
            atomic_store(&cam->rt_reading_slot, idx);
            /* Re-read published_slot after claiming rt_reading_slot to close ABA window. */
            uint32_t confirm_idx = atomic_load(&cam->published_slot);
            if (confirm_idx == idx) {
                const TdcPwVideoSlot *slot = &cam->slots[idx];
                if (slot->pixels != NULL
                    && slot->size == cam->frame_bytes
                    && slot->width == cam->width
                    && slot->height == cam->height
                    && slot->fmt == cam->slate_fmt
                    && slot->session_gen == req_session
                    && slot->video_epoch == req_epoch) {
                    memcpy(dst, slot->pixels, cam->frame_bytes);
                    frame_pts_ns = slot->pts_ns;
                    wrote_live = true;
                }
            }
            atomic_store_explicit(&cam->rt_reading_slot, UINT32_MAX, memory_order_release);
        }
    }

    if (!wrote_live) {
        const uint8_t *slate = (content_state == (uint32_t)TDC_VIDEO_CONTENT_RECONFIGURING_SLATE)
                                   ? cam->slate_reconfig
                                   : cam->slate_stopped;
        if (slate != NULL && cam->slate_bytes == cam->frame_bytes) {
            memcpy(dst, slate, cam->frame_bytes);
        } else {
            memset(dst, 0, cam->frame_bytes);
        }
        atomic_fetch_add_explicit(&cam->slates_published, 1u, memory_order_relaxed);
    } else {
        atomic_fetch_add_explicit(&cam->live_published, 1u, memory_order_relaxed);
    }

    if (frame_pts_ns == 0u) {
        frame_pts_ns = tdc_clock_monotonic_ns();
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
    struct spa_meta_header *hdr =
        (struct spa_meta_header *)spa_buffer_find_meta_data(buf, SPA_META_Header, sizeof(*hdr));
#pragma GCC diagnostic pop
    if (hdr != NULL) {
        hdr->flags = 0u;
        hdr->offset = 0u;
        hdr->pts = (int64_t)frame_pts_ns;
        hdr->dts_offset = 0;
        hdr->seq = ++cam->meta_seq;
    }

    buf->datas[0].chunk->offset = 0u;
    buf->datas[0].chunk->stride = (int32_t)cam->stride;
    buf->datas[0].chunk->size = (uint32_t)cam->frame_bytes;
    buf->datas[0].chunk->flags = SPA_CHUNK_FLAG_NONE;
    atomic_fetch_add_explicit(&cam->frames_published, 1u, memory_order_relaxed);

    pw_stream_queue_buffer(cam->stream, b);
}

static const struct pw_stream_events g_camera_events = {
    PW_VERSION_STREAM_EVENTS,
    .state_changed = on_camera_state_changed,
    .param_changed = on_camera_param_changed,
    .process = on_camera_process,
};

static const struct spa_pod *add_discrete_enum_format(struct spa_pod_builder *b,
                                                      uint32_t width,
                                                      uint32_t height,
                                                      uint32_t def_fps)
{
    struct spa_rectangle sz = SPA_RECTANGLE(width, height);
    struct spa_fraction f_def = SPA_FRACTION(def_fps, 1);
    static const uint32_t std_fps[] = { 30u, 60u, 24u, 15u };
    struct spa_fraction fps_vals[6];
    uint32_t n_fps = 0u;
    fps_vals[n_fps++] = f_def; /* default */
    fps_vals[n_fps++] = f_def; /* first enum choice */
    for (size_t i = 0u; i < sizeof(std_fps) / sizeof(std_fps[0]); ++i) {
        if (std_fps[i] != def_fps && n_fps < 6u) {
            fps_vals[n_fps++] = SPA_FRACTION(std_fps[i], 1);
        }
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
    struct spa_pod_frame obj_f;
    struct spa_pod_frame ch_f;
    spa_pod_builder_push_object(b, &obj_f, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat);
    spa_pod_builder_add(b,
        SPA_FORMAT_mediaType,      SPA_POD_Id(SPA_MEDIA_TYPE_video),
        SPA_FORMAT_mediaSubtype,   SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
        SPA_FORMAT_VIDEO_format,   SPA_POD_CHOICE_ENUM_Id(5,
                                                          SPA_VIDEO_FORMAT_NV12,
                                                          SPA_VIDEO_FORMAT_NV12,
                                                          SPA_VIDEO_FORMAT_I420,
                                                          SPA_VIDEO_FORMAT_BGRA,
                                                          SPA_VIDEO_FORMAT_BGRx),
        SPA_FORMAT_VIDEO_size,     SPA_POD_Rectangle(&sz),
        0);
    spa_pod_builder_prop(b, SPA_FORMAT_VIDEO_framerate, 0);
    spa_pod_builder_push_choice(b, &ch_f, SPA_CHOICE_Enum, 0);
    for (uint32_t i = 0u; i < n_fps; ++i) {
        spa_pod_builder_fraction(b, fps_vals[i].num, fps_vals[i].denom);
    }
    spa_pod_builder_pop(b, &ch_f);
    spa_pod_builder_add(b,
        SPA_FORMAT_VIDEO_colorMatrix,      SPA_POD_Id(SPA_VIDEO_COLOR_MATRIX_BT709),
        SPA_FORMAT_VIDEO_transferFunction, SPA_POD_Id(SPA_VIDEO_TRANSFER_BT709),
        SPA_FORMAT_VIDEO_colorPrimaries,   SPA_POD_Id(SPA_VIDEO_COLOR_PRIMARIES_BT709),
        0);
    return (const struct spa_pod *)spa_pod_builder_pop(b, &obj_f);
#pragma GCC diagnostic pop
}

static uint32_t build_camera_enum_formats(struct spa_pod_builder *b,
                                          TdcPreferredOutputFormat pref,
                                          const struct spa_pod **out_params,
                                          uint32_t max_params)
{
    uint32_t def_w = (pref.width >= 320u && pref.width <= 3840u)
                         ? (pref.width & ~1u)
                         : TDC_PW_CAMERA_DEFAULT_W;
    uint32_t def_h = (pref.height >= 240u && pref.height <= 2160u)
                         ? (pref.height & ~1u)
                         : TDC_PW_CAMERA_DEFAULT_H;
    uint32_t def_f = (pref.fps >= 1u && pref.fps <= 60u)
                         ? pref.fps
                         : TDC_PW_CAMERA_DEFAULT_FPS;

    uint32_t n = 0u;
    /* Preferred resolution first so PipeWire/WebRTC/GStreamer default to it. */
    if (n < max_params) {
        out_params[n++] = add_discrete_enum_format(b, def_w, def_h, def_f);
    }

    /* Standard discrete webcam resolutions (required by WebRTC PipeWireNode::ParseFormat). */
    static const struct { uint32_t w; uint32_t h; } std_sizes[] = {
        { 1920u, 1080u },
        { 1280u, 720u  },
        { 960u,  540u  },
        { 640u,  480u  },
        { 640u,  360u  },
    };
    for (size_t i = 0u; i < sizeof(std_sizes) / sizeof(std_sizes[0]) && n + 1u < max_params; ++i) {
        if (std_sizes[i].w == def_w && std_sizes[i].h == def_h) {
            continue;
        }
        out_params[n++] = add_discrete_enum_format(b, std_sizes[i].w, std_sizes[i].h, def_f);
    }

    /* Range fallback pod last for arbitrary custom-resolution PipeWire consumers. */
    if (n < max_params) {
        struct spa_rectangle def_size = SPA_RECTANGLE(def_w, def_h);
        struct spa_rectangle min_size = SPA_RECTANGLE(320, 240);
        struct spa_rectangle max_size = SPA_RECTANGLE(3840, 2160);
        struct spa_fraction def_fps = SPA_FRACTION(def_f, 1);
        struct spa_fraction min_fps = SPA_FRACTION(1, 1);
        struct spa_fraction max_fps = SPA_FRACTION(60, 1);

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
        out_params[n++] = (const struct spa_pod *)spa_pod_builder_add_object(
            b,
            SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
            SPA_FORMAT_mediaType,      SPA_POD_Id(SPA_MEDIA_TYPE_video),
            SPA_FORMAT_mediaSubtype,   SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
            SPA_FORMAT_VIDEO_format,   SPA_POD_CHOICE_ENUM_Id(5,
                                                              SPA_VIDEO_FORMAT_NV12,
                                                              SPA_VIDEO_FORMAT_NV12,
                                                              SPA_VIDEO_FORMAT_I420,
                                                              SPA_VIDEO_FORMAT_BGRA,
                                                              SPA_VIDEO_FORMAT_BGRx),
            SPA_FORMAT_VIDEO_size,     SPA_POD_CHOICE_RANGE_Rectangle(&def_size, &min_size, &max_size),
            SPA_FORMAT_VIDEO_framerate, SPA_POD_CHOICE_RANGE_Fraction(&def_fps, &min_fps, &max_fps),
            SPA_FORMAT_VIDEO_colorMatrix,      SPA_POD_Id(SPA_VIDEO_COLOR_MATRIX_BT709),
            SPA_FORMAT_VIDEO_transferFunction, SPA_POD_Id(SPA_VIDEO_TRANSFER_BT709),
            SPA_FORMAT_VIDEO_colorPrimaries,   SPA_POD_Id(SPA_VIDEO_COLOR_PRIMARIES_BT709));
#pragma GCC diagnostic pop
    }
    return n;
}

/* The camera node is registered before settings load. Reorder the offers
 * for the next negotiation without tearing down a running consumer. */
static void apply_preference(TdcPwCamera *cam)
{
    if (!cam->preference_pending || !cam->stream || cam->reg_state != TDC_PW_REG_REGISTERED
        || cam->act_state != TDC_PW_ACTIVITY_IDLE)
        return;
    uint8_t buffer[4096];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
    const struct spa_pod *params[8];
    uint32_t n = build_camera_enum_formats(&b, cam->mgr->cfg.preferred_video, params, 8u);
    cam->preference_pending = false;
    if (pw_stream_update_params(cam->stream, params, n) < 0)
        cam->preference_pending = true;
}

void tdc_outputs_prefer_camera_format(TdcOutputManager *mgr, TdcPreferredOutputFormat pref)
{
    if (!mgr || !mgr->loop)
        return;
    pw_thread_loop_lock(mgr->loop);
    TdcPreferredOutputFormat old = mgr->cfg.preferred_video;
    if (old.width != pref.width || old.height != pref.height || old.fps != pref.fps) {
        mgr->cfg.preferred_video = pref;
        mgr->camera.preference_pending = true;
    }
    apply_preference(&mgr->camera);
    pw_thread_loop_unlock(mgr->loop);
}

bool tdc_pw_camera_init(struct TdcOutputManager *mgr)
{
    TdcPwCamera *cam = &mgr->camera;
    memset(cam, 0, sizeof(*cam));
    cam->mgr = mgr;
    cam->node_id = TDC_NODE_ID_INVALID;
    atomic_init(&cam->streaming, false);
    atomic_init(&cam->neg_seq, 0u);
    atomic_init(&cam->neg_has_format, 0u);
    atomic_init(&cam->neg_width, TDC_PW_CAMERA_DEFAULT_W);
    atomic_init(&cam->neg_height, TDC_PW_CAMERA_DEFAULT_H);
    atomic_init(&cam->neg_slate_fmt, (uint32_t)TDC_SLATE_FMT_NV12);
    atomic_init(&cam->neg_fps_num, TDC_PW_CAMERA_DEFAULT_FPS);
    atomic_init(&cam->neg_fps_den, 1u);
    atomic_init(&cam->published_slot, UINT32_MAX);
    atomic_init(&cam->rt_reading_slot, UINT32_MAX);
    atomic_init(&cam->gate_session_gen, 0u);
    atomic_init(&cam->gate_video_epoch, 0u);
    atomic_init(&cam->gate_content_state, (uint32_t)TDC_VIDEO_CONTENT_STOPPED_SLATE);
    atomic_init(&cam->frames_published, 0u);
    atomic_init(&cam->slates_published, 0u);
    atomic_init(&cam->live_published, 0u);

    /* Never set undocumented media.category=Source (reconciled ARCHITECTURE.md §4.1). */
    struct pw_properties *props = pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Video",
        PW_KEY_MEDIA_CLASS, "Video/Source",
        PW_KEY_MEDIA_ROLE, "Camera",
        PW_KEY_NODE_NAME, TDC_PW_CAMERA_NODE_NAME,
        PW_KEY_NODE_DESCRIPTION, TDC_PW_CAMERA_DESC,
        PW_KEY_NODE_NICK, TDC_PW_CAMERA_DESC,
        PW_KEY_NODE_PAUSE_ON_IDLE, "false",
        PW_KEY_OBJECT_PATH, "tuxdroid:camera",
        PW_KEY_PRIORITY_SESSION, "900",
        "node.virtual", "true",
        NULL);
    if (props == NULL) {
        return false;
    }

    cam->stream = pw_stream_new(mgr->core, TDC_PW_CAMERA_DESC, props);
    if (cam->stream == NULL) {
        return false;
    }

    struct pw_loop *l = pw_thread_loop_get_loop(mgr->loop);
    cam->timer = pw_loop_add_timer(l, on_camera_timer, cam);
    if (cam->timer == NULL) {
        pw_stream_destroy(cam->stream);
        cam->stream = NULL;
        return false;
    }
    cam->frame_event = pw_loop_add_event(l, on_camera_frame_event, cam);
    if (cam->frame_event == NULL) {
        pw_loop_destroy_source(l, cam->timer);
        cam->timer = NULL;
        pw_stream_destroy(cam->stream);
        cam->stream = NULL;
        return false;
    }

    pw_stream_add_listener(cam->stream, &cam->stream_listener, &g_camera_events, cam);

    uint8_t buffer[4096];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
    const struct spa_pod *params[8];
    uint32_t n_params = build_camera_enum_formats(&b, mgr->cfg.preferred_video, params, 8u);

    int res = pw_stream_connect(
        cam->stream,
        PW_DIRECTION_OUTPUT,
        PW_ID_ANY,
        (enum pw_stream_flags)(PW_STREAM_FLAG_DRIVER | PW_STREAM_FLAG_MAP_BUFFERS),
        params,
        n_params);
    if (res < 0) {
        pw_loop_destroy_source(l, cam->frame_event);
        cam->frame_event = NULL;
        pw_loop_destroy_source(l, cam->timer);
        cam->timer = NULL;
        pw_stream_destroy(cam->stream);
        cam->stream = NULL;
        return false;
    }
    return true;
}

void tdc_pw_camera_destroy(struct TdcOutputManager *mgr)
{
    TdcPwCamera *cam = &mgr->camera;
    atomic_store_explicit(&cam->streaming, false, memory_order_release);
    camera_publish_neg_format(cam, false);
    if (cam->frame_event != NULL && mgr->loop != NULL) {
        pw_loop_destroy_source(pw_thread_loop_get_loop(mgr->loop), cam->frame_event);
        cam->frame_event = NULL;
    }
    if (cam->timer != NULL && mgr->loop != NULL) {
        camera_update_timer(cam, false);
        pw_loop_destroy_source(pw_thread_loop_get_loop(mgr->loop), cam->timer);
        cam->timer = NULL;
    }
    if (cam->stream != NULL) {
        spa_hook_remove(&cam->stream_listener);
        pw_stream_destroy(cam->stream);
        cam->stream = NULL;
    }
    free(cam->slate_stopped);
    cam->slate_stopped = NULL;
    free(cam->slate_reconfig);
    cam->slate_reconfig = NULL;
    for (uint32_t i = 0u; i < TDC_PW_VIDEO_SLOTS; ++i) {
        free(cam->slots[i].pixels);
        cam->slots[i].pixels = NULL;
        cam->slots[i].capacity = 0u;
    }
}
