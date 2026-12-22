#define _GNU_SOURCE

#include "av_clock.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/timerfd.h>
#include <unistd.h>

static double clamp_d(double v, double lo, double hi)
{
    if (v < lo) {
        return lo;
    }
    if (v > hi) {
        return hi;
    }
    return v;
}

void tdc_av_clock_init(TdcAvClock *clk, TdcPacing pacing)
{
    if (clk == NULL) {
        return;
    }
    memset(clk, 0, sizeof(*clk));
    clk->pacing = pacing;
    clk->frame_interval_us = 33333.333;
    clk->target_playout_delay_us = (pacing == TDC_PACING_SMOOTH)
                                       ? (double)TDC_PACING_SMOOTH_INIT_US
                                       : 0.0;
}

void tdc_av_clock_reset(TdcAvClock *clk)
{
    if (clk == NULL) {
        return;
    }
    TdcPacing p = clk->pacing;
    tdc_av_clock_init(clk, p);
}

static void insert_offset_sample(TdcAvClock *clk, double sample_offset)
{
    clk->offset_window[clk->window_head] = sample_offset;
    clk->window_head = (clk->window_head + 1u) % TDC_AV_OFFSET_WINDOW;
    if (clk->window_count < TDC_AV_OFFSET_WINDOW) {
        clk->window_count++;
    }
}

static void window_min_and_p90_spread(const TdcAvClock *clk,
                                      double *out_min,
                                      double *out_p90_spread)
{
    uint32_t n = clk->window_count;
    if (n == 0u) {
        *out_min = clk->offset_us;
        *out_p90_spread = 0.0;
        return;
    }

    double sorted[TDC_AV_OFFSET_WINDOW];
    for (uint32_t i = 0u; i < n; ++i) {
        double v = clk->offset_window[i];
        uint32_t j = i;
        while (j > 0u && sorted[j - 1u] > v) {
            sorted[j] = sorted[j - 1u];
            j--;
        }
        sorted[j] = v;
    }

    double lo = sorted[0];
    uint32_t hi_idx = (n >= 4u) ? ((n * 90u) / 100u) : (n - 1u);
    if (hi_idx >= n) {
        hi_idx = n - 1u;
    }
    *out_min = lo;
    *out_p90_spread = sorted[hi_idx] - lo;
}

uint64_t tdc_av_clock_schedule_video(TdcAvClock *clk,
                                     int64_t source_pts_us,
                                     uint64_t host_arrival_us,
                                     bool *out_late)
{
    if (out_late != NULL) {
        *out_late = false;
    }
    if (clk == NULL) {
        return host_arrival_us;
    }

    double sample_offset = (double)host_arrival_us - (double)source_pts_us;

    if (!clk->video_anchored) {
        clk->video_anchored = true;
        clk->offset_us = sample_offset;
        clk->last_video_pts_us = source_pts_us;
        clk->last_video_arrival_us = host_arrival_us;
        clk->jitter_ewma_us = 0.0;
        clk->window_count = 0u;
        clk->window_head = 0u;
        insert_offset_sample(clk, sample_offset);
    } else {
        int64_t pts_dt = source_pts_us - clk->last_video_pts_us;
        if (pts_dt >= 4000LL && pts_dt <= 120000LL) {
            clk->frame_interval_us = 0.85 * clk->frame_interval_us + 0.15 * (double)pts_dt;
        }

        double raw_err = sample_offset - clk->offset_us;
        if (fabs(raw_err) > (double)TDC_PACING_JUMP_RESET_US) {
            /* Major PTS discontinuity / clock jump: re-anchor cleanly. */
            clk->offset_us = sample_offset;
            clk->jitter_ewma_us = 0.0;
            clk->window_count = 0u;
            clk->window_head = 0u;
            insert_offset_sample(clk, sample_offset);
        } else {
            insert_offset_sample(clk, sample_offset);

            double win_min = sample_offset;
            double p90_spread = 0.0;
            window_min_and_p90_spread(clk, &win_min, &p90_spread);

            /* Track minimum-transit floor (never snapping aggressively on a
             * single early burst packet, and never drifting up on a DTIM stall). */
            double floor_err = win_min - clk->offset_us;
            double alpha = (floor_err < 0.0) ? 0.06 : 0.02;
            clk->offset_us += alpha * floor_err;

            if (clk->window_count < 6u) {
                clk->jitter_ewma_us = 0.88 * clk->jitter_ewma_us + 0.12 * fabs(raw_err);
            } else {
                double j_alpha = (p90_spread > clk->jitter_ewma_us) ? 0.25 : 0.04;
                clk->jitter_ewma_us += j_alpha * (p90_spread - clk->jitter_ewma_us);
            }
        }
        clk->last_video_pts_us = source_pts_us;
        clk->last_video_arrival_us = host_arrival_us;
    }

    if (clk->pacing == TDC_PACING_MINIMUM) {
        clk->target_playout_delay_us = 0.0;
        return host_arrival_us;
    }

    /* Smooth pacing:
     *  - On clean low-jitter streams (USB / power-save-off): stay tight (~8-16 ms).
     *  - On bursty wireless links (100-307 ms Wi-Fi DTIM bursts): expand cushion
     *    to absorb the burst so playback glides at exact source PTS cadence, then
     *    gently decay back down when bursts stop. */
    double win_min = clk->offset_us;
    double p90_spread = 0.0;
    window_min_and_p90_spread(clk, &win_min, &p90_spread);

    double desired;
    if (clk->window_count >= 8u && p90_spread > 40000.0) {
        desired = clamp_d(p90_spread * 1.12 + 12000.0,
                          (double)TDC_PACING_SMOOTH_MIN_US,
                          (double)TDC_PACING_SMOOTH_BURST_MAX_US);
    } else {
        desired = clamp_d(clk->jitter_ewma_us * 1.45 + 6000.0,
                          (double)TDC_PACING_SMOOTH_MIN_US,
                          (double)TDC_PACING_SMOOTH_MAX_US);
    }

    double adapt = (desired > clk->target_playout_delay_us) ? 0.25 : 0.02;
    clk->target_playout_delay_us += adapt * (desired - clk->target_playout_delay_us);

    double target_d = (double)source_pts_us + clk->offset_us + clk->target_playout_delay_us;
    uint64_t target_us = (target_d > 0.0) ? (uint64_t)llround(target_d) : host_arrival_us;

    if (target_us <= host_arrival_us) {
        if (out_late != NULL) {
            *out_late = ((host_arrival_us - target_us) > 5000ULL);
        }
        return host_arrival_us;
    }
    return target_us;
}

double tdc_av_clock_update_audio(TdcAvClock *clk,
                                 int64_t audio_pts_us,
                                 uint64_t estimated_playout_host_us)
{
    if (clk == NULL || !clk->video_anchored) {
        return 0.0;
    }

    /* Where video's shared clock predicts audio_pts_us should play out on host. */
    double expected_host_us = (double)audio_pts_us + clk->offset_us + clk->target_playout_delay_us;
    int64_t err_us = (int64_t)llround((double)estimated_playout_host_us - expected_host_us);

    if (!clk->av_synced) {
        clk->av_synced = true;
        clk->initial_av_offset_us = err_us;
        clk->current_av_offset_us = err_us;
        clk->av_last_update_us = estimated_playout_host_us;
        clk->av_last_error_us = err_us;
        clk->drift_ppm = 0.0;
        clk->compensation_ppm = 0.0;
        return 0.0;
    }

    /* Smooth A/V offset measurement. */
    clk->current_av_offset_us = (int64_t)llround(0.85 * (double)clk->current_av_offset_us
                                                 + 0.15 * (double)err_us);

    if (estimated_playout_host_us > clk->av_last_update_us + 250000ULL) {
        double dt_us = (double)(estimated_playout_host_us - clk->av_last_update_us);
        double derr = (double)(clk->current_av_offset_us - clk->av_last_error_us);
        double inst_ppm = (derr / dt_us) * 1000000.0;
        clk->drift_ppm = 0.8 * clk->drift_ppm + 0.2 * clamp_d(inst_ppm, -2000.0, 2000.0);
        clk->av_last_update_us = estimated_playout_host_us;
        clk->av_last_error_us = clk->current_av_offset_us;
    }

    /* Proportional + drift compensation: positive error means audio is late (speed up slightly). */
    double prop_ppm = (double)clk->current_av_offset_us * 0.01; /* 10 ms err -> 100 ppm */
    double comp = clamp_d(-(prop_ppm + clk->drift_ppm * 0.5),
                          -TDC_AV_MAX_COMP_PPM,
                          TDC_AV_MAX_COMP_PPM);
    /* Deadband under 2 ms so we avoid audible pitch micro-hunting. */
    if (llabs(clk->current_av_offset_us) < 2000LL && fabs(clk->drift_ppm) < 15.0) {
        comp = 0.0;
    }
    clk->compensation_ppm = comp;
    return comp;
}

int tdc_timerfd_create_monotonic(void)
{
    return timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC);
}

bool tdc_timerfd_wait_until_us(int tfd, uint64_t target_monotonic_us)
{
    if (tfd < 0) {
        return false;
    }
    struct itimerspec its;
    memset(&its, 0, sizeof(its));
    its.it_value.tv_sec = (time_t)(target_monotonic_us / 1000000ULL);
    its.it_value.tv_nsec = (long)((target_monotonic_us % 1000000ULL) * 1000ULL);
    if (its.it_value.tv_sec == 0 && its.it_value.tv_nsec == 0) {
        its.it_value.tv_nsec = 1;
    }
    if (timerfd_settime(tfd, TFD_TIMER_ABSTIME, &its, NULL) != 0) {
        return false;
    }
    uint64_t expirations = 0u;
    for (;;) {
        ssize_t r = read(tfd, &expirations, sizeof(expirations));
        if (r == (ssize_t)sizeof(expirations)) {
            return true;
        }
        if (r < 0 && errno == EINTR) {
            continue;
        }
        return false;
    }
}
