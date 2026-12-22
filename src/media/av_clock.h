#ifndef TDC_AV_CLOCK_H
#define TDC_AV_CLOCK_H

#include "tdc/profiles.h"

#include <stdbool.h>
#include <stdint.h>

/*
 * Stable-anchor media clock, video presentation pacer, and A/V drift tracker
 * (owned by Agent A; reconciled ARCHITECTURE.md §5.2 & §5.3).
 *
 * Key invariants:
 *   - Android PTS (source clock) and CLOCK_MONOTONIC (host clock) are mapped
 *     via a stable anchor offset (never resetting on every early frame).
 *   - Smooth pacing publishes at source cadence plus target_playout_delay_us.
 *     The delay covers transit, decode and render time of the slowest recurring
 *     frames, because a frame that is not finished by its target is a hitch.
 *   - Balanced pacing uses the same schedule, but covers only ordinary frames.
 *     The rare slow one is late instead of delaying all the others.
 *   - Minimum-latency pacing targets zero extra buffer wait while keeping
 *     monotonic non-reordering presentation.
 *   - Shared A/V clock alignment compares video and audio source PTS against
 *     their respective host delivery times + PipeWire graph delay to compute
 *     bounded swr compensation (±500 ppm max).
 */

#define TDC_AV_MAX_COMP_PPM           500.0
#define TDC_AV_AUDIO_SPARE_US         3000LL    /* Audio that must always be left over */
#define TDC_AV_AUDIO_SPARE_UNKNOWN    INT64_MAX /* Nothing was read */
#define TDC_AV_AUDIO_SKIP_US          30000LL   /* Below this, catching up slowly goes unnoticed */
#define TDC_AV_SPARE_BUCKETS          8u        /* Together about 5 s of 21 ms blocks */
#define TDC_AV_SPARE_BUCKET_BLOCKS    32u
#define TDC_AV_CALM_BLOCKS            2800u     /* About a minute */
#define TDC_PACING_SMOOTH_MIN_US      4000ULL   /* 4 ms floor */
#define TDC_PACING_MARGIN_US          1500ULL   /* Spare time beyond recurrent peaks */
#define TDC_PACING_SMOOTH_MAX_US      65000ULL  /* 65 ms normal jitter ceiling */
#define TDC_PACING_SMOOTH_BURST_MAX_US 320000ULL /* 320 ms wireless DTIM burst ceiling */
#define TDC_PACING_BURSTS             4u        /* Peaks above the normal ceiling that make a link bursty */
#define TDC_PACING_MAX_FRAMES         10u       /* The decoded queue must hold every frame that waits */
#define TDC_PACING_SMOOTH_INIT_US     18000ULL  /* 18 ms initial smooth jitter cushion */
#define TDC_PACING_BALANCED_INIT_US   8000ULL   /* 8 ms initial balanced cushion */
#define TDC_PACING_BALANCED_MARGIN_US 500ULL    /* Spare time beyond ordinary frames */
#define TDC_PACING_JUMP_RESET_US      650000ULL /* 650 ms discontinuity resets anchor */
#define TDC_AV_OFFSET_WINDOW          32u
#define TDC_AV_LAG_BUCKETS            16u       /* Together about 10 s at 60 fps */
#define TDC_AV_LAG_BUCKET_FRAMES      40u
#define TDC_AV_LAG_WINDOW             128u      /* About 2 s at 60 fps */

typedef struct TdcAvClock {
    TdcPacing pacing;

    /* Video stable anchor mapping: host_us ~= source_pts_us + offset_us */
    bool      video_anchored;
    double    offset_us;
    int64_t   last_video_pts_us;
    uint64_t  last_video_arrival_us;
    double    target_playout_delay_us;
    double    frame_interval_us;
    int64_t   recent_intervals[3];
    unsigned  interval_next;
    double    p90_spread_us;

    /* Sliding window of (host_arrival - source_pts) for burst-resilient min/p90 estimation */
    double    offset_window[TDC_AV_OFFSET_WINDOW];
    uint32_t  window_count;
    uint32_t  window_head;

    /* Slowest (finished - source_pts) per group of recent frames, newest first */
    double    lag_peak[TDC_AV_LAG_BUCKETS];
    uint32_t  lag_buckets;
    uint32_t  lag_frames;

    /* Balanced: the same for each recent frame, and the point to be ready by */
    double    lag_window[TDC_AV_LAG_WINDOW];
    uint32_t  lag_count;
    uint32_t  lag_next;
    double    balanced_lag;

    /* A/V alignment & drift tracking */
    bool      av_synced;
    int64_t   initial_av_offset_us;
    int64_t   current_av_offset_us;
    double    drift_ppm;
    double    compensation_ppm;
    uint64_t  av_last_update_us;
    int64_t   av_last_error_us;

    /* Least audio that would be left over, per group of recent blocks */
    int64_t   spare_us[TDC_AV_SPARE_BUCKETS];
    uint32_t  spare_buckets;
    uint32_t  spare_blocks;

    /* Catching up: how long the receiver froze, and the least left over since
     * calm_blocks blocks ago */
    int64_t   frozen_us;
    int64_t   calm_spare_us;
    uint32_t  calm_blocks;
} TdcAvClock;

void tdc_av_clock_init(TdcAvClock *clk, TdcPacing pacing);
void tdc_av_clock_reset(TdcAvClock *clk);

/* Computes target monotonic host presentation timestamp (us) for a decoded
 * video frame arriving at host_arrival_us with Android source_pts_us.
 * Sets *out_late = true if target time is already in the past. */
uint64_t tdc_av_clock_schedule_video(TdcAvClock *clk,
                                     int64_t source_pts_us,
                                     uint64_t host_arrival_us,
                                     bool *out_late);

/* Reports how long the scheduled frame took: decoded_us is when decoding
 * finished, render_us the cost of composing it. Waiting behind other frames is
 * not a cost and must be left out. Adapts the playout delay, and returns the
 * final target for this frame. */
uint64_t tdc_av_clock_frame_ready(TdcAvClock *clk,
                                  int64_t source_pts_us,
                                  uint64_t decoded_us,
                                  uint64_t render_us);

/* Updates shared A/V alignment when audio PCM with audio_pts_us is queued to
 * play out at estimated_playout_host_us (host_now + ring_delay + graph_delay).
 * spare_us is what tdc_audio_ring_take_spare() found since the last call. Lining up
 * with the video never takes the buffer below TDC_AV_AUDIO_SPARE_US: audio that
 * is slightly late goes unnoticed, but audio that runs out crackles.
 * Returns bounded compensation_ppm in [-500, +500] for swr_set_compensation(). */
double tdc_av_clock_update_audio(TdcAvClock *clk,
                                 int64_t audio_pts_us,
                                 uint64_t estimated_playout_host_us,
                                 int64_t spare_us);

/* Call after tdc_av_clock_update_audio(). Returns how much queued audio to leave
 * out at once, usually 0, because the resampler alone needs minutes to bring
 * late audio back. What piled up while the receiver froze for frozen_us goes
 * after about a second. Any other surplus may be protecting against uneven
 * arrival, so it goes only once a whole minute has passed without a use for it. */
int64_t tdc_av_clock_audio_skip(TdcAvClock *clk, int64_t frozen_us);

/* Absolute CLOCK_MONOTONIC timerfd helper (creates, arms, and waits). */
int  tdc_timerfd_create_monotonic(void);
bool tdc_timerfd_wait_until_us(int tfd, uint64_t target_monotonic_us);

#endif /* TDC_AV_CLOCK_H */
