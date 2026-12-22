#ifndef TDC_PW_RECEIVER_H
#define TDC_PW_RECEIVER_H

#include "tdc/types.h"
#include "tdc/diagnostics.h"

#include <stdbool.h>
#include <stdint.h>

/*
 * Independent PipeWire local receiver test client (owned by Agent A).
 *
 * Connects its own separate pw_context/pw_core as PW_DIRECTION_INPUT targeting
 * tuxdroid.camera or tuxdroid.microphone so PipeWire graph routing, format
 * negotiation, slate rendering, live frames, and instant mute silence are
 * verified end-to-end across the real daemon.
 */

typedef struct TdcPwReceiver TdcPwReceiver;

typedef struct TdcPwVideoRxStats {
    bool               has_format;
    TdcDiagVideoFormat format;
    uint32_t           width;
    uint32_t           height;
    uint32_t           fps_num;
    uint32_t           fps_den;
    uint64_t           frames_received;
    double             last_luma_mean;
    double             last_luma_stddev;
    uint64_t           last_frame_hash;
} TdcPwVideoRxStats;

typedef struct TdcPwAudioRxStats {
    bool     has_format;
    uint32_t sample_rate;
    uint32_t channels;
    uint64_t buffers_received;
    uint64_t samples_received;
    uint64_t silent_buffers;
    uint64_t nonzero_buffers;
    int16_t  last_buffer_max_abs;
    double   last_buffer_rms;
} TdcPwAudioRxStats;

/* Target may be a numeric node ID string (e.g. "42") or node.name (e.g. "tuxdroid.camera"). */
TdcPwReceiver *tdc_pw_receiver_start_video(const char *target_object);
TdcPwReceiver *tdc_pw_receiver_start_audio(const char *target_object);
typedef void (*TdcPcmSink)(void *,const int16_t *,uint32_t,uint64_t);
TdcPwReceiver *tdc_rx_open(bool video, const char *serial, TdcPcmSink sink, void *target);
int tdc_rx_read(TdcPwReceiver *rx, int64_t *header, uint8_t *dst, size_t capacity);
uint32_t tdc_rx_node(TdcPwReceiver *rx);
void tdc_rx_arm(TdcPwReceiver *rx, bool enable);
void           tdc_pw_receiver_stop(TdcPwReceiver *rx);

bool tdc_pw_receiver_video_stats(TdcPwReceiver *rx, TdcPwVideoRxStats *out_stats);
bool tdc_pw_receiver_audio_stats(TdcPwReceiver *rx, TdcPwAudioRxStats *out_stats);

#endif /* TDC_PW_RECEIVER_H */
