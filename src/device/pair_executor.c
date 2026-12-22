#define _GNU_SOURCE

#include "adb_client.h"
#include "platform_internal.h"
#include "process.h"

#include <string.h>

/*
 * Secure ADB wireless pairing executor (owned by Agent A).
 *
 * Security guarantee:
 *   - Consumes *secret_slot exactly once via tdc_pairing_secret_consume_to_stdin().
 *   - Passes pairing code/password ONLY via child stdin pipe (NEVER argv).
 *   - Scrubs the stack stdin buffer with explicit_bzero() immediately after
 *     tdc_process_run_capture() returns, on EVERY path.
 */
TdcError tdc_adb_pair_execute(const char *adb_exe,
                              const TdcEndpoint *endpoint,
                              TdcPairingSecret **secret_slot,
                              int timeout_ms,
                              const volatile int *cancel_flag,
                              TdcAdbPairResult *out_result)
{
    char stdin_line[TDC_QR_PASSWORD_MAX + 4u];
    size_t stdin_len = 0u;
    memset(stdin_line, 0, sizeof(stdin_line));

    /* Always consume and scrub the secret handle even if arguments are invalid. */
    bool have_secret = tdc_pairing_secret_consume_to_stdin(secret_slot,
                                                           stdin_line,
                                                           sizeof(stdin_line),
                                                           &stdin_len);
    if (!have_secret || endpoint == NULL || out_result == NULL) {
        tdc_secure_zero(stdin_line, sizeof(stdin_line));
        return TDC_ERR_INVALID_ARGUMENT;
    }

    char target[TDC_HOST_MAX + 32u];
    if (!tdc_adb_format_endpoint(endpoint, target, sizeof(target))) {
        tdc_secure_zero(stdin_line, sizeof(stdin_line));
        return TDC_ERR_INVALID_ARGUMENT;
    }

    const char *exe = tdc_adb_resolve_exe(adb_exe);
    const char *argv[] = {exe, "pair", target, NULL};
    char out[4096];
    char err[2048];
    TdcProcessCaptureResult res;

    bool spawned = tdc_process_run_capture(argv,
                                           (const uint8_t *)stdin_line,
                                           stdin_len,
                                           (timeout_ms > 0) ? timeout_ms : 15000,
                                           cancel_flag,
                                           out, sizeof(out),
                                           err, sizeof(err),
                                           &res);

    /* Immediately erase stack copy of credential before inspecting output. */
    tdc_secure_zero(stdin_line, sizeof(stdin_line));

    if (!spawned) {
        return TDC_ERR_ADB_MISSING;
    }
    if (res.canceled) {
        return TDC_ERR_CANCELED;
    }
    if (res.timed_out) {
        return TDC_ERR_TIMEOUT;
    }

    /* Combine stdout and stderr: `adb pair` writes "Enter pairing code: " to
     * stdout and often prints failure diagnostics to stderr. */
    char combined[sizeof(out) + sizeof(err) + 2u];
    size_t combined_len = 0u;
    if (res.stdout_len > 0u) {
        size_t n = (res.stdout_len < sizeof(out)) ? res.stdout_len : (sizeof(out) - 1u);
        memcpy(combined + combined_len, out, n);
        combined_len += n;
    }
    if (res.stderr_len > 0u) {
        if (combined_len > 0u && combined[combined_len - 1u] != '\n') {
            combined[combined_len++] = '\n';
        }
        size_t n = (res.stderr_len < sizeof(err)) ? res.stderr_len : (sizeof(err) - 1u);
        memcpy(combined + combined_len, err, n);
        combined_len += n;
    }
    combined[combined_len] = '\0';

    return tdc_adb_parse_pair(combined, combined_len, out_result);
}
