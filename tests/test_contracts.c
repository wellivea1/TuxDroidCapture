#include "tdc/types.h"
#include "tdc/revisions.h"
#include "tdc/device.h"
#include "tdc/profiles.h"
#include "tdc/composition.h"
#include "tdc/diagnostics.h"
#include "tdc/config.h"
#include "tdc/commands.h"
#include "tdc/events.h"
#include "tdc/state.h"
#include "tdc/protocol.h"
#include "tdc/config_store.h"
#include "tdc/preview.h"
#include "tdc/outputs.h"
#include "tdc/backend.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static TdcError capture_qr_payload(const char payload[TDC_QR_PAYLOAD_MAX],
                                   size_t length,
                                   void *user_data) {
    int *called = (int *)user_data;
    *called = 1;
    assert(length > 25u && length < TDC_QR_PAYLOAD_MAX);
    assert(strncmp(payload, "WIFI:T:ADB;S:studio-", 20u) == 0);
    assert(strstr(payload, ";P:") != NULL);
    assert(length >= 2u && payload[length - 2u] == ';' && payload[length - 1u] == ';');
    return TDC_OK;
}

int main(void) {
    /* Reconciled setting timing contract (ARCHITECTURE.md §7.3 & UI_SPEC.md §5.5). */
    assert(tdc_setting_timing(TDC_SETTING_DEVICE) == TDC_TIMING_STOP_REQUIRED);
    assert(tdc_setting_timing(TDC_SETTING_VIDEO_SOURCE) == TDC_TIMING_STOP_REQUIRED);
    assert(tdc_setting_timing(TDC_SETTING_CAMERA) == TDC_TIMING_RESTART);
    assert(tdc_setting_timing(TDC_SETTING_AUDIO_SOURCE) == TDC_TIMING_RESTART);
    assert(tdc_setting_timing(TDC_SETTING_OUTPUT_ROTATION) == TDC_TIMING_LIVE);
    assert(tdc_setting_timing(TDC_SETTING_PREVIEW_SCALER) == TDC_TIMING_LIVE);
    assert(tdc_setting_timing(TDC_SETTING_OUTPUT_SCALER) == TDC_TIMING_LIVE);
    assert(tdc_setting_timing(TDC_SETTING_MUTE_OUTPUT) == TDC_TIMING_LIVE);
    assert(tdc_setting_timing(TDC_SETTING_PREFERRED_OUTPUT_FORMAT) == TDC_TIMING_NEXT_START);
    assert(tdc_setting_timing(TDC_SETTING_PRESENTATION_PACING) == TDC_TIMING_NEXT_START);
    assert(tdc_setting_timing(TDC_SETTING_ADB_OVERRIDE) == TDC_TIMING_APPLY_IDLE);

    /* Revision token equality */
    TdcPreviewToken p1 = {1u, 2u, 3u, 4u};
    TdcPreviewToken p2 = {1u, 2u, 3u, 4u};
    TdcPreviewToken p3 = {1u, 2u, 3u, 5u};
    assert(tdc_preview_token_equal(p1, p2));
    assert(!tdc_preview_token_equal(p1, p3));

    /* Transient pairing secret scrubbing & one-shot move semantics */
    char code[TDC_PAIR_CODE_MAX] = "012345";
    TdcPairingSecret *sec = NULL;
    assert(tdc_pairing_secret_from_code(code, &sec) == TDC_OK);
    assert(sec != NULL);
    for (size_t i = 0u; i < sizeof(code); i++) {
        assert(code[i] == 0);
    }
    TdcPairingSecret *moved = tdc_pairing_secret_take(&sec);
    assert(sec == NULL && moved != NULL);
    tdc_pairing_secret_scrub(moved);

    /* Reject malformed 6-digit code and still scrub source buffer */
    char bad[TDC_PAIR_CODE_MAX] = "12a456";
    assert(tdc_pairing_secret_from_code(bad, &sec) == TDC_ERR_MALFORMED);
    assert(sec == NULL);
    for (size_t i = 0u; i < sizeof(bad); i++) {
        assert(bad[i] == 0);
    }

    /* Ephemeral QR pairing secret generation */
    char inst[TDC_QR_INSTANCE_MAX];
    int qr_called = 0;
    assert(tdc_pairing_secret_create_qr(inst, capture_qr_payload, &qr_called, &sec) == TDC_OK);
    assert(qr_called == 1 && sec != NULL);
    assert(strncmp(inst, "studio-", 7u) == 0 && strlen(inst) == 17u);
    tdc_pairing_secret_scrub(sec);

    printf("test_contracts (all 15 frozen headers): PASS\n");
    return 0;
}
