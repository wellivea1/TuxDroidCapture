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

    const char *parse_src = (res.stdout_len > 0u) ? out : err;
    size_t parse_len = (res.stdout_len > 0u) ? res.stdout_len : res.stderr_len;
    return tdc_adb_parse_pair(parse_src, parse_len, out_result);
}
