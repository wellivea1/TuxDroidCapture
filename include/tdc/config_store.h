#ifndef TDC_CONFIG_STORE_H
#define TDC_CONFIG_STORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * POSIX/XDG persistence storage backend (owned by Agent A).
 *
 * Pure schema serialization, validation, and migration live in
 * src/core/config_schema.c (Agent B). This module handles only filesystem
 * path resolution, mode 0600 atomic replacement, and pre-migration backups.
 */

#define TDC_STORE_PATH_MAX    1024u
#define TDC_STORE_ERROR_MAX   256u
#define TDC_STORE_MAX_BYTES   (1024u * 1024u)

typedef enum TdcStoreStatus {
    TDC_STORE_OK = 0,
    TDC_STORE_NOT_FOUND,
    TDC_STORE_TOO_LARGE,
    TDC_STORE_IO_ERROR,
    TDC_STORE_INVALID_ARG
} TdcStoreStatus;

/* Resolves $XDG_CONFIG_HOME/tuxdroid-capture/config.toml (or ~/.config/...). */
TdcStoreStatus tdc_config_store_default_path(char out_path[TDC_STORE_PATH_MAX],
                                             char out_err[TDC_STORE_ERROR_MAX]);

/* Reads up to TDC_STORE_MAX_BYTES into a heap-allocated NUL-terminated buffer.
 * Caller releases *out_data with free(). Returns TDC_STORE_NOT_FOUND if absent. */
TdcStoreStatus tdc_config_store_read(const char *path,
                                     char **out_data,
                                     size_t *out_len,
                                     char out_err[TDC_STORE_ERROR_MAX]);

/* Atomically writes bytes with mode 0600: creates parent dirs (0700), writes
 * <path>.tmp.<pid>, fsyncs file, renames over <path>, and fsyncs parent dir. */
TdcStoreStatus tdc_config_store_write_atomic(const char *path,
                                             const char *data,
                                             size_t len,
                                             char out_err[TDC_STORE_ERROR_MAX]);

/* Creates <path>.v<from_version>.bak if not already present (O_CREAT|O_EXCL). */
TdcStoreStatus tdc_config_store_backup(const char *path,
                                       uint32_t from_version,
                                       char out_err[TDC_STORE_ERROR_MAX]);

#endif /* TDC_CONFIG_STORE_H */
