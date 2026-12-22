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
    clk->target_playout_delay_us =
        pacing == TDC_PACING_SMOOTH ? (double)TDC_PACING_SMOOTH_INIT_US
        : pacing == TDC_PACING_BALANCED ? (double)TDC_PACING_BALANCED_INIT_US : 0.0;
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

/* The longest delay that bursts may ask for without overflowing the queue. */
static double longest_delay(const TdcAvClock *clk)
{
    return fmin((double)TDC_PACING_SMOOTH_BURST_MAX_US,
                (double)TDC_PACING_MAX_FRAMES * clk->frame_interval_us);
}

/* Seed immediately from the stream. One missing picture must not change
 * the catch-up rate, but a sustained frame rate change should take effect. */
static void observe_interval(TdcAvClock *clk, int64_t dt)
{
    if (dt < 4000 || dt > 120000) {
        return;
    }
    if (clk->recent_intervals[0] == 0) {
        clk->recent_intervals[1] = clk->recent_intervals[2] = dt;
    }
    clk->recent_intervals[clk->interval_next] = dt;
    clk->interval_next = (clk->interval_next + 1u) % 3u;
    int64_t a = clk->recent_intervals[0];
    int64_t b = clk->recent_intervals[1];
    int64_t c = clk->recent_intervals[2];
    if (a > b) {
        int64_t tmp = a;
        a = b;
        b = tmp;
    }
    clk->frame_interval_us = (double)(c < a ? a : c > b ? b : c);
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

    if (clk->video_anchored
        && fabs(sample_offset - clk->offset_us) > (double)TDC_PACING_JUMP_RESET_US) {
        tdc_av_clock_reset(clk);
    }
    insert_offset_sample(clk, sample_offset);
    if (!clk->video_anchored) {
        clk->video_anchored = true;
        clk->offset_us = sample_offset;
    } else {
        observe_interval(clk, source_pts_us - clk->last_video_pts_us);
        double win_min;
        window_min_and_p90_spread(clk, &win_min, &clk->p90_spread_us);

        /* The first packets often arrive in a batch behind the keyframe.
         * Settle quickly, then keep the presentation phase independent of
         * changes in the estimated transit floor. */
        double floor_err = win_min - clk->offset_us;
        bool starting = clk->window_count <= 12u;
        double shift = floor_err * (starting ? 0.5 : floor_err < 0.0 ? 0.06 : 0.02);
        clk->offset_us += shift;
        if (!starting && clk->pacing != TDC_PACING_MINIMUM) {
            clk->target_playout_delay_us = clamp_d(clk->target_playout_delay_us - shift,
                clk->pacing == TDC_PACING_SMOOTH ? (double)TDC_PACING_SMOOTH_MIN_US : 0.0,
                longest_delay(clk));
        }
    }
    clk->last_video_pts_us = source_pts_us;
    clk->last_video_arrival_us = host_arrival_us;

    if (clk->pacing == TDC_PACING_MINIMUM) {
        clk->target_playout_delay_us = 0.0;
        return host_arrival_us;
    }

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

/* The delay that would have been enough for recent frames, from offset_us. */
static double required_delay(const TdcAvClock *clk)
{
    double worst = -INFINITY;
    double second = -INFINITY;
    uint32_t bursts = 0u;
    for (uint32_t i = 0u; i < clk->lag_buckets; ++i) {
        if (clk->lag_peak[i] > worst) {
            second = worst;
            worst = clk->lag_peak[i];
        } else if (clk->lag_peak[i] > second) {
            second = clk->lag_peak[i];
        }
        bursts += clk->lag_peak[i] - clk->offset_us > (double)TDC_PACING_SMOOTH_MAX_US;
    }
    /* Cover the peak reached in at least two buckets. A single stall
     * would otherwise inflate the delay for the entire window. */
    if (!isfinite(second)) {
        return clk->target_playout_delay_us;
    }
    /* Steadily bursty links (Wi-Fi power save, 100-300 ms) may buffer more.
     * The spread notices a burst at once. The count remembers it in between,
     * so that the delay does not sink before the next one arrives. */
    bool bursty = clk->p90_spread_us > 40000.0 || bursts >= TDC_PACING_BURSTS;
    return clamp_d(second - clk->offset_us + (double)TDC_PACING_MARGIN_US,
                   (double)TDC_PACING_SMOOTH_MIN_US,
                   bursty ? longest_delay(clk) : (double)TDC_PACING_SMOOTH_MAX_US);
}

static int compare_d(const void *a, const void *b)
{
    double x = *(const double *)a;
    double y = *(const double *)b;
    return (x > y) - (x < y);
}

/* The delay that covers 95% of recent frames, but at most half a period more
 * than a typical one needs. Hiding rarer or longer hitches is Smooth's job. */
static double balanced_delay(TdcAvClock *clk, double lag)
{
    clk->lag_window[clk->lag_next] = lag;
    clk->lag_next = (clk->lag_next + 1u) % TDC_AV_LAG_WINDOW;
    if (clk->lag_count < TDC_AV_LAG_WINDOW) {
        clk->lag_count++;
    }
    if (clk->lag_count == 1u || clk->lag_next % 8u == 0u) {
        double sorted[TDC_AV_LAG_WINDOW];
        uint32_t n = clk->lag_count;
        memcpy(sorted, clk->lag_window, n * sizeof(sorted[0]));
        qsort(sorted, n, sizeof(sorted[0]), compare_d);
        clk->balanced_lag = fmin(sorted[(n - 1u) * 95u / 100u] + (double)TDC_PACING_BALANCED_MARGIN_US,
                                 sorted[n / 2u] + 0.5 * clk->frame_interval_us);
    }
    return fmax(0.0, clk->balanced_lag - clk->offset_us);
}

/* Smooth: tracks the slowest frame of each recent group. */
static double smooth_delay(TdcAvClock *clk, double lag)
{
    if (clk->lag_buckets == 0u || clk->lag_frames >= TDC_AV_LAG_BUCKET_FRAMES) {
        memmove(&clk->lag_peak[1], &clk->lag_peak[0],
                (TDC_AV_LAG_BUCKETS - 1u) * sizeof(clk->lag_peak[0]));
        clk->lag_peak[0] = lag;
        clk->lag_frames = 0u;
        if (clk->lag_buckets < TDC_AV_LAG_BUCKETS) {
            clk->lag_buckets++;
        }
    } else if (lag > clk->lag_peak[0]) {
        clk->lag_peak[0] = lag;
    }
    clk->lag_frames++;
    return required_delay(clk);
}

uint64_t tdc_av_clock_frame_ready(TdcAvClock *clk,
                                  int64_t source_pts_us,
                                  uint64_t decoded_us,
                                  uint64_t render_us)
{
    uint64_t finished_us = decoded_us + render_us;
    if (clk == NULL || !clk->video_anchored || clk->pacing == TDC_PACING_MINIMUM) {
        return finished_us;
    }

    /* A cold GPU submission and the first packet burst are not
     * representative of steady-state rendering or transport latency. */
    if (clk->window_count <= 8u) {
        double target = (double)source_pts_us + clk->offset_us + clk->target_playout_delay_us;
        return target > (double)finished_us ? (uint64_t)llround(target) : finished_us;
    }
    double lag = (double)finished_us - (double)source_pts_us;
    bool smooth = clk->pacing == TDC_PACING_SMOOTH;
    double delay = clk->target_playout_delay_us;
    double want = smooth ? smooth_delay(clk, lag) : balanced_delay(clk, lag);
    double reached = lag - clk->offset_us;
    if (want > delay) {
        /* A late frame has already stretched the picture. Continue from there
         * instead of rushing the following frames back to the old schedule.
         * Balanced expects the odd late frame and keeps its schedule.
         * Otherwise grow by at most 3% of a frame, which is not visible. */
        double step = 0.03 * clk->frame_interval_us;
        if (smooth && reached > delay) {
            step = fmax(step, reached - delay);
        }
        delay = fmin(want, delay + step);
    } else {
        delay = fmax(want, delay - 0.008 * clk->frame_interval_us);
    }
    clk->target_playout_delay_us = delay;

    double target = (double)source_pts_us + clk->offset_us + delay;
    return target > (double)finished_us ? (uint64_t)llround(target) : finished_us;
}

/* Least audio that any recent read would have left over. */
static int64_t observe_spare(TdcAvClock *clk, int64_t spare_us)
{
    if (clk->spare_buckets == 0u || clk->spare_blocks >= TDC_AV_SPARE_BUCKET_BLOCKS) {
        memmove(&clk->spare_us[1], &clk->spare_us[0],
                (TDC_AV_SPARE_BUCKETS - 1u) * sizeof(clk->spare_us[0]));
        clk->spare_us[0] = TDC_AV_AUDIO_SPARE_UNKNOWN;
        clk->spare_blocks = 0u;
        if (clk->spare_buckets < TDC_AV_SPARE_BUCKETS) {
            clk->spare_buckets++;
        }
    }
    clk->spare_blocks++;
    if (spare_us < clk->spare_us[0]) {
        clk->spare_us[0] = spare_us;
    }
    int64_t least = TDC_AV_AUDIO_SPARE_UNKNOWN;
    for (uint32_t i = 0u; i < clk->spare_buckets; ++i) {
        if (clk->spare_us[i] < least) {
            least = clk->spare_us[i];
        }
    }
    return least;
}

double tdc_av_clock_update_audio(TdcAvClock *clk,
                                 int64_t audio_pts_us,
                                 uint64_t estimated_playout_host_us,
                                 int64_t spare_us)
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
    /* Never speed up into an empty buffer, and refill one that is too low. */
    int64_t least = observe_spare(clk, spare_us);
    if (least != TDC_AV_AUDIO_SPARE_UNKNOWN) {
        double refill = (double)(TDC_AV_AUDIO_SPARE_US - least) * 0.1; /* 1 ms short -> 100 ppm */
        comp = clamp_d(fmax(comp, refill), -TDC_AV_MAX_COMP_PPM, TDC_AV_MAX_COMP_PPM);
    }
    clk->compensation_ppm = comp;
    return comp;
}

int64_t tdc_av_clock_audio_skip(TdcAvClock *clk, int64_t frozen_us)
{
    if (clk == NULL || clk->spare_buckets == 0u) {
        return 0;
    }
    if (frozen_us > 0) {
        /* What was left over before the freeze no longer applies. */
        clk->frozen_us += frozen_us;
        clk->spare_buckets = 0u;
        return 0;
    }

    int64_t surplus = 0;
    if (clk->calm_blocks == 0u || clk->spare_us[0] < clk->calm_spare_us) {
        clk->calm_spare_us = clk->spare_us[0];
    }
    if (++clk->calm_blocks >= TDC_AV_CALM_BLOCKS) {
        if (clk->calm_spare_us != TDC_AV_AUDIO_SPARE_UNKNOWN) {
            surplus = clk->calm_spare_us - TDC_AV_AUDIO_SPARE_US;
        }
        clk->calm_blocks = 0u;
    }
    if (clk->frozen_us > 0 && clk->spare_buckets >= 2u) {
        int64_t least = clk->spare_us[0] < clk->spare_us[1] ? clk->spare_us[0] : clk->spare_us[1];
        if (least != TDC_AV_AUDIO_SPARE_UNKNOWN) {
            least -= TDC_AV_AUDIO_SPARE_US;
            surplus = least < clk->frozen_us ? least : clk->frozen_us;
            clk->frozen_us = 0;
        }
    }
    if (surplus > clk->current_av_offset_us) {
        surplus = clk->current_av_offset_us;
    }
    if (surplus < TDC_AV_AUDIO_SKIP_US) {
        return 0;
    }
    clk->spare_buckets = 0u;
    clk->calm_blocks = 0u;
    clk->current_av_offset_us -= surplus;
    clk->av_last_error_us -= surplus;
    return surplus;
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
