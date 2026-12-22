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
#define TDC_AUDIO_FREEZE_NS    UINT64_C(10000000) /* Reads this late are not jitter */
#define TDC_AUDIO_FADE_SAMPLES 480u   /* 5 ms at 48 kHz stereo */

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

    /* Fewest samples that a consumer read since the producer last looked would
     * have left over just before a block arrives. INT32_MAX without a read. */
    _Atomic int32_t     spare;
    _Atomic uint32_t    last_block;

    /* How long the consumer stopped reading since the producer last looked, in
     * samples. The other two fields are the consumer's own. */
    _Atomic uint32_t    frozen;
    uint64_t            last_read_ns;
    uint32_t            last_read;

    /* Samples the next read should leave out. Only the consumer may drop them. */
    _Atomic uint32_t    skip;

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

/* Consumer: call before each read that an application will hear. The phone and
 * the reader have separate clocks, so a read that now falls right after a block
 * arrives will one day fall right before it, with a whole block less to take.
 * This records what would be left over then, and any time the reader froze. */
void tdc_audio_ring_note_read(TdcAudioRing *r, uint32_t sample_count, uint64_t now_ns);

/* Producer: returns and resets the fewest samples left over. Negative if a read
 * would have run dry. */
int32_t tdc_audio_ring_take_spare(TdcAudioRing *r);

/* Producer: returns and resets how long the consumer froze, in samples. Audio
 * that piled up meanwhile is only late. It does not protect against anything. */
uint32_t tdc_audio_ring_take_frozen(TdcAudioRing *r);

/* Producer: asks the next read to leave out this many interleaved stereo samples,
 * fading across the gap. Ignored if that read finds too little queued. */
void tdc_audio_ring_skip(TdcAudioRing *r, uint32_t sample_count);

/* Current buffered sample count (approximate, wait-free). */
uint32_t tdc_audio_ring_level(const TdcAudioRing *r);

/* Reads pre-mute linear peak (0.0f..1.0f) and whether valid PCM has arrived. */
float tdc_audio_ring_peak(const TdcAudioRing *r, bool *out_has_pcm);

#endif /* TDC_AUDIO_RING_H */
