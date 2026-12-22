#define _GNU_SOURCE
#include "pw_internal.h"
#include "platform_internal.h"
#include <math.h>
#include <string.h>

#define CONSUMER_IDLE_NS 200000000ull
/* Queued external audio beyond this is trimmed back to a short headroom. */
#define EXTERNAL_BACKLOG (48000 * 2 / 10)

/* Single writer on the main context. RT never waits for a partial update. */
void tdc_mix_init(TdcMixer *m)
{
    for (int i = 0; i < 2; i++) {
        tdc_audio_ring_init(&m->external[i]);
        tdc_audio_ring_set_gate(&m->external[i], true, true);
    }
    tdc_audio_ring_init(&m->isolated);
    tdc_audio_ring_set_gate(&m->isolated, true, true);
    m->duck = m->reduction = 1;
    m->gains[0] = m->gains[3] = 1;
}

void tdc_mix_config(TdcOutputManager *mgr, const int *s)
{
    TdcMixer *m = &mgr->mic.mix;
    /* Three {enabled, millidecibels, milliseconds} records and master
       {millidecibels, limiter, duck, signed offset in ms}. */
    if (s[12] < -2000 || s[12] > 2000)
        return;
    atomic_fetch_add(&m->seq, 1);
    for (unsigned i = 0; i < 4; ++i) {
        int db = s[i * 3 + (i < 3)];
        uint64_t gain =
            db < -36000 || db > 12000 ? 0 : (uint64_t)lrint(pow(10.0, db / 20000.0) * 65536.0);
        unsigned flags = (s[10] != 0) | ((unsigned)(s[11] != 0) << 1);
        if (i < 3) {
            int extra = s[3 * i + 2];
            if (!s[3 * i] || extra < 0 || extra > 500)
                gain = 0;
            flags = (unsigned)(extra + (s[12] > 0 ? s[12] : 0)) * 96;
        }
        if (i < 3 && (uint32_t)m->controls[i] && !gain)
            atomic_fetch_or(&m->flush, 1u << i);
        m->controls[i] = gain | ((uint64_t)flags << 32);
    }
    m->offset = s[12];
    m->enabled = true;
    atomic_fetch_add(&m->seq, 1);
}

void tdc_input_levels(TdcOutputManager *mgr, unsigned *levels)
{
    for (unsigned i = 0; i < 3; i++)
        tdc_audio_ring_take_meter(i ? &mgr->mic.mix.external[i - 1] : &mgr->mic.ring,
                                  levels + 2 * i);
}

static int16_t clamp_sample(float sample)
{
    return sample >= 32767 ? 32767 : sample <= -32768 ? -32768 : (int16_t)sample;
}

/* unheard: mix for the meters only, while no consumer runs. */
static bool mix(TdcOutputManager *mgr, int16_t *dst, unsigned count, uint64_t now, bool unheard)
{
    TdcPwMic *mic = &mgr->mic;
    TdcMixer *m = &mic->mix;
    unsigned seq = m->seq, fence = m->fence, tap = m->tap;
    uint64_t ctl[4];
    for (unsigned i = 0; i < 4; i++)
        ctl[i] = m->controls[i];
    memset(dst, 0, count * sizeof(*dst));
    if (count > TDC_BLOCK || (seq & 1) || seq != m->seq)
        return false;

    if ((!unheard && atomic_exchange(&m->restart, false)) || m->last_fence != fence) {
        /* Discard queues left behind by a disconnected consumer or fast mute cycle. */
        for (int i = 0; i < 3; i++) {
            TdcAudioRing *r = i ? &m->external[i - 1] : &mic->ring;
            atomic_store(&r->read_idx, atomic_load(&r->write_idx));
            m->valid[i] = m->pos[i] = 0;
            m->priming[i] = true;
        }
        m->last_fence = fence;
    }
    bool allowed = mic->ring.session_live && !mic->ring.muted;
    bool live = false;
    unsigned flags = ctl[3] >> 32;
    unsigned flush = atomic_exchange(&m->flush, 0);
    unsigned peak[8] = {0};
    memset(m->sum, 0, count * sizeof(float));
    for (unsigned i = 0; i < 3; i++) {
        TdcAudioRing *r = i ? &m->external[i - 1] : &mic->ring;
        if (flush & (1u << i)) {
            atomic_store(&r->read_idx, atomic_load(&r->write_idx));
            m->valid[i] = m->pos[i] = 0;
            m->priming[i] = true;
        }
        /* After negotiation the Android packets arrive on their own cadence.
           Leave 5 ms headroom before the first read, instead of starting
           with a partial quantum. Never hold stale data during a mute. */
        if (!unheard && m->priming[i] && allowed && (uint32_t)ctl[i] && r->audio_enabled &&
            tdc_audio_ring_level(r) < count + (i ? 0 : 480))
            continue;
        m->priming[i] = false;
        unsigned level = tdc_audio_ring_level(r), take = count;
        if (unheard && level < count)
            take = level & ~1u; /* Meter what has arrived. This is not an underrun. */
        else if (i && !unheard && level > count + EXTERNAL_BACKLOG)
            /* Two device clocks drift apart. Do not let that become latency. */
            atomic_fetch_add(&r->read_idx, (level - count - 480) & ~1u);
        if (!i && !unheard)
            tdc_audio_ring_note_read(r, count, now);
        memset(m->scratch + take, 0, (count - take) * sizeof(*m->scratch));
        bool got = take && tdc_audio_ring_pull_rt(r, m->scratch, take, now);
        unsigned delay = ctl[i] >> 32;
        float target = (uint32_t)ctl[i] / 65536.f;
        uint64_t last = r->last_write_ns;
        if (!allowed || !target || !r->audio_enabled || !last ||
            (now > last && now - last > r->stale_timeout_ns)) {
            m->valid[i] = 0;
            m->gains[i] = 0;
            /* A muted external input queues nothing. Refill before the first read. */
            m->priming[i] = i && !target;
            continue;
        }
        if (delay != m->last_delay[i])
            m->valid[i] = m->pos[i] = 0;
        m->last_delay[i] = delay;
        live |= got;
        float gain = m->gains[i], step = (target - gain) / (float)(count ? count : 1);
        unsigned pos = m->pos[i], valid = m->valid[i];
        for (unsigned j = 0; j < count; j++) {
            int16_t v = m->scratch[j];
            if (delay) {
                int16_t old = valid >= delay ? m->delay[i][pos] : 0;
                m->delay[i][pos] = v;
                if (++pos >= delay)
                    pos = 0;
                if (valid < delay)
                    ++valid;
                v = old;
            }
            gain += step;
            float x = v * gain * (i ? m->duck : 1.f);
            m->sum[j] += x;
            m->scratch[j] = clamp_sample(x);
            unsigned k = 2 * i + (j & 1), a = (unsigned)fabsf(x);
            if (a > peak[k])
                peak[k] = a;
        }
        if (!unheard && tap == i + 1 && tap == m->tap && fence == m->fence && seq == m->seq)
            tdc_audio_ring_push(&m->isolated, m->scratch, count, now);
        m->pos[i] = pos;
        m->valid[i] = valid;
        m->gains[i] = target;
    }
    m->last_fence = fence;
    float duck = (flags & 2) && (peak[0] > 1900 || peak[1] > 1900) ? .5f : 1.f;
    m->duck += (duck - m->duck) * (duck < m->duck ? .5f : .05f);
    float gain = m->gains[3], target = (uint32_t)ctl[3] / 65536.f;
    float step = (target - gain) / (float)(count ? count : 1);
    for (unsigned j = 0; j + 1 < count; j += 2) {
        gain += step * 2;
        float v = fmaxf(fabsf(m->sum[j]), fabsf(m->sum[j + 1])) * gain;
        float cap = (flags & 1) && v > 29204.f ? 29204.f / v : 1.f;
        m->reduction = (flags & 1) ? fminf(cap, m->reduction + .0002f) : 1.f;
        for (unsigned ch = 0; ch < 2; ch++) {
            float x = m->sum[j + ch] * gain * m->reduction;
            dst[j + ch] = clamp_sample(x);
            if (fabsf(x) > peak[6 + ch])
                peak[6 + ch] = (unsigned)fabsf(x);
        }
    }
    m->gains[3] = target;
    if (!allowed || fence != m->fence || seq != m->seq || mic->ring.muted || !mic->ring.session_live) {
        memset(dst, 0, count * sizeof(*dst));
        return false;
    }
    for (unsigned i = 0; i < 8; i++)
        if (peak[i] > m->peaks[i])
            m->peaks[i] = peak[i];
    if (live && !unheard)
        m->last_live_ns = now;
    return live;
}

bool tdc_mix_process(TdcOutputManager *mgr, int16_t *dst, unsigned count, uint64_t now)
{
    TdcMixer *m = &mgr->mic.mix;
    if (!m->enabled) {
        tdc_audio_ring_note_read(&mgr->mic.ring, count, now);
        return tdc_audio_ring_pull_rt(&mgr->mic.ring, dst, count, now);
    }
    m->last_run_ns = now;
    if (atomic_exchange(&m->busy, true)) {
        /* The first quantum of a new consumer met a meter update. */
        memset(dst, 0, count * sizeof(*dst));
        return false;
    }
    bool live = mix(mgr, dst, count, now, false);
    m->busy = false;
    return live;
}

static void mix_unheard(TdcOutputManager *mgr)
{
    TdcMixer *m = &mgr->mic.mix;
    uint64_t now = tdc_clock_monotonic_ns(), last = m->last_run_ns;
    if (!m->enabled || (last && now < last + CONSUMER_IDLE_NS) || atomic_exchange(&m->busy, true))
        return;
    unsigned queued = tdc_audio_ring_level(&mgr->mic.ring);
    for (unsigned i = 0; i < 2; i++) {
        unsigned level = tdc_audio_ring_level(&m->external[i]);
        queued = level > queued ? level : queued;
    }
    for (queued &= ~1u; queued;) {
        unsigned count = queued < TDC_BLOCK ? queued : TDC_BLOCK;
        mix(mgr, m->unheard, count, now, true);
        queued -= count;
    }
    /* A consumer that appears now starts from fresh audio. */
    m->restart = true;
    m->busy = false;
}

void tdc_mix_levels(TdcOutputManager *mgr, unsigned *peaks)
{
    mix_unheard(mgr);
    for (unsigned i = 0; i < 8; i++)
        peaks[i] = atomic_exchange(&mgr->mic.mix.peaks[i], 0);
}
