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
    } else {
        double raw_err = sample_offset - clk->offset_us;
        if (fabs(raw_err) > (double)TDC_PACING_JUMP_RESET_US) {
            /* Major PTS discontinuity / clock jump: re-anchor cleanly. */
            clk->offset_us = sample_offset;
            clk->jitter_ewma_us = 0.0;
        } else {
            /* Track arrival jitter (positive = later than expected) and drift slowly.
             * Never snap offset backwards aggressively on an early burst packet. */
            double abs_err = fabs(raw_err);
            clk->jitter_ewma_us = 0.92 * clk->jitter_ewma_us + 0.08 * abs_err;
            /* Asymmetric slow PLL: pull down slightly faster than up to stay near min transit. */
            double alpha = (raw_err < 0.0) ? 0.05 : 0.015;
            clk->offset_us += alpha * raw_err;
        }
        clk->last_video_pts_us = source_pts_us;
        clk->last_video_arrival_us = host_arrival_us;
    }

    if (clk->pacing == TDC_PACING_MINIMUM) {
        clk->target_playout_delay_us = 0.0;
        return host_arrival_us;
    }

    /* Smooth pacing: slowly adapt target_playout_delay toward 2.5 * jitter_ewma + 4 ms. */
    double desired = clamp_d(clk->jitter_ewma_us * 2.5 + 4000.0,
                             (double)TDC_PACING_SMOOTH_MIN_US,
                             (double)TDC_PACING_SMOOTH_MAX_US);
    double adapt = (desired > clk->target_playout_delay_us) ? 0.10 : 0.02;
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
