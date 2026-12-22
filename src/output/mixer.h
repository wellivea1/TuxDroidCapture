#ifndef TDC_MIXER_H
#define TDC_MIXER_H
#include "audio_ring.h"
#include "tdc/outputs.h"

#define TDC_TRACKS 3
#define TDC_DELAY_SAMPLES (48000 * 2 * 5 / 2 + 2)
#define TDC_BLOCK 8192
typedef struct {
    _Atomic uint64_t controls[4];
    _Atomic unsigned peaks[8];
    _Atomic unsigned seq, fence, tap, flush;
    _Atomic uint64_t last_live_ns, last_run_ns;
    _Atomic bool restart;
    /* Held while mixing. The RT callback never waits for it. */
    _Atomic bool busy;
    _Atomic int offset;
    _Atomic bool enabled;
    TdcAudioRing external[2], isolated;
    bool priming[3];
    unsigned pos[3], valid[3], last_fence, last_delay[3];
    float gains[4], duck, reduction;
    int16_t delay[3][TDC_DELAY_SAMPLES];
    int16_t scratch[TDC_BLOCK], unheard[TDC_BLOCK];
    float sum[TDC_BLOCK];
    uint64_t first_sample;
} TdcMixer;

void tdc_mix_init(TdcMixer *mix);
void tdc_mix_config(TdcOutputManager *mgr, const int *settings);
bool tdc_mix_process(TdcOutputManager *mgr, int16_t *dst, unsigned count, uint64_t now);
/* Mixed peaks: three input pairs after gain and mute, then the output pair.
 * While no application records from the microphone, this call also runs the mix,
 * so that the output meter and the queues do not depend on a consumer. */
void tdc_mix_levels(TdcOutputManager *mgr, unsigned *peaks);
/* Arriving levels of the three inputs, before gain, mute and session gates. */
void tdc_input_levels(TdcOutputManager *mgr, unsigned *levels);
#endif
