#ifndef TDC_AUDIO_PIPE_H
#define TDC_AUDIO_PIPE_H

#include "tdc/protocol.h"
#include "audio_ring.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * FFmpeg audio decoder & resampler feeding TdcAudioRing (owned by Agent A).
 *
 * Key invariant (reconciled ARCHITECTURE.md §5.3 / Astra #13):
 *   Always initializes SwrContext explicitly — even when input is already
 *   48 kHz stereo S16_LE — so swr_set_compensation() works seamlessly for
 *   A/V drift compensation without NULL-dereferencing an uninitialized swr.
 */

typedef struct TdcAudioPipe TdcAudioPipe;

typedef enum TdcAudioInputCodec {
    TDC_AUDIO_IN_PCM_S16LE = 0,
    TDC_AUDIO_IN_OPUS      = 1,
    TDC_AUDIO_IN_AAC       = 2
} TdcAudioInputCodec;

typedef struct TdcAudioPipeConfig {
    TdcAudioInputCodec codec;     /* PCM_S16LE (export v4 default), OPUS, or AAC */
    uint32_t     in_sample_rate;  /* Default 48000 if 0 */
    uint32_t     in_channels;     /* Default 2 if 0 */
    const uint8_t *extradata;     /* Optional codec config (e.g. AAC AudioSpecificConfig / OpusHead) */
    size_t       extradata_size;
} TdcAudioPipeConfig;

TdcAudioPipe *tdc_audio_pipe_create(const TdcAudioPipeConfig *cfg);
void          tdc_audio_pipe_destroy(TdcAudioPipe *pipe);

/* Applies bounded drift compensation in ppm ([-500, +500]) via swr_set_compensation(). */
bool tdc_audio_pipe_set_compensation_ppm(TdcAudioPipe *pipe, double ppm);

/* Decodes/resamples one compressed or raw PCM packet and pushes 48 kHz stereo S16_LE
 * directly into ring. Returns number of output int16 samples pushed (or -1 on fatal error). */
int tdc_audio_pipe_ingest(TdcAudioPipe *pipe,
                          const uint8_t *packet,
                          size_t packet_size,
                          int64_t pts_us,
                          uint64_t now_ns,
                          TdcAudioRing *ring);

/* Estimated resampler buffering delay in microseconds. */
uint64_t tdc_audio_pipe_delay_us(const TdcAudioPipe *pipe);

#endif /* TDC_AUDIO_PIPE_H */
