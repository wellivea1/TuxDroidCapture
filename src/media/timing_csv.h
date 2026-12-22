#ifndef TDC_TIMING_CSV_H
#define TDC_TIMING_CSV_H

#include <stdbool.h>
#include <stdint.h>

/*
 * Opt-in numeric timing CSV writer compatible with scripts/plot-timing.py
 * (owned by Agent A).
 *
 * Emits capture.csv, preview.csv, and receiver.csv into a caller-supplied
 * directory using monotonic milliseconds only (never PII, serials, or wall clock).
 */

typedef struct TdcTimingCsv TdcTimingCsv;

typedef struct TdcCaptureTimingRow {
    uint64_t session;
    uint64_t frame;
    double   packet_ms;
    double   decode_start_ms;
    double   decode_end_ms;
    double   convert_end_ms;
    double   publish_ms;
    double   source_gap_ms; /* NaN if first frame */
    uint64_t queue_dropped;
    uint64_t queue_late;
    double   source_pts_ms;
    double   target_ms;     /* Scheduled publication */
    uint64_t queued;        /* Decoded frames waiting behind this one */
    double   render_start_ms;
    uint64_t output_frame;  /* Picture offered to outputs after sync delay, or 0 */
    double   output_ms;     /* End of output handoff, NaN if none */
} TdcCaptureTimingRow;

typedef struct TdcPreviewTimingRow {
    uint64_t session;
    uint64_t frame;
    bool     ok;               /* The compositor confirmed presentation */
    double   copy_start_ms;
    double   copy_end_ms;
    double   present_start_ms; /* Start of the GTK frame that drew it */
    double   present_end_ms;   /* Reported presentation time */
} TdcPreviewTimingRow;

TdcTimingCsv *tdc_timing_csv_open(const char *directory);
void          tdc_timing_csv_close(TdcTimingCsv *csv);

bool     tdc_timing_csv_write_capture(TdcTimingCsv *csv, const TdcCaptureTimingRow *row);
bool     tdc_timing_csv_write_preview(TdcTimingCsv *csv, const TdcPreviewTimingRow *row);
bool     tdc_timing_csv_write_receiver(TdcTimingCsv *csv, double callback_ms);
uint64_t tdc_timing_csv_row_count(const TdcTimingCsv *csv);

#endif /* TDC_TIMING_CSV_H */
