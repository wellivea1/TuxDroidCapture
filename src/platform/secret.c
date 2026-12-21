#define _DEFAULT_SOURCE

#include "platform_internal.h"
#include "tdc/device.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>

struct TdcPairingSecret {
    TdcPairMethod method;
    char          value[TDC_QR_PASSWORD_MAX];
};

void tdc_secure_zero(void *ptr, size_t len) {
    if (ptr == NULL || len == 0u) {
        return;
    }
    explicit_bzero(ptr, len);
}

static bool fill_random_bytes(uint8_t *buf, size_t len) {
    size_t got = 0u;
    while (got < len) {
        ssize_t r = getrandom(buf + got, len - got, 0u);
        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        got += (size_t)r;
    }
    return true;
}

bool tdc_random_alnum(char *out, size_t len) {
    static const char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    const size_t alpha_len = sizeof(alphabet) - 1u; /* 62 */
    const uint8_t reject_limit = (uint8_t)(256u - (256u % alpha_len)); /* 248 */

    if (out == NULL) {
        return false;
    }
    size_t produced = 0u;
    uint8_t raw[64];
    while (produced < len) {
        if (!fill_random_bytes(raw, sizeof(raw))) {
            tdc_secure_zero(out, len);
            tdc_secure_zero(raw, sizeof(raw));
            return false;
        }
        for (size_t i = 0u; i < sizeof(raw) && produced < len; i++) {
            if (raw[i] < reject_limit) {
                out[produced++] = alphabet[raw[i] % alpha_len];
            }
        }
    }
    tdc_secure_zero(raw, sizeof(raw));
    out[len] = '\0';
    return true;
}

TdcError tdc_pairing_secret_from_code(char code[TDC_PAIR_CODE_MAX],
                                      TdcPairingSecret **out_secret) {
    if (out_secret != NULL) {
        *out_secret = NULL;
    }
    if (code == NULL || out_secret == NULL) {
        if (code != NULL) {
            tdc_secure_zero(code, TDC_PAIR_CODE_MAX);
        }
        return TDC_ERR_INVALID_ARGUMENT;
    }

    bool valid = (code[6] == '\0');
    for (size_t i = 0u; valid && i < 6u; i++) {
        if (code[i] < '0' || code[i] > '9') {
            valid = false;
        }
    }
    if (!valid) {
        tdc_secure_zero(code, TDC_PAIR_CODE_MAX);
        return TDC_ERR_MALFORMED;
    }

    TdcPairingSecret *sec = calloc(1u, sizeof(*sec));
    if (sec == NULL) {
        tdc_secure_zero(code, TDC_PAIR_CODE_MAX);
        return TDC_ERR_NO_MEMORY;
    }
    sec->method = TDC_PAIR_CODE;
    memcpy(sec->value, code, 7u);
    tdc_secure_zero(code, TDC_PAIR_CODE_MAX);
    *out_secret = sec;
    return TDC_OK;
}

TdcError tdc_pairing_secret_create_qr(char out_instance[TDC_QR_INSTANCE_MAX],
                                      TdcQrPayloadConsumer consume_payload,
                                      void *user_data,
                                      TdcPairingSecret **out_secret) {
    if (out_secret != NULL) {
        *out_secret = NULL;
    }
    if (out_instance == NULL || consume_payload == NULL || out_secret == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    char suffix[11];
    char password[TDC_QR_PASSWORD_MAX];
    char payload[TDC_QR_PAYLOAD_MAX];
    memset(suffix, 0, sizeof(suffix));
    memset(password, 0, sizeof(password));
    memset(payload, 0, sizeof(payload));

    if (!tdc_random_alnum(suffix, 10u) || !tdc_random_alnum(password, 16u)) {
        tdc_secure_zero(suffix, sizeof(suffix));
        tdc_secure_zero(password, sizeof(password));
        return TDC_ERR_INTERNAL;
    }

    int inst_n = snprintf(out_instance, TDC_QR_INSTANCE_MAX, "studio-%s", suffix);
    int pay_n  = snprintf(payload, sizeof(payload), "WIFI:T:ADB;S:%s;P:%s;;",
                          out_instance, password);
    tdc_secure_zero(suffix, sizeof(suffix));
    if (inst_n < 0 || (size_t)inst_n >= TDC_QR_INSTANCE_MAX
        || pay_n < 0 || (size_t)pay_n >= sizeof(payload)) {
        tdc_secure_zero(password, sizeof(password));
        tdc_secure_zero(payload, sizeof(payload));
        out_instance[0] = '\0';
        return TDC_ERR_INTERNAL;
    }

    TdcError cb_err = consume_payload(payload, (size_t)pay_n, user_data);
    tdc_secure_zero(payload, sizeof(payload));
    if (cb_err != TDC_OK) {
        tdc_secure_zero(password, sizeof(password));
        out_instance[0] = '\0';
        return cb_err;
    }

    TdcPairingSecret *sec = calloc(1u, sizeof(*sec));
    if (sec == NULL) {
        tdc_secure_zero(password, sizeof(password));
        out_instance[0] = '\0';
        return TDC_ERR_NO_MEMORY;
    }
    sec->method = TDC_PAIR_QR;
    memcpy(sec->value, password, 17u);
    tdc_secure_zero(password, sizeof(password));
    *out_secret = sec;
    return TDC_OK;
}

TdcPairingSecret *tdc_pairing_secret_take(TdcPairingSecret **source) {
    if (source == NULL) {
        return NULL;
    }
    TdcPairingSecret *sec = *source;
    *source = NULL;
    return sec;
}

void tdc_pairing_secret_scrub(TdcPairingSecret *secret) {
    if (secret == NULL) {
        return;
    }
    tdc_secure_zero(secret, sizeof(*secret));
    free(secret);
}

bool tdc_pairing_secret_consume_to_stdin(struct TdcPairingSecret **secret_slot,
                                         char *out_stdin_line,
                                         size_t out_cap,
                                         size_t *out_len) {
    if (out_len != NULL) {
        *out_len = 0u;
    }
    TdcPairingSecret *sec = tdc_pairing_secret_take(secret_slot);
    if (sec == NULL) {
        return false;
    }
    if (out_stdin_line == NULL || out_cap < 2u) {
        tdc_pairing_secret_scrub(sec);
        return false;
    }
    size_t slen = strlen(sec->value);
    if (slen == 0u || slen + 2u > out_cap) {
        tdc_pairing_secret_scrub(sec);
        return false;
    }
    memcpy(out_stdin_line, sec->value, slen);
    out_stdin_line[slen] = '\n';
    out_stdin_line[slen + 1u] = '\0';
    if (out_len != NULL) {
        *out_len = slen + 1u;
    }
    tdc_pairing_secret_scrub(sec);
    return true;
}
