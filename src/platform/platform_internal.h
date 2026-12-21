#ifndef TDC_PLATFORM_INTERNAL_H
#define TDC_PLATFORM_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Monotonic host clock in nanoseconds / milliseconds (CLOCK_MONOTONIC). */
uint64_t tdc_clock_monotonic_ns(void);
double   tdc_clock_monotonic_ms(void);

/* Securely scrubs transient secret memory (explicit_bzero / volatile fallback). */
void tdc_secure_zero(void *ptr, size_t len);

/* Cryptographically random ASCII alphanumeric string (null-terminated, len chars). */
bool tdc_random_alnum(char *out, size_t len);

/* Forward declaration for one-shot stdin secret export (used ONLY by pair_executor.c). */
struct TdcPairingSecret;

/* Consumes *secret_slot, writes "<secret>\n" into out_stdin_line, and scrubs/frees
 * the secret allocation immediately. Caller MUST tdc_secure_zero(out_stdin_line, out_cap)
 * immediately after writing to the child stdin pipe. */
bool tdc_pairing_secret_consume_to_stdin(struct TdcPairingSecret **secret_slot,
                                         char *out_stdin_line,
                                         size_t out_cap,
                                         size_t *out_len);

#endif /* TDC_PLATFORM_INTERNAL_H */
