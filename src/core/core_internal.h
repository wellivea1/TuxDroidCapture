#ifndef TDC_CORE_INTERNAL_H
#define TDC_CORE_INTERNAL_H

#include "tdc/state.h"
#include "tdc/backend.h"

/* Only public pairing metadata is retained here. Credential ownership
 * passes from the dispatch stack directly to the backend. */
typedef struct TdcWirelessContext {
    char qr_instance[TDC_QR_INSTANCE_MAX];
    char guid[TDC_GUID_MAX];
    TdcDeviceId identity;
    bool identity_verified;
    bool has_pair_endpoint;
    TdcEndpoint pair_endpoint;
    bool has_connect_endpoint;
    TdcEndpoint connect_endpoint;
    bool explicit_connect;
    TdcEndpointId requested_connect_id;
} TdcWirelessContext;

struct TdcController {
    TdcStateSnapshot state;
    TdcBackend *backend;
    TdcRevision operation_serial;
    TdcTransportKey transport_serial;
    uint64_t now_us;
    TdcWirelessContext wireless;
    TdcDevice reconnect_device;
    TdcStartOptions start_options;
    TdcRequestKind diagnostic_request;
    bool shutdown_sent;
};

static inline uint64_t tdc_core_next(uint64_t value)
{
    return value == UINT64_MAX ? UINT64_C(1) : value + UINT64_C(1);
}

static inline uint64_t tdc_core_deadline(uint64_t now, uint64_t delay)
{
    return delay > UINT64_MAX - now ? UINT64_MAX : now + delay;
}

bool tdc_core_text(const char *text, size_t capacity, bool allow_empty);

TdcError tdc_core_submit(TdcController *controller,
                         TdcOperationKind operation,
                         TdcRequest *request);

void tdc_core_end(TdcController *controller,
                  TdcOperationKind operation,
                  bool cancel);

TdcError tdc_core_select(TdcController *controller, size_t index);

bool tdc_pair_busy(const TdcStateSnapshot *state);

TdcError tdc_pair_dispatch(TdcController *controller,
                           const TdcCommand *command,
                           TdcPairingSecret **secret);

TdcError tdc_pair_receive(TdcController *controller,
                          const TdcEvent *event);

TdcError tdc_pair_refresh(TdcController *controller);

void tdc_pair_finish(TdcController *controller,
                     TdcPairStage stage,
                     TdcError error,
                     bool cancel);

TdcError tdc_reconnect_schedule(TdcController *controller);

TdcError tdc_reconnect_target(TdcController *controller,
                              size_t *out_index);

#endif
