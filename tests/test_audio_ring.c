#include "audio_ring.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    TdcAudioRing r;
    tdc_audio_ring_init(&r);

    int16_t in[480];
    int16_t out[480];
    for (uint32_t i = 0u; i < 480u; i++) {
        in[i] = (int16_t)(16384); /* 0.5 full scale */
    }

    /* Stopped gate must emit silence and drain queued samples. */
    uint64_t t = 1000000000ull;
    tdc_audio_ring_push(&r, in, 480u, t);
    assert(!tdc_audio_ring_pull_rt(&r, out, 480u, t + 1000000ull));
    for (uint32_t i = 0u; i < 480u; i++) assert(out[i] == 0);
    assert(tdc_audio_ring_level(&r) == 0u);

    /* Live + enabled + unmuted delivers exact PCM and preserves pre-mute peak. */
    tdc_audio_ring_set_gate(&r, true, true);
    tdc_audio_ring_push(&r, in, 480u, t + 10000000ull);
    bool has_pcm = false;
    float peak = tdc_audio_ring_peak(&r, &has_pcm);
    assert(has_pcm && fabsf(peak - 0.5f) < 0.001f);
    assert(tdc_audio_ring_pull_rt(&r, out, 480u, t + 15000000ull));
    for (uint32_t i = 0u; i < 480u; i++) assert(out[i] == 16384);

    /* Muting immediately gates ALREADY QUEUED audio to silence (zero 120 ms tail leak!)
     * and drains queued samples so unmuting never replays old speech. */
    tdc_audio_ring_push(&r, in, 480u, t + 20000000ull);
    tdc_audio_ring_set_muted(&r, true);
    assert(!tdc_audio_ring_pull_rt(&r, out, 480u, t + 25000000ull));
    for (uint32_t i = 0u; i < 480u; i++) assert(out[i] == 0);
    assert(tdc_audio_ring_level(&r) == 0u);
    /* Pre-mute meter still reports live phone signal while muted. */
    peak = tdc_audio_ring_peak(&r, &has_pcm);
    assert(has_pcm && fabsf(peak - 0.5f) < 0.001f);

    /* Unmuting does not replay the discarded muted speech. */
    tdc_audio_ring_set_muted(&r, false);
    assert(!tdc_audio_ring_pull_rt(&r, out, 480u, t + 30000000ull));
    for (uint32_t i = 0u; i < 480u; i++) assert(out[i] == 0);

    /* Stale (>250 ms) PCM produces silence instead of playing stale audio. */
    tdc_audio_ring_push(&r, in, 480u, t + 40000000ull);
    assert(!tdc_audio_ring_pull_rt(&r, out, 480u, t + 40000000ull + 300000000ull));
    for (uint32_t i = 0u; i < 480u; i++) assert(out[i] == 0);

    printf("test_audio_ring: PASS\n");
    return 0;
}
