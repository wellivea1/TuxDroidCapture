#define _GNU_SOURCE

#include "pw_internal.h"
#include "platform_internal.h"

#include <string.h>

static void mic_emit_state(TdcPwMic *mic, TdcError err)
{
    TdcPwNodeReport rep;
    memset(&rep, 0, sizeof(rep));
    rep.output = TDC_OUTPUT_MICROPHONE;
    rep.registration = mic->reg_state;
    rep.activity = mic->act_state;
    rep.node_id = mic->node_id;
    rep.negotiated_format_gen = mic->negotiated_format_gen;
    rep.has_negotiated_format = mic->has_format;
    if (mic->has_format) {
        rep.format.mic.format = TDC_DIAG_AUDIO_S16_LE;
        rep.format.mic.sample_rate = mic->sample_rate;
        rep.format.mic.channels = mic->channels;
        rep.format.mic.quantum_frames = mic->quantum_frames;
    }
    rep.error = err;
    tdc_pw_emit_node_event(mic->mgr, &rep);
}

static void on_mic_state_changed(void *userdata,
                                 enum pw_stream_state old_state,
                                 enum pw_stream_state state,
                                 const char *error)
{
    (void)old_state;
    TdcPwMic *mic = (TdcPwMic *)userdata;
    TdcError err = TDC_OK;

    switch (state) {
    case PW_STREAM_STATE_ERROR:
        mic->reg_state = TDC_PW_REG_FAILED;
        mic->act_state = TDC_PW_ACTIVITY_IDLE;
        mic->node_id = TDC_NODE_ID_INVALID;
        mic->has_format = false;
        err = (error != NULL) ? TDC_ERR_PIPEWIRE : TDC_ERR_PIPEWIRE;
        break;
    case PW_STREAM_STATE_UNCONNECTED:
        mic->reg_state = TDC_PW_REG_UNAVAILABLE;
        mic->act_state = TDC_PW_ACTIVITY_IDLE;
        mic->node_id = TDC_NODE_ID_INVALID;
        mic->has_format = false;
        break;
    case PW_STREAM_STATE_CONNECTING:
        mic->reg_state = TDC_PW_REG_REGISTERING;
        mic->act_state = TDC_PW_ACTIVITY_IDLE;
        break;
    case PW_STREAM_STATE_PAUSED: {
        uint32_t id = pw_stream_get_node_id(mic->stream);
        if (id != SPA_ID_INVALID) {
            mic->node_id = id;
            mic->reg_state = TDC_PW_REG_REGISTERED;
        }
        mic->act_state = TDC_PW_ACTIVITY_IDLE;
        break;
    }
    case PW_STREAM_STATE_STREAMING: {
        atomic_store(&mic->mix.restart,true);
        uint32_t id = pw_stream_get_node_id(mic->stream);
        if (id != SPA_ID_INVALID) {
            mic->node_id = id;
            mic->reg_state = TDC_PW_REG_REGISTERED;
        }
        mic->act_state = TDC_PW_ACTIVITY_STREAMING;
        break;
    }
    }

    mic_emit_state(mic, err);
}

static void on_mic_param_changed(void *userdata, uint32_t id, const struct spa_pod *param)
{
    TdcPwMic *mic = (TdcPwMic *)userdata;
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

    mic->sample_rate = (info.rate > 0u) ? info.rate : TDC_PW_MIC_RATE;
    mic->channels = (info.channels > 0u) ? info.channels : TDC_PW_MIC_CHANNELS;
    if (mic->quantum_frames == 0u) {
        mic->quantum_frames = 480u; /* 10 ms @ 48 kHz */
    }
    mic->has_format = true;
    mic->negotiated_format_gen++;

    uint8_t buffer[1024];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
    const uint32_t frame_stride = mic->channels * (uint32_t)sizeof(int16_t);
    const uint32_t default_bytes = 1024u * frame_stride;
    const uint32_t max_bytes = 4096u * frame_stride;

    const struct spa_pod *params[2];
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
    params[1] = (const struct spa_pod *)spa_pod_builder_add_object(&b,
        SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta, SPA_PARAM_META_type, SPA_POD_Id(SPA_META_Header),
        SPA_PARAM_META_size, SPA_POD_Int((int32_t)sizeof(struct spa_meta_header)));
    params[0] = (const struct spa_pod *)spa_pod_builder_add_object(
        &b,
        SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
        SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(4, 2, 8),
        SPA_PARAM_BUFFERS_blocks,  SPA_POD_Int(1),
        SPA_PARAM_BUFFERS_size,    SPA_POD_CHOICE_RANGE_Int((int32_t)default_bytes,
                                                            (int32_t)(64u * frame_stride),
                                                            (int32_t)max_bytes),
        SPA_PARAM_BUFFERS_stride,  SPA_POD_Int((int32_t)frame_stride),
        SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int(1 << SPA_DATA_MemFd));
#pragma GCC diagnostic pop

    pw_stream_update_params(mic->stream, params, 2u);
    mic_emit_state(mic, TDC_OK);
}

/* PipeWire RT audio process callback: strictly lock-free, zero allocations, zero I/O. */
static void on_mic_process(void *userdata)
{
    TdcPwMic *mic = (TdcPwMic *)userdata;
    struct pw_buffer *b = pw_stream_dequeue_buffer(mic->stream);
    if (b == NULL) {
        return;
    }

    struct spa_buffer *buf = b->buffer;
    if (buf == NULL || buf->n_datas == 0u || buf->datas[0].data == NULL) {
        pw_stream_queue_buffer(mic->stream, b);
        return;
    }

    uint32_t channels = (mic->channels > 0u) ? mic->channels : TDC_PW_MIC_CHANNELS;
    uint32_t stride = channels * (uint32_t)sizeof(int16_t);
    uint32_t max_frames = buf->datas[0].maxsize / stride;
    uint32_t req_frames = (b->requested > 0u) ? (uint32_t)b->requested : 480u;
    if (req_frames > max_frames) {
        req_frames = max_frames;
    }
    if (req_frames == 0u) {
        pw_stream_queue_buffer(mic->stream, b);
        return;
    }

    mic->quantum_frames = req_frames;

    int16_t *dst = (int16_t *)buf->datas[0].data;
    uint64_t now_ns = tdc_clock_monotonic_ns();
    bool live = tdc_mix_process(mic->mgr, dst, req_frames * channels, now_ns);
    struct spa_meta_header *meta = spa_buffer_find_meta_data(buf, SPA_META_Header, sizeof(*meta));
    if (meta != NULL) {
        *meta=(struct spa_meta_header){.pts=(int64_t)now_ns,.seq=mic->mix.first_sample};
    }
    mic->mix.first_sample+=req_frames;

    buf->datas[0].chunk->offset = 0u;
    buf->datas[0].chunk->stride = (int32_t)stride;
    buf->datas[0].chunk->size = req_frames * stride;
    b->size = req_frames;

    atomic_fetch_add_explicit(&mic->buffers_published, 1u, memory_order_relaxed);
    if (live) {
        atomic_fetch_add_explicit(&mic->live_buffers, 1u, memory_order_relaxed);
    } else {
        atomic_fetch_add_explicit(&mic->silence_buffers, 1u, memory_order_relaxed);
    }

    pw_stream_queue_buffer(mic->stream, b);
}

static const struct pw_stream_events g_mic_events = {
    PW_VERSION_STREAM_EVENTS,
    .state_changed = on_mic_state_changed,
    .param_changed = on_mic_param_changed,
    .process = on_mic_process,
};

bool tdc_pw_mic_init(struct TdcOutputManager *mgr)
{
    TdcPwMic *mic = &mgr->mic;
    memset(mic, 0, sizeof(*mic));
    mic->mgr = mgr;
    mic->node_id = TDC_NODE_ID_INVALID;
    mic->sample_rate = TDC_PW_MIC_RATE;
    mic->channels = TDC_PW_MIC_CHANNELS;
    mic->quantum_frames = 480u;
    tdc_audio_ring_init(&mic->ring);
    tdc_mix_init(&mic->mix);

    const char *media_class = mgr->cfg.use_audio_source_virtual_class
                                  ? "Audio/Source/Virtual"
                                  : "Audio/Source";

    struct pw_properties *props = pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Audio",
        PW_KEY_MEDIA_CLASS, media_class,
        PW_KEY_MEDIA_ROLE, "Communication",
        PW_KEY_NODE_NAME, TDC_PW_MIC_NODE_NAME,
        PW_KEY_NODE_DESCRIPTION, TDC_PW_MIC_DESC,
        PW_KEY_NODE_NICK, TDC_PW_MIC_DESC,
        PW_KEY_AUDIO_RATE, "48000",
        PW_KEY_AUDIO_CHANNELS, "2",
        "node.virtual", "true",
        NULL);
    if (props == NULL) {
        return false;
    }

    mic->stream = pw_stream_new(mgr->core, TDC_PW_MIC_DESC, props);
    if (mic->stream == NULL) {
        return false;
    }

    pw_stream_add_listener(mic->stream, &mic->stream_listener, &g_mic_events, mic);

    uint8_t buffer[1024];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
    struct spa_audio_info_raw raw_info;
    memset(&raw_info, 0, sizeof(raw_info));
    raw_info.format = SPA_AUDIO_FORMAT_S16_LE;
    raw_info.rate = TDC_PW_MIC_RATE;
    raw_info.channels = TDC_PW_MIC_CHANNELS;
    raw_info.position[0] = SPA_AUDIO_CHANNEL_FL;
    raw_info.position[1] = SPA_AUDIO_CHANNEL_FR;

    const struct spa_pod *params[1];
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
    params[0] = spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &raw_info);
#pragma GCC diagnostic pop

    int res = pw_stream_connect(
        mic->stream,
        PW_DIRECTION_OUTPUT,
        PW_ID_ANY,
        (enum pw_stream_flags)(PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS),
        params,
        1u);
    if (res < 0) {
        pw_stream_destroy(mic->stream);
        mic->stream = NULL;
        return false;
    }
    return true;
}

void tdc_pw_mic_destroy(struct TdcOutputManager *mgr)
{
    TdcPwMic *mic = &mgr->mic;
    if (mic->stream != NULL) {
        spa_hook_remove(&mic->stream_listener);
        pw_stream_destroy(mic->stream);
        mic->stream = NULL;
    }
}
