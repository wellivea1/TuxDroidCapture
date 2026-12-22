#ifndef TDC_AUDIO_RING_H
#define TDC_AUDIO_RING_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Lock-free SPSC ring buffer for PipeWire virtual microphone RT callback
 * (owned by Agent A).
 *
 * Producer: audio ingest thread (writes 48 kHz mono/stereo S16_LE PCM + PTS).
 * Consumer: PipeWire RT on_process callback (zero locks, zero allocs).
 *
 * Capacity is a power-of-two number of int16_t samples (~170 ms at 48 kHz mono
 * or ~85 ms stereo = 8192 samples; use 16384 for ~170 ms stereo / ~341 ms mono).
 */

#define TDC_AUDIO_RING_SAMPLES 16384u /* Power of 2 */
#define TDC_AUDIO_RING_MASK    (TDC_AUDIO_RING_SAMPLES - 1u)

typedef struct TdcAudioRing {
    int16_t             samples[TDC_AUDIO_RING_SAMPLES];
    _Atomic uint32_t    read_idx;
    _Atomic uint32_t    write_idx;
    _Atomic uint64_t    last_write_ns;
    _Atomic uint64_t    written_samples;
    _Atomic uint64_t    delivered_samples;
    _Atomic uint64_t    silence_samples;
    _Atomic uint64_t    underrun_samples;
    _Atomic uint64_t    overrun_drops;

    /* Final-boundary RT privacy/validity gate (checked inside on_process). */
    _Atomic bool        session_live;
    _Atomic bool        audio_enabled;
    _Atomic bool        muted;
    _Atomic uint64_t    stale_timeout_ns;

    /* Pre-mute peak meter updated by producer (0.0f..1.0f linear + presence). */
    _Atomic uint32_t    peak_bits; /* IEEE-754 float bits */
    _Atomic bool        has_pcm;

    /* Loudest interleaved stereo sample since the mixer page last looked. */
    _Atomic uint32_t    meter[2];
} TdcAudioRing;

void tdc_audio_ring_init(TdcAudioRing *r);

/* Synchronous Stop / invalidation: immediately gates RT publication to silence. */
void tdc_audio_ring_set_gate(TdcAudioRing *r, bool session_live, bool audio_enabled);
void tdc_audio_ring_set_muted(TdcAudioRing *r, bool muted);

/* Producer (audio ingest thread): updates pre-mute peak and pushes samples.
 * Returns number of samples written. When the ring is full, the start of the
 * incoming block is dropped, because only the consumer may discard queued audio. */
uint32_t tdc_audio_ring_push(TdcAudioRing *r,
                             const int16_t *pcm,
                             uint32_t sample_count,
                             uint64_t now_ns);

/* Producer: meters arriving audio without queueing it, for a source that is
 * connected but gated. tdc_audio_ring_push() does this itself.
 * Returns the loudest magnitude in the block (0..32768). */
uint32_t tdc_audio_ring_meter(TdcAudioRing *r,
                              const int16_t *pcm,
                              uint32_t sample_count);

/* Reads and resets the left and right meters. Independent of any consumer. */
void tdc_audio_ring_take_meter(TdcAudioRing *r, uint32_t out_levels[2]);

/* Consumer (PipeWire RT thread): strictly lock-free/alloc-free.
 * Evaluates (session_live && audio_enabled && !muted && fresh) at the final
 * publication boundary. While muted or gated, discards queued samples so stale
 * speech cannot replay on unmute, and outputs digital silence (0).
 * Returns true if live non-muted audio was published, false if silence was emitted. */
bool tdc_audio_ring_pull_rt(TdcAudioRing *r,
                            int16_t *out_pcm,
                            uint32_t sample_count,
                            uint64_t now_ns);

/* Current buffered sample count (approximate, wait-free). */
uint32_t tdc_audio_ring_level(const TdcAudioRing *r);

/* Reads pre-mute linear peak (0.0f..1.0f) and whether valid PCM has arrived. */
float tdc_audio_ring_peak(const TdcAudioRing *r, bool *out_has_pcm);

#endif /* TDC_AUDIO_RING_H */
