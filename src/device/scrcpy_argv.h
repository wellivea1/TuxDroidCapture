#ifndef TDC_SCRCPY_ARGV_H
#define TDC_SCRCPY_ARGV_H

#include "tdc/profiles.h"

#include <stdbool.h>
#include <stddef.h>

/*
 * Deterministic TdcLaunchPlan -> scrcpy-tdc argv builder (owned by Agent A).
 *
 * Uses zero shell interpolation and produces a NULL-terminated argv array
 * backed by an owned string pool inside TdcScrcpyArgv.
 */

#define TDC_SCRCPY_MAX_ARGS     48u
#define TDC_SCRCPY_POOL_BYTES 8192u

typedef struct TdcScrcpyArgv {
    const char *argv[TDC_SCRCPY_MAX_ARGS];
    size_t      argc;
    char        pool[TDC_SCRCPY_POOL_BYTES];
    size_t      pool_used;
} TdcScrcpyArgv;

TdcError tdc_scrcpy_build_argv(const char *scrcpy_exe,
                               const TdcLaunchPlan *plan,
                               int export_fd,
                               TdcScrcpyArgv *out_argv);

#endif /* TDC_SCRCPY_ARGV_H */
