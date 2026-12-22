#define _GNU_SOURCE

#include "timing_csv.h"

#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

struct TdcTimingCsv {
    pthread_mutex_t mu;
    FILE           *capture_fp;
    FILE           *preview_fp;
    FILE           *receiver_fp;
    uint64_t        rows;
};

static FILE *open_csv_with_header(const char *dir, const char *name, const char *header)
{
    char path[4096];
    int n = snprintf(path, sizeof(path), "%s/%s", dir, name);
    if (n <= 0 || (size_t)n >= sizeof(path)) {
        return NULL;
    }
    FILE *fp = fopen(path, "w");
    if (fp == NULL) {
        return NULL;
    }
    if (fputs(header, fp) == EOF) {
        fclose(fp);
        return NULL;
    }
    return fp;
}

TdcTimingCsv *tdc_timing_csv_open(const char *directory)
{
    if (directory == NULL || directory[0] == '\0') {
        return NULL;
    }
    if (mkdir(directory, 0700) != 0 && errno != EEXIST) {
        return NULL;
    }

    TdcTimingCsv *csv = (TdcTimingCsv *)calloc(1u, sizeof(*csv));
    if (csv == NULL) {
        return NULL;
    }
    if (pthread_mutex_init(&csv->mu, NULL) != 0) {
        free(csv);
        return NULL;
    }

    csv->capture_fp = open_csv_with_header(
        directory, "capture.csv",
        "session,frame,packet_ms,decode_start_ms,decode_end_ms,convert_end_ms,"
        "publish_ms,source_gap_ms,queue_dropped,queue_late,"
        "source_pts_ms,target_ms,queued,render_start_ms,output_frame,output_ms\n");
    csv->preview_fp = open_csv_with_header(
        directory, "preview.csv",
        "session,frame,ok,copy_start_ms,copy_end_ms,present_start_ms,present_end_ms\n");
    csv->receiver_fp = open_csv_with_header(
        directory, "receiver.csv",
        "callback_ms\n");

    if (csv->capture_fp == NULL || csv->preview_fp == NULL || csv->receiver_fp == NULL) {
        tdc_timing_csv_close(csv);
        return NULL;
    }
    return csv;
}

void tdc_timing_csv_close(TdcTimingCsv *csv)
{
    if (csv == NULL) {
        return;
    }
    pthread_mutex_lock(&csv->mu);
    if (csv->capture_fp != NULL) {
        fflush(csv->capture_fp);
        fclose(csv->capture_fp);
        csv->capture_fp = NULL;
    }
    if (csv->preview_fp != NULL) {
        fflush(csv->preview_fp);
        fclose(csv->preview_fp);
        csv->preview_fp = NULL;
    }
    if (csv->receiver_fp != NULL) {
        fflush(csv->receiver_fp);
        fclose(csv->receiver_fp);
        csv->receiver_fp = NULL;
    }
    pthread_mutex_unlock(&csv->mu);
    pthread_mutex_destroy(&csv->mu);
    free(csv);
}

bool tdc_timing_csv_write_capture(TdcTimingCsv *csv, const TdcCaptureTimingRow *row)
{
    if (csv == NULL || row == NULL) {
        return false;
    }
    pthread_mutex_lock(&csv->mu);
    bool ok = false;
    if (csv->capture_fp != NULL) {
        int n;
        if (isfinite(row->source_gap_ms)) {
            n = fprintf(csv->capture_fp,
                        "%llu,%llu,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%llu,%llu,%.3f,%.3f,%llu,%.3f,%llu,%.3f\n",
                        (unsigned long long)row->session,
                        (unsigned long long)row->frame,
                        row->packet_ms,
                        row->decode_start_ms,
                        row->decode_end_ms,
                        row->convert_end_ms,
                        row->publish_ms,
                        row->source_gap_ms,
                        (unsigned long long)row->queue_dropped,
                        (unsigned long long)row->queue_late,
                        row->source_pts_ms, row->target_ms,
                        (unsigned long long)row->queued, row->render_start_ms,
                        (unsigned long long)row->output_frame, row->output_ms);
        } else {
            n = fprintf(csv->capture_fp,
                        "%llu,%llu,%.3f,%.3f,%.3f,%.3f,%.3f,,%llu,%llu,%.3f,%.3f,%llu,%.3f,%llu,%.3f\n",
                        (unsigned long long)row->session,
                        (unsigned long long)row->frame,
                        row->packet_ms,
                        row->decode_start_ms,
                        row->decode_end_ms,
                        row->convert_end_ms,
                        row->publish_ms,
                        (unsigned long long)row->queue_dropped,
                        (unsigned long long)row->queue_late,
                        row->source_pts_ms, row->target_ms,
                        (unsigned long long)row->queued, row->render_start_ms,
                        (unsigned long long)row->output_frame, row->output_ms);
        }
        if (n > 0) {
            csv->rows++;
            ok = true;
        }
    }
    pthread_mutex_unlock(&csv->mu);
    return ok;
}

bool tdc_timing_csv_write_preview(TdcTimingCsv *csv, const TdcPreviewTimingRow *row)
{
    if (csv == NULL || row == NULL) {
        return false;
    }
    pthread_mutex_lock(&csv->mu);
    bool ok = false;
    if (csv->preview_fp != NULL) {
        int n = fprintf(csv->preview_fp,
                        "%llu,%llu,%d,%.3f,%.3f,%.3f,%.3f\n",
                        (unsigned long long)row->session,
                        (unsigned long long)row->frame,
                        row->ok ? 1 : 0,
                        row->copy_start_ms,
                        row->copy_end_ms,
                        row->present_start_ms,
                        row->present_end_ms);
        if (n > 0) {
            csv->rows++;
            ok = true;
        }
    }
    pthread_mutex_unlock(&csv->mu);
    return ok;
}

bool tdc_timing_csv_write_receiver(TdcTimingCsv *csv, double callback_ms)
{
    if (csv == NULL) {
        return false;
    }
    pthread_mutex_lock(&csv->mu);
    bool ok = false;
    if (csv->receiver_fp != NULL) {
        int n = fprintf(csv->receiver_fp, "%.3f\n", callback_ms);
        if (n > 0) {
            csv->rows++;
            ok = true;
        }
    }
    pthread_mutex_unlock(&csv->mu);
    return ok;
}

uint64_t tdc_timing_csv_row_count(const TdcTimingCsv *csv)
{
    if (csv == NULL) {
        return 0u;
    }
    return csv->rows;
}
