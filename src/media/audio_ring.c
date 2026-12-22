#include "audio_ring.h"

#include <math.h>
#include <string.h>

#define TDC_DEFAULT_STALE_NS (250ull * 1000000ull) /* 250 ms */

static uint32_t float_to_bits(float f) {
    uint32_t bits = 0u;
    memcpy(&bits, &f, sizeof(bits));
    return bits;
}

static float bits_to_float(uint32_t bits) {
    float f = 0.0f;
    memcpy(&f, &bits, sizeof(f));
    return f;
}

void tdc_audio_ring_init(TdcAudioRing *r) {
    if (r == NULL) {
        return;
    }
    memset(r->samples, 0, sizeof(r->samples));
    atomic_init(&r->read_idx, 0u);
    atomic_init(&r->write_idx, 0u);
    atomic_init(&r->last_write_ns, 0u);
    atomic_init(&r->written_samples, 0u);
    atomic_init(&r->delivered_samples, 0u);
    atomic_init(&r->silence_samples, 0u);
    atomic_init(&r->underrun_samples, 0u);
    atomic_init(&r->overrun_drops, 0u);
    atomic_init(&r->session_live, false);
    atomic_init(&r->audio_enabled, false);
    atomic_init(&r->muted, false);
    atomic_init(&r->stale_timeout_ns, TDC_DEFAULT_STALE_NS);
    atomic_init(&r->peak_bits, float_to_bits(0.0f));
    atomic_init(&r->has_pcm, false);
    atomic_init(&r->meter[0], 0u);
    atomic_init(&r->meter[1], 0u);
    atomic_init(&r->spare, INT32_MAX);
    atomic_init(&r->last_block, 0u);
    atomic_init(&r->skip, 0u);
    atomic_init(&r->frozen, 0u);
    r->last_read_ns = 0u;
    r->last_read = 0u;
}

void tdc_audio_ring_set_gate(TdcAudioRing *r, bool session_live, bool audio_enabled) {
    if (r == NULL) {
        return;
    }
    atomic_store_explicit(&r->session_live, session_live, memory_order_release);
    atomic_store_explicit(&r->audio_enabled, audio_enabled, memory_order_release);
    if (!session_live || !audio_enabled) {
        atomic_store_explicit(&r->peak_bits, float_to_bits(0.0f), memory_order_release);
        atomic_store_explicit(&r->has_pcm, false, memory_order_release);
    }
}

void tdc_audio_ring_set_muted(TdcAudioRing *r, bool muted) {
    if (r == NULL) {
        return;
    }
    atomic_store_explicit(&r->muted, muted, memory_order_release);
}

uint32_t tdc_audio_ring_meter(TdcAudioRing *r,
                              const int16_t *pcm,
                              uint32_t sample_count) {
    uint32_t peak[2] = {0u, 0u};

    if (r == NULL || pcm == NULL) {
        return 0u;
    }
    for (uint32_t i = 0u; i < sample_count; i++) {
        int32_t v = pcm[i];
        uint32_t mag = (uint32_t)((v < 0) ? -v : v);
        if (mag > peak[i & 1u]) {
            peak[i & 1u] = mag;
        }
    }
    /* Racing with take_meter() can only repeat a level once, never invent one. */
    for (uint32_t ch = 0u; ch < 2u; ch++) {
        if (peak[ch] > atomic_load_explicit(&r->meter[ch], memory_order_relaxed)) {
            atomic_store_explicit(&r->meter[ch], peak[ch], memory_order_relaxed);
        }
    }
    return (peak[0] > peak[1]) ? peak[0] : peak[1];
}

void tdc_audio_ring_take_meter(TdcAudioRing *r, uint32_t out_levels[2]) {
    for (uint32_t ch = 0u; ch < 2u; ch++) {
        out_levels[ch] = (r != NULL)
            ? atomic_exchange_explicit(&r->meter[ch], 0u, memory_order_relaxed)
            : 0u;
    }
}

uint32_t tdc_audio_ring_push(TdcAudioRing *r,
                             const int16_t *pcm,
                             uint32_t sample_count,
                             uint64_t now_ns) {
    if (r == NULL || pcm == NULL || sample_count == 0u) {
        return 0u;
    }

    /* Pre-mute linear peak computed on raw incoming PCM. */
    float peak = (float)tdc_audio_ring_meter(r, pcm, sample_count) / 32768.0f;
    atomic_store_explicit(&r->peak_bits, float_to_bits(peak), memory_order_relaxed);
    atomic_store_explicit(&r->has_pcm, true, memory_order_release);
    atomic_store_explicit(&r->last_block, sample_count, memory_order_relaxed);
    atomic_store_explicit(&r->last_write_ns, now_ns, memory_order_release);

    uint32_t w = atomic_load_explicit(&r->write_idx, memory_order_relaxed);
    uint32_t rd = atomic_load_explicit(&r->read_idx, memory_order_acquire);
    uint32_t used = w - rd;
    uint32_t free_space = TDC_AUDIO_RING_SAMPLES - used;

    uint32_t to_write = sample_count;
    if (to_write > free_space) {
        uint32_t dropped = to_write - free_space;
        atomic_fetch_add_explicit(&r->overrun_drops, dropped, memory_order_relaxed);
        /* The producer must not move read_idx, so shorten the incoming block. */
        pcm += dropped;
        to_write = free_space;
    }

    for (uint32_t i = 0u; i < to_write; i++) {
        r->samples[(w + i) & TDC_AUDIO_RING_MASK] = pcm[i];
    }
    atomic_store_explicit(&r->write_idx, w + to_write, memory_order_release);
    atomic_fetch_add_explicit(&r->written_samples, to_write, memory_order_relaxed);
    return to_write;
}

bool tdc_audio_ring_pull_rt(TdcAudioRing *r,
                            int16_t *out_pcm,
                            uint32_t sample_count,
                            uint64_t now_ns) {
    if (out_pcm == NULL || sample_count == 0u) {
        return false;
    }
    if (r == NULL) {
        memset(out_pcm, 0, (size_t)sample_count * sizeof(int16_t));
        return false;
    }

    bool live    = atomic_load_explicit(&r->session_live, memory_order_acquire);
    bool enabled = atomic_load_explicit(&r->audio_enabled, memory_order_acquire);
    bool muted   = atomic_load_explicit(&r->muted, memory_order_acquire);
    uint64_t last_ns = atomic_load_explicit(&r->last_write_ns, memory_order_acquire);
    uint64_t stale_ns = atomic_load_explicit(&r->stale_timeout_ns, memory_order_relaxed);
    bool fresh = (last_ns != 0u) && (now_ns <= last_ns || (now_ns - last_ns) <= stale_ns);

    uint32_t rd = atomic_load_explicit(&r->read_idx, memory_order_relaxed);
    uint32_t w  = atomic_load_explicit(&r->write_idx, memory_order_acquire);
    uint32_t avail = w - rd;

    /* Final-boundary gate: when stopped, disabled, muted, or stale, discard
     * queued samples (so old speech never replays on unmute/resume) and emit
     * exact digital silence. */
    if (!live || !enabled || muted || !fresh) {
        if (avail > 0u) {
            /* Drain up to available samples (or all buffered when gated). */
            atomic_store_explicit(&r->read_idx, w, memory_order_release);
        }
        memset(out_pcm, 0, (size_t)sample_count * sizeof(int16_t));
        atomic_fetch_add_explicit(&r->silence_samples, sample_count, memory_order_relaxed);
        return false;
    }

    /* A queue that was flushed since the request has nothing to spare. */
    uint32_t skip = atomic_exchange_explicit(&r->skip, 0u, memory_order_relaxed);
    if (skip > avail || avail - skip < sample_count) {
        skip = 0u;
    }
    uint32_t from = rd;
    rd += skip;
    avail -= skip;

    uint32_t take = (avail < sample_count) ? avail : sample_count;
    for (uint32_t i = 0u; i < take; i++) {
        out_pcm[i] = r->samples[(rd + i) & TDC_AUDIO_RING_MASK];
    }
    if (skip > 0u) {
        uint32_t fade = (take < TDC_AUDIO_FADE_SAMPLES) ? take : TDC_AUDIO_FADE_SAMPLES;
        for (uint32_t i = 0u; i < fade; i++) {
            int32_t old = r->samples[(from + i) & TDC_AUDIO_RING_MASK];
            /* Both channels of a frame get the same weight. */
            int32_t in = (int32_t)(i & ~1u);
            out_pcm[i] = (int16_t)((old * ((int32_t)fade - in) + out_pcm[i] * in) / (int32_t)fade);
        }
    }
    if (take > 0u) {
        atomic_store_explicit(&r->read_idx, rd + take, memory_order_release);
        atomic_fetch_add_explicit(&r->delivered_samples, take, memory_order_relaxed);
    }
    if (take < sample_count) {
        uint32_t missing = sample_count - take;
        memset(out_pcm + take, 0, (size_t)missing * sizeof(int16_t));
        atomic_fetch_add_explicit(&r->underrun_samples, missing, memory_order_relaxed);
    }
    return take > 0u;
}

void tdc_audio_ring_note_read(TdcAudioRing *r, uint32_t sample_count, uint64_t now_ns) {
    uint64_t last_ns = atomic_load_explicit(&r->last_write_ns, memory_order_acquire);
    uint64_t block = atomic_load_explicit(&r->last_block, memory_order_relaxed);
    /* Interleaved stereo at 48 kHz: 96 samples per ms recorded by the phone
     * since the last block, but not here yet. */
    uint64_t pending = now_ns > last_ns ? (now_ns - last_ns) / 1000u * 96u / 1000u : 0u;
    int32_t spare = (int32_t)tdc_audio_ring_level(r) - (int32_t)sample_count;
    if (pending < block) {
        spare -= (int32_t)(block - pending);
    }
    uint64_t due_ns = r->last_read_ns + (uint64_t)r->last_read * 1000000u / 96u;
    if (r->last_read_ns != 0u && now_ns > due_ns + TDC_AUDIO_FREEZE_NS) {
        uint64_t late_ms = (now_ns - due_ns) / 1000000u;
        atomic_fetch_add_explicit(&r->frozen, (uint32_t)(late_ms < 1000u ? late_ms : 1000u) * 96u,
                                  memory_order_relaxed);
    }
    r->last_read_ns = now_ns;
    r->last_read = sample_count;

    int32_t least = atomic_load_explicit(&r->spare, memory_order_relaxed);
    /* Losing a race with take_spare() only repeats an older value once. */
    if (spare < least) {
        atomic_store_explicit(&r->spare, spare, memory_order_relaxed);
    }
}

int32_t tdc_audio_ring_take_spare(TdcAudioRing *r) {
    return atomic_exchange_explicit(&r->spare, INT32_MAX, memory_order_relaxed);
}

uint32_t tdc_audio_ring_take_frozen(TdcAudioRing *r) {
    return atomic_exchange_explicit(&r->frozen, 0u, memory_order_relaxed);
}

void tdc_audio_ring_skip(TdcAudioRing *r, uint32_t sample_count) {
    atomic_store_explicit(&r->skip, sample_count & ~1u, memory_order_relaxed);
}

uint32_t tdc_audio_ring_level(const TdcAudioRing *r) {
    if (r == NULL) {
        return 0u;
    }
    uint32_t w  = atomic_load_explicit(&r->write_idx, memory_order_acquire);
    uint32_t rd = atomic_load_explicit(&r->read_idx, memory_order_acquire);
    return w - rd;
}

float tdc_audio_ring_peak(const TdcAudioRing *r, bool *out_has_pcm) {
    if (r == NULL) {
        if (out_has_pcm != NULL) {
            *out_has_pcm = false;
        }
        return 0.0f;
    }
    if (out_has_pcm != NULL) {
        *out_has_pcm = atomic_load_explicit(&r->has_pcm, memory_order_acquire);
    }
    return bits_to_float(atomic_load_explicit(&r->peak_bits, memory_order_relaxed));
}
