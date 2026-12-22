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
 *   - Smooth pacing maintains a slowly adapted target_playout_delay_us;
 *     Minimum-latency pacing targets zero extra buffer wait while keeping
 *     monotonic non-reordering presentation.
 *   - Shared A/V clock alignment compares video and audio source PTS against
 *     their respective host delivery times + PipeWire graph delay to compute
 *     bounded swr compensation (±500 ppm max).
 */

#define TDC_AV_MAX_COMP_PPM           500.0
#define TDC_PACING_SMOOTH_MIN_US      8000ULL   /* 8 ms floor */
#define TDC_PACING_SMOOTH_MAX_US      65000ULL  /* 65 ms normal jitter ceiling */
#define TDC_PACING_SMOOTH_BURST_MAX_US 320000ULL /* 320 ms wireless DTIM burst ceiling */
#define TDC_PACING_SMOOTH_INIT_US     18000ULL  /* 18 ms initial smooth jitter cushion */
#define TDC_PACING_JUMP_RESET_US      650000ULL /* 650 ms discontinuity resets anchor */
#define TDC_AV_OFFSET_WINDOW          32u

typedef struct TdcAvClock {
    TdcPacing pacing;

    /* Video stable anchor mapping: host_us ~= source_pts_us + offset_us */
    bool      video_anchored;
    double    offset_us;
    int64_t   last_video_pts_us;
    uint64_t  last_video_arrival_us;
    double    jitter_ewma_us;
    double    target_playout_delay_us;
    double    frame_interval_us;

    /* Sliding window of (host_arrival - source_pts) for burst-resilient min/p90 estimation */
    double    offset_window[TDC_AV_OFFSET_WINDOW];
    uint32_t  window_count;
    uint32_t  window_head;

    /* A/V alignment & drift tracking */
    bool      av_synced;
    int64_t   initial_av_offset_us;
    int64_t   current_av_offset_us;
    double    drift_ppm;
    double    compensation_ppm;
    uint64_t  av_last_update_us;
    int64_t   av_last_error_us;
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

/* Updates shared A/V alignment when audio PCM with audio_pts_us is queued to
 * play out at estimated_playout_host_us (host_now + ring_delay + graph_delay).
 * Returns bounded compensation_ppm in [-500, +500] for swr_set_compensation(). */
double tdc_av_clock_update_audio(TdcAvClock *clk,
                                 int64_t audio_pts_us,
                                 uint64_t estimated_playout_host_us);

/* Absolute CLOCK_MONOTONIC timerfd helper (creates, arms, and waits). */
int  tdc_timerfd_create_monotonic(void);
bool tdc_timerfd_wait_until_us(int tfd, uint64_t target_monotonic_us);

#endif /* TDC_AV_CLOCK_H */
