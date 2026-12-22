#include "core_internal.h"

#include <stdio.h>
#include <string.h>

#define TDC_RECONNECT_LIMIT       5u
#define TDC_RECONNECT_WINDOW_US   UINT64_C(30000000)
#define TDC_RECONNECT_INITIAL_US  UINT64_C(500000)
#define TDC_RECONNECT_MAX_US      UINT64_C(8000000)

bool tdc_pair_busy(const TdcStateSnapshot *state)
{
    if (state == NULL) {
        return false;
    }

    switch (state->pairing.stage) {
    case TDC_PAIR_WAITING_FOR_SERVICE:
    case TDC_PAIR_PAIRING:
    case TDC_PAIR_CHECKING_AUTO_CONNECT:
    case TDC_PAIR_CHOOSING_ENDPOINT:
    case TDC_PAIR_CONNECTING:
    case TDC_PAIR_WAITING_FOR_AUTHORIZATION:
        return true;
    default:
        return false;
    }
}

void tdc_pair_finish(TdcController *controller,
                     TdcPairStage stage,
                     TdcError error,
                     bool cancel)
{
    TdcPairProgress *progress = &controller->state.pairing;

    tdc_core_end(controller, TDC_OP_PAIR, cancel);
    tdc_core_end(controller, TDC_OP_CONNECT, cancel);
    progress->stage = stage;
    progress->error = error;
    progress->expires_at_us = 0;
    progress->connect_choices = (TdcEndpointSet){0};
    controller->wireless = (TdcWirelessContext){0};
}

static TdcError pair_failure(TdcController *controller, TdcError error)
{
    TdcPairStage stage = TDC_PAIR_FAILED;

    if (error == TDC_ERR_CANCELED) {
        stage = TDC_PAIR_CANCELED;
    } else if (error == TDC_ERR_TIMEOUT
               || error == TDC_ERR_ENDPOINT_EXPIRED) {
        stage = TDC_PAIR_EXPIRED;
    }
    tdc_pair_finish(controller, stage, error, true);
    return error;
}

static bool endpoint_member(const TdcEndpointSet *set, TdcEndpointId id)
{
    size_t i;

    if (id == TDC_ENDPOINT_ID_NONE || set->count > TDC_MAX_MDNS) {
        return false;
    }
    for (i = 0; i < set->count; ++i) {
        if (set->ids[i] == id) {
            return true;
        }
    }
    return false;
}

static const TdcMdnsService *service_by_id(const TdcStateSnapshot *state,
                                            TdcEndpointId id)
{
    size_t i;

    if (id == TDC_ENDPOINT_ID_NONE
        || state->discovery.count > TDC_MAX_MDNS) {
        return NULL;
    }
    for (i = 0; i < state->discovery.count; ++i) {
        if (state->discovery.services[i].endpoint_id == id) {
            return &state->discovery.services[i];
        }
    }
    return NULL;
}

static TdcError manual_endpoint(const TdcEndpoint *endpoint)
{
    char text[TDC_HOST_MAX + 16u];
    TdcEndpoint parsed = {0};
    int length;
    TdcError error;

    if (endpoint->port == 0
        || !tdc_core_text(endpoint->host, sizeof endpoint->host, false)) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    switch (endpoint->family) {
    case TDC_ADDRESS_IPV6:
        length = snprintf(text, sizeof text, "[%s]:%u",
                          endpoint->host, (unsigned)endpoint->port);
        break;
    case TDC_ADDRESS_IPV4:
    case TDC_ADDRESS_HOSTNAME:
        length = snprintf(text, sizeof text, "%s:%u",
                          endpoint->host, (unsigned)endpoint->port);
        break;
    default:
        return TDC_ERR_INVALID_ARGUMENT;
    }

    if (length < 0 || (size_t)length >= sizeof text) {
        return TDC_ERR_TRUNCATED;
    }
    error = tdc_adb_parse_endpoint(text, (size_t)length, &parsed);
    if (error != TDC_OK) {
        return error;
    }
    if (parsed.family != endpoint->family
        || parsed.port != endpoint->port) {
        return TDC_ERR_MALFORMED;
    }
    if (endpoint->family != TDC_ADDRESS_IPV6 && endpoint->scope_id != 0) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    return TDC_OK;
}

static TdcError resolve_target(const TdcController *controller,
                               const TdcEndpointTarget *target,
                               TdcMdnsServiceType type,
                               TdcEndpoint *endpoint,
                               TdcEndpointId *id)
{
    TdcError error;

    *id = TDC_ENDPOINT_ID_NONE;
    switch (target->kind) {
    case TDC_TARGET_MANUAL:
        error = manual_endpoint(&target->value.manual);
        if (error == TDC_OK) {
            *endpoint = target->value.manual;
        }
        return error;
    case TDC_TARGET_DISCOVERED:
        if (target->value.discovered.endpoint_id == TDC_ENDPOINT_ID_NONE) {
            return TDC_ERR_INVALID_ARGUMENT;
        }
        error = tdc_discovery_resolve(&controller->state.discovery,
                                      target->value.discovered, type,
                                      controller->now_us, endpoint);
        if (error == TDC_OK) {
            *id = target->value.discovered.endpoint_id;
        }
        return error;
    default:
        return TDC_ERR_INVALID_ARGUMENT;
    }
}

static TdcError find_phone(const TdcStateSnapshot *state,
                           TdcNearbyId nearby_id,
                           TdcEndpointId pairing_id,
                           TdcEndpointId connect_id,
                           const TdcNearbyPhone **out_phone)
{
    const TdcNearbyPhone *found = NULL;
    size_t i;

    *out_phone = NULL;
    if (state->nearby.count > TDC_MAX_NEARBY) {
        return TDC_ERR_CAPACITY;
    }
    if (nearby_id == TDC_NEARBY_ID_NONE
        && pairing_id == TDC_ENDPOINT_ID_NONE
        && connect_id == TDC_ENDPOINT_ID_NONE) {
        return TDC_ERR_NOT_FOUND;
    }

    for (i = 0; i < state->nearby.count; ++i) {
        const TdcNearbyPhone *phone = &state->nearby.phones[i];

        if (nearby_id != TDC_NEARBY_ID_NONE
            && phone->nearby_id != nearby_id) {
            continue;
        }
        if (pairing_id != TDC_ENDPOINT_ID_NONE
            && !endpoint_member(&phone->pairing, pairing_id)) {
            continue;
        }
        if (connect_id != TDC_ENDPOINT_ID_NONE
            && !endpoint_member(&phone->connect, connect_id)) {
            continue;
        }
        if (found != NULL) {
            return TDC_ERR_AMBIGUOUS;
        }
        found = phone;
    }
    if (found == NULL) {
        return TDC_ERR_NOT_FOUND;
    }
    *out_phone = found;
    return TDC_OK;
}

static TdcError remember_identity(TdcWirelessContext *wireless,
                                  const TdcDeviceId *identity,
                                  bool verified)
{
    if (!verified) {
        return TDC_OK;
    }
    if (!tdc_core_text(identity->value, sizeof identity->value, false)) {
        return TDC_ERR_MALFORMED;
    }
    if (wireless->identity_verified
        && !tdc_device_id_equal(&wireless->identity, identity)) {
        return TDC_ERR_IDENTITY_MISMATCH;
    }
    wireless->identity = *identity;
    wireless->identity_verified = true;
    return TDC_OK;
}

static TdcError remember_service(TdcController *controller,
                                 TdcEndpointId id)
{
    const TdcMdnsService *service;

    if (id == TDC_ENDPOINT_ID_NONE) {
        return TDC_OK;
    }
    service = service_by_id(&controller->state, id);
    if (service == NULL) {
        return TDC_ERR_ENDPOINT_EXPIRED;
    }
    return remember_identity(&controller->wireless,
                             &service->verified_identity,
                             service->identity_verified);
}

static void begin_pair(TdcController *controller,
                       TdcPairMethod method,
                       TdcNearbyId nearby_id,
                       TdcPairStage stage)
{
    TdcStateSnapshot *state = &controller->state;

    state->revisions.pair_op_rev = tdc_core_next(state->revisions.pair_op_rev);
    state->pairing = (TdcPairProgress){0};
    state->pairing.method = method;
    state->pairing.stage = stage;
    state->pairing.nearby_id = nearby_id;
    state->pairing.token.pair_op_rev = state->revisions.pair_op_rev;
    state->pairing.token.discovery_gen = state->revisions.discovery_gen;
    controller->wireless = (TdcWirelessContext){0};
}

static TdcError remember_phone(TdcController *controller,
                               const TdcNearbyPhone *phone)
{
    TdcError error;

    if (phone->connect.count > TDC_MAX_MDNS
        || phone->pairing.count > TDC_MAX_MDNS) {
        return TDC_ERR_CAPACITY;
    }
    error = remember_identity(&controller->wireless, &phone->identity,
                              phone->identity_verified);
    if (error != TDC_OK) {
        return error;
    }
    controller->state.pairing.nearby_id = phone->nearby_id;
    controller->state.pairing.connect_choices = phone->connect;
    return TDC_OK;
}

static TdcError authorized_match(const TdcController *controller,
                                 size_t *out_index)
{
    const TdcStateSnapshot *state = &controller->state;
    const TdcWirelessContext *wireless = &controller->wireless;
    bool found = false;
    bool mdns_fallback_found = false;
    bool mdns_fallback_ambiguous = false;
    size_t mdns_fallback_index = 0;
    bool conflict = false;
    size_t i;

    for (i = 0; i < state->devices.count; ++i) {
        const TdcDevice *device = &state->devices.devices[i];
        bool endpoint_match;
        bool guid_match;
        bool identity_match;
        bool is_mdns_fallback = false;

        if (device->transport.kind != TDC_TRANSPORT_WIFI
            || device->state != TDC_DEV_AUTHORIZED) {
            continue;
        }

        endpoint_match = wireless->has_connect_endpoint
            && device->has_endpoint
            && tdc_endpoint_equal(&wireless->connect_endpoint,
                                  &device->endpoint);
        guid_match = wireless->guid[0] != '\0'
            && device->adb_guid[0] != '\0'
            && strcmp(wireless->guid, device->adb_guid) == 0;
        identity_match = wireless->identity_verified
            && device->identity_verified
            && tdc_device_id_equal(&wireless->identity, &device->identity);

        if (wireless->has_connect_endpoint) {
            if (!endpoint_match) {
                if (!device->has_endpoint && (guid_match || identity_match)) {
                    is_mdns_fallback = true;
                } else {
                    continue;
                }
            }
        } else if (!guid_match && !identity_match) {
            continue;
        }

        if ((wireless->identity_verified && device->identity_verified
             && !identity_match)
            || (wireless->guid[0] != '\0' && device->adb_guid[0] != '\0'
                && !guid_match)) {
            conflict = true;
            continue;
        }
        if (is_mdns_fallback) {
            if (mdns_fallback_found) {
                mdns_fallback_ambiguous = true;
            } else {
                mdns_fallback_found = true;
                mdns_fallback_index = i;
            }
            continue;
        }
        if (found) {
            return TDC_ERR_AMBIGUOUS;
        }
        found = true;
        *out_index = i;
    }

    if (conflict) {
        return TDC_ERR_IDENTITY_MISMATCH;
    }
    if (found) {
        return TDC_OK;
    }
    if (mdns_fallback_ambiguous) {
        return TDC_ERR_AMBIGUOUS;
    }
    if (mdns_fallback_found) {
        *out_index = mdns_fallback_index;
        return TDC_OK;
    }
    return TDC_ERR_NOT_FOUND;
}

static TdcError check_authorization(TdcController *controller)
{
    TdcStateSnapshot *state = &controller->state;
    size_t index = 0;
    TdcError error = authorized_match(controller, &index);

    if (error != TDC_OK) {
        return error;
    }
    tdc_pair_finish(controller, TDC_PAIR_COMPLETED, TDC_OK, false);
    if (state->config.session.select_after_connect
        && !state->explicit_start_active
        && state->session != TDC_SESSION_STOPPING
        && !state->dependencies.applying) {
        error = tdc_core_select(controller, index);
        if (error != TDC_OK) {
            state->last_error = error;
        }
    }
    return TDC_OK;
}

static TdcError submit_connect(TdcController *controller,
                               const TdcEndpoint *endpoint,
                               TdcEndpointId id)
{
    TdcStateSnapshot *state = &controller->state;
    TdcPairProgress *progress = &state->pairing;
    TdcRequest request = {0};
    TdcError error;

    error = remember_service(controller, id);
    if (error != TDC_OK) {
        return pair_failure(controller, error);
    }

    controller->wireless.connect_endpoint = *endpoint;
    controller->wireless.has_connect_endpoint = true;
    progress->connect_endpoint_id = id;
    progress->connect_choices = (TdcEndpointSet){0};
    progress->token.discovery_gen = state->revisions.discovery_gen;
    progress->token.target_endpoint_id = id;
    progress->stage = TDC_PAIR_CONNECTING;
    progress->expires_at_us = 0;
    progress->error = TDC_OK;

    error = check_authorization(controller);
    if (error == TDC_OK) {
        return TDC_OK;
    }
    if (error != TDC_ERR_NOT_FOUND) {
        return pair_failure(controller, error);
    }

    request.kind = TDC_REQ_CONNECT;
    request.data.connect.endpoint = *endpoint;
    request.data.connect.endpoint_id = id;
    error = tdc_core_submit(controller, TDC_OP_CONNECT, &request);
    if (error != TDC_OK) {
        return pair_failure(controller, error);
    }
    return TDC_OK;
}

static TdcError connect_discovered(TdcController *controller,
                                   TdcEndpointId id)
{
    TdcDiscoveredEndpoint target;
    TdcEndpoint endpoint = {0};
    TdcError error;

    target.discovery_gen = controller->state.revisions.discovery_gen;
    target.endpoint_id = id;
    error = tdc_discovery_resolve(&controller->state.discovery, target,
                                  TDC_MDNS_SERVICE_CONNECT,
                                  controller->now_us, &endpoint);
    if (error != TDC_OK) {
        return pair_failure(controller, error);
    }

    if (controller->wireless.explicit_connect
        && controller->wireless.has_connect_endpoint
        && !tdc_endpoint_equal(&controller->wireless.connect_endpoint,
                               &endpoint)) {
        return pair_failure(controller, TDC_ERR_IDENTITY_MISMATCH);
    }
    return submit_connect(controller, &endpoint, id);
}

static TdcError choose_or_connect(TdcController *controller,
                                 const TdcNearbyPhone *phone,
                                 bool require_choice)
{
    TdcPairProgress *progress = &controller->state.pairing;
    TdcEndpointId id = TDC_ENDPOINT_ID_NONE;
    TdcError error = remember_phone(controller, phone);

    if (error != TDC_OK) {
        return pair_failure(controller, error);
    }

    progress->token.discovery_gen = controller->state.revisions.discovery_gen;
    progress->token.target_endpoint_id = TDC_ENDPOINT_ID_NONE;

    if (phone->connect.count == 0) {
        progress->stage = TDC_PAIR_CHECKING_AUTO_CONNECT;
        return TDC_OK;
    }

    error = tdc_nearby_choose_connect(phone, TDC_ENDPOINT_ID_NONE, &id);
    if (require_choice || phone->requires_endpoint_choice
        || phone->correlation == TDC_CORRELATION_AMBIGUOUS
        || phone->connect.count != 1
        || error == TDC_ERR_AMBIGUOUS) {
        progress->stage = TDC_PAIR_CHOOSING_ENDPOINT;
        progress->error = TDC_OK;
        return TDC_OK;
    }
    if (error != TDC_OK) {
        return pair_failure(controller, error);
    }
    if (!endpoint_member(&phone->connect, id)) {
        return pair_failure(controller, TDC_ERR_AMBIGUOUS);
    }
    return connect_discovered(controller, id);
}

static TdcError current_phone(TdcController *controller,
                              const TdcNearbyPhone **out_phone)
{
    const TdcStateSnapshot *state = &controller->state;
    const TdcPairProgress *progress = &state->pairing;
    const TdcWirelessContext *wireless = &controller->wireless;
    const TdcNearbyPhone *found = NULL;
    TdcError error;
    size_t i;

    *out_phone = NULL;
    if (progress->pairing_endpoint_id != TDC_ENDPOINT_ID_NONE) {
        error = find_phone(state, TDC_NEARBY_ID_NONE,
                           progress->pairing_endpoint_id,
                           TDC_ENDPOINT_ID_NONE, &found);
        if (error == TDC_OK && found->connect.count != 0) {
            *out_phone = found;
            return TDC_OK;
        }
        if (error != TDC_OK && error != TDC_ERR_NOT_FOUND) {
            return error;
        }
    }
    if (found == NULL && progress->nearby_id != TDC_NEARBY_ID_NONE) {
        error = find_phone(state, progress->nearby_id,
                           TDC_ENDPOINT_ID_NONE, TDC_ENDPOINT_ID_NONE,
                           &found);
        if (error == TDC_OK && found->connect.count != 0) {
            *out_phone = found;
            return TDC_OK;
        }
        if (error != TDC_OK && error != TDC_ERR_NOT_FOUND) {
            return error;
        }
    }
    if (wireless->guid[0] != '\0') {
        const TdcNearbyPhone *guid_phone = NULL;

        for (i = 0; i < state->discovery.count; ++i) {
            const TdcMdnsService *svc = &state->discovery.services[i];
            const TdcNearbyPhone *candidate = NULL;

            if (svc->type != TDC_MDNS_SERVICE_CONNECT
                || svc->change != TDC_MDNS_UPSERT
                || svc->expires_at_us <= controller->now_us
                || strcmp(svc->instance, wireless->guid) != 0) {
                continue;
            }
            error = find_phone(state, TDC_NEARBY_ID_NONE,
                               TDC_ENDPOINT_ID_NONE, svc->endpoint_id,
                               &candidate);
            if (error == TDC_ERR_AMBIGUOUS) {
                return TDC_ERR_AMBIGUOUS;
            }
            if (error == TDC_OK) {
                if (guid_phone != NULL && guid_phone != candidate) {
                    return TDC_ERR_AMBIGUOUS;
                }
                guid_phone = candidate;
            }
        }
        if (guid_phone != NULL) {
            *out_phone = guid_phone;
            return TDC_OK;
        }
    }
    if (found != NULL) {
        *out_phone = found;
        return TDC_OK;
    }
    if (!wireless->identity_verified) {
        return TDC_ERR_NOT_FOUND;
    }
    for (i = 0; i < state->nearby.count; ++i) {
        const TdcNearbyPhone *phone = &state->nearby.phones[i];

        if (!phone->identity_verified
            || !tdc_device_id_equal(&phone->identity, &wireless->identity)) {
            continue;
        }
        if (found != NULL) {
            return TDC_ERR_AMBIGUOUS;
        }
        found = phone;
    }
    *out_phone = found;
    return found == NULL ? TDC_ERR_NOT_FOUND : TDC_OK;
}

static TdcError auto_connect(TdcController *controller)
{
    TdcPairProgress *progress = &controller->state.pairing;
    TdcWirelessContext *wireless = &controller->wireless;
    const TdcNearbyPhone *phone = NULL;
    bool choosing = progress->stage == TDC_PAIR_CHOOSING_ENDPOINT;
    TdcError error;

    if (!choosing) {
        error = check_authorization(controller);
        if (error == TDC_OK) {
            return TDC_OK;
        }
        if (error != TDC_ERR_NOT_FOUND && error != TDC_ERR_AMBIGUOUS) {
            return pair_failure(controller, error);
        }
    }

    if (wireless->explicit_connect) {
        if (wireless->requested_connect_id != TDC_ENDPOINT_ID_NONE) {
            return connect_discovered(controller,
                                      wireless->requested_connect_id);
        }
        return submit_connect(controller, &wireless->connect_endpoint,
                              TDC_ENDPOINT_ID_NONE);
    }

    error = current_phone(controller, &phone);
    if (error == TDC_OK) {
        return choose_or_connect(controller, phone, choosing);
    }
    if (error != TDC_ERR_NOT_FOUND && error != TDC_ERR_AMBIGUOUS) {
        return pair_failure(controller, error);
    }

    /* A disappearing pairing service must not turn an ambiguous set
     * into an implicit choice. Keep only still-resolvable candidates. */
    if (progress->connect_choices.count != 0) {
        TdcEndpointSet live = {0};
        size_t i;

        for (i = 0; i < progress->connect_choices.count; ++i) {
            TdcDiscoveredEndpoint target;
            TdcEndpoint endpoint = {0};

            target.discovery_gen = controller->state.revisions.discovery_gen;
            target.endpoint_id = progress->connect_choices.ids[i];
            if (tdc_discovery_resolve(&controller->state.discovery, target,
                                      TDC_MDNS_SERVICE_CONNECT,
                                      controller->now_us,
                                      &endpoint) == TDC_OK) {
                live.ids[live.count++] = target.endpoint_id;
            }
        }
        progress->connect_choices = live;
        progress->token.discovery_gen =
            controller->state.revisions.discovery_gen;
        progress->token.target_endpoint_id = TDC_ENDPOINT_ID_NONE;
        if (live.count != 0) {
            progress->stage = TDC_PAIR_CHOOSING_ENDPOINT;
            return TDC_OK;
        }
    }
    progress->stage = TDC_PAIR_CHECKING_AUTO_CONNECT;
    progress->token.discovery_gen = controller->state.revisions.discovery_gen;
    progress->token.target_endpoint_id = TDC_ENDPOINT_ID_NONE;
    return TDC_OK;
}

static TdcError match_qr_instance(TdcController *controller)
{
    TdcStateSnapshot *state = &controller->state;
    TdcPairProgress *progress = &state->pairing;
    const TdcMdnsService *match = NULL;
    const TdcNearbyPhone *phone = NULL;
    TdcEndpoint endpoint = {0};
    TdcError error;
    size_t i;

    if (progress->method != TDC_PAIR_QR
        || progress->stage != TDC_PAIR_WAITING_FOR_SERVICE) {
        return TDC_OK;
    }

    for (i = 0; i < state->discovery.count; ++i) {
        const TdcMdnsService *service = &state->discovery.services[i];
        TdcDiscoveredEndpoint target;
        TdcEndpoint candidate = {0};

        if (service->type != TDC_MDNS_SERVICE_PAIRING
            || service->change != TDC_MDNS_UPSERT
            || !tdc_core_text(service->instance,
                              sizeof service->instance, false)
            || strcmp(service->instance,
                      controller->wireless.qr_instance) != 0) {
            continue;
        }

        target.discovery_gen = state->revisions.discovery_gen;
        target.endpoint_id = service->endpoint_id;
        error = tdc_discovery_resolve(&state->discovery, target,
                                      TDC_MDNS_SERVICE_PAIRING,
                                      controller->now_us, &candidate);
        if (error != TDC_OK) {
            continue;
        }
        if (match != NULL && match->endpoint_id != service->endpoint_id) {
            return pair_failure(controller, TDC_ERR_AMBIGUOUS);
        }
        match = service;
        endpoint = candidate;
    }

    if (match == NULL) {
        return TDC_OK;
    }
    error = remember_service(controller, match->endpoint_id);
    if (error != TDC_OK) {
        return pair_failure(controller, error);
    }

    error = find_phone(state, progress->nearby_id, match->endpoint_id,
                       TDC_ENDPOINT_ID_NONE, &phone);
    if (error == TDC_OK) {
        error = remember_phone(controller, phone);
        if (error != TDC_OK) {
            return pair_failure(controller, error);
        }
    } else if (error == TDC_ERR_AMBIGUOUS
               || progress->nearby_id != TDC_NEARBY_ID_NONE) {
        return pair_failure(controller, error);
    }

    /* The QR wait executor already owns the credential. Its original
     * operation token remains immutable while discovery advances. */
    controller->wireless.has_pair_endpoint = true;
    controller->wireless.pair_endpoint = endpoint;
    progress->pairing_endpoint_id = match->endpoint_id;
    progress->stage = TDC_PAIR_PAIRING;
    return TDC_OK;
}

TdcError tdc_pair_refresh(TdcController *controller)
{
    TdcPairProgress *progress = &controller->state.pairing;
    TdcError error;

    if (!tdc_pair_busy(&controller->state)) {
        return TDC_OK;
    }
    if (progress->expires_at_us != 0
        && controller->now_us >= progress->expires_at_us) {
        return pair_failure(controller, TDC_ERR_TIMEOUT);
    }

    switch (progress->stage) {
    case TDC_PAIR_WAITING_FOR_SERVICE:
        return match_qr_instance(controller);

    case TDC_PAIR_CHECKING_AUTO_CONNECT:
    case TDC_PAIR_CHOOSING_ENDPOINT:
        return auto_connect(controller);

    case TDC_PAIR_WAITING_FOR_AUTHORIZATION:
        error = check_authorization(controller);
        if (error == TDC_ERR_NOT_FOUND) {
            return TDC_OK;
        }
        if (error != TDC_OK) {
            return pair_failure(controller, error);
        }
        return TDC_OK;

    default:
        return TDC_OK;
    }
}

static TdcError start_pair(TdcController *controller,
                           const TdcPairIntent *intent,
                           TdcPairingSecret **secret)
{
    TdcStateSnapshot *state = &controller->state;
    TdcWirelessContext *wireless = &controller->wireless;
    const TdcNearbyPhone *phone = NULL;
    TdcEndpoint pairing = {0};
    TdcEndpoint connect = {0};
    TdcEndpointId pairing_id = TDC_ENDPOINT_ID_NONE;
    TdcEndpointId connect_id = TDC_ENDPOINT_ID_NONE;
    TdcRequest request = {0};
    TdcError error;
    bool qr = intent->method == TDC_PAIR_QR;

    if (secret == NULL || *secret == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    if (intent->method != TDC_PAIR_CODE && !qr) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    if (qr) {
        if (intent->pairing.kind != TDC_TARGET_NONE
            || !tdc_core_text(intent->qr_instance,
                              sizeof intent->qr_instance, false)) {
            return TDC_ERR_INVALID_ARGUMENT;
        }
    } else {
        error = resolve_target(controller, &intent->pairing,
                               TDC_MDNS_SERVICE_PAIRING,
                               &pairing, &pairing_id);
        if (error != TDC_OK) {
            return error;
        }
    }

    if (intent->connect.kind != TDC_TARGET_NONE) {
        error = resolve_target(controller, &intent->connect,
                               TDC_MDNS_SERVICE_CONNECT, &connect, &connect_id);
        if (error != TDC_OK) {
            return error;
        }
    }

    if (intent->nearby_id != TDC_NEARBY_ID_NONE
        || pairing_id != TDC_ENDPOINT_ID_NONE) {
        error = find_phone(state, intent->nearby_id, pairing_id,
                           connect_id, &phone);
        if (error != TDC_OK) {
            if (intent->nearby_id != TDC_NEARBY_ID_NONE
                || connect_id != TDC_ENDPOINT_ID_NONE
                || error != TDC_ERR_NOT_FOUND) {
                return error;
            }
        }
    }

    begin_pair(controller, intent->method, intent->nearby_id,
               qr ? TDC_PAIR_WAITING_FOR_SERVICE : TDC_PAIR_PAIRING);
    state->pairing.pairing_endpoint_id = pairing_id;
    state->pairing.token.target_endpoint_id = pairing_id;

    if (phone != NULL) {
        error = remember_phone(controller, phone);
        if (error != TDC_OK) {
            return pair_failure(controller, error);
        }
    }

    error = remember_service(controller, pairing_id);
    if (error == TDC_OK) {
        error = remember_service(controller, connect_id);
    }
    if (error != TDC_OK) {
        return pair_failure(controller, error);
    }

    if (intent->connect.kind != TDC_TARGET_NONE) {
        wireless->explicit_connect = true;
        wireless->requested_connect_id = connect_id;
        wireless->connect_endpoint = connect;
        wireless->has_connect_endpoint = true;
        state->pairing.connect_endpoint_id = connect_id;
    }

    if (qr) {
        size_t length = strlen(intent->qr_instance) + 1u;

        memcpy(wireless->qr_instance, intent->qr_instance, length);
        state->pairing.expires_at_us =
            tdc_core_deadline(controller->now_us, TDC_QR_TTL_US);
        if (state->pairing.expires_at_us <= controller->now_us) {
            return pair_failure(controller, TDC_ERR_TIMEOUT);
        }
        request.kind = TDC_REQ_PAIR_QR_WAIT;
        memcpy(request.data.pair_qr.qr_instance,
               intent->qr_instance, length);
        request.data.pair_qr.expires_at_us = state->pairing.expires_at_us;
        request.data.pair_qr.secret = secret;
    } else {
        wireless->pair_endpoint = pairing;
        wireless->has_pair_endpoint = true;
        request.kind = TDC_REQ_PAIR_CODE;
        request.data.pair_code.pairing_endpoint = pairing;
        request.data.pair_code.pairing_endpoint_id = pairing_id;
        request.data.pair_code.secret = secret;
    }

    error = tdc_core_submit(controller, TDC_OP_PAIR, &request);
    if (error != TDC_OK) {
        return pair_failure(controller, error);
    }
    if (*secret != NULL) {
        /* A successful submission must consume the move handle. */
        return pair_failure(controller, TDC_ERR_INTERNAL);
    }
    return qr ? match_qr_instance(controller) : TDC_OK;
}

static TdcError start_connect(TdcController *controller,
                              const TdcConnectIntent *intent)
{
    const TdcNearbyPhone *phone = NULL;
    TdcEndpoint endpoint = {0};
    TdcEndpointId id = TDC_ENDPOINT_ID_NONE;
    TdcError error;

    if (intent->target.kind == TDC_TARGET_NONE) {
        error = find_phone(&controller->state, intent->nearby_id,
                           TDC_ENDPOINT_ID_NONE, TDC_ENDPOINT_ID_NONE,
                           &phone);
        if (error != TDC_OK) {
            return error;
        }
        if (phone->connect.count == 0) {
            return TDC_ERR_NOT_FOUND;
        }
        begin_pair(controller, TDC_PAIR_CODE, intent->nearby_id,
                   TDC_PAIR_CHECKING_AUTO_CONNECT);
        return choose_or_connect(controller, phone, false);
    }

    error = resolve_target(controller, &intent->target,
                           TDC_MDNS_SERVICE_CONNECT, &endpoint, &id);
    if (error != TDC_OK) {
        return error;
    }
    if (intent->nearby_id != TDC_NEARBY_ID_NONE) {
        error = find_phone(&controller->state, intent->nearby_id,
                           TDC_ENDPOINT_ID_NONE, id, &phone);
        if (error != TDC_OK) {
            return error;
        }
    }

    begin_pair(controller, TDC_PAIR_CODE, intent->nearby_id,
               TDC_PAIR_CONNECTING);
    if (phone != NULL) {
        error = remember_phone(controller, phone);
        if (error != TDC_OK) {
            return pair_failure(controller, error);
        }
    }
    controller->wireless.explicit_connect = true;
    controller->wireless.requested_connect_id = id;
    return submit_connect(controller, &endpoint, id);
}

static TdcError choose_endpoint(TdcController *controller,
                                const TdcConnectChoice *choice)
{
    const TdcPairProgress *progress = &controller->state.pairing;
    const TdcNearbyPhone *phone = NULL;
    TdcEndpoint endpoint = {0};
    TdcEndpointId chosen = TDC_ENDPOINT_ID_NONE;
    TdcError error;

    if (!tdc_pair_token_equal(progress->token, choice->pair)
        || choice->endpoint.discovery_gen
               != controller->state.revisions.discovery_gen) {
        return TDC_ERR_STALE;
    }
    if (progress->stage != TDC_PAIR_CHOOSING_ENDPOINT) {
        return TDC_ERR_INVALID_STATE;
    }
    if (!endpoint_member(&progress->connect_choices,
                         choice->endpoint.endpoint_id)) {
        return TDC_ERR_NOT_FOUND;
    }

    error = tdc_discovery_resolve(&controller->state.discovery,
                                  choice->endpoint,
                                  TDC_MDNS_SERVICE_CONNECT,
                                  controller->now_us, &endpoint);
    if (error != TDC_OK) {
        return error;
    }

    error = current_phone(controller, &phone);
    if (error == TDC_OK) {
        error = tdc_nearby_choose_connect(phone,
                                          choice->endpoint.endpoint_id,
                                          &chosen);
        if (error != TDC_OK) {
            return error;
        }
        if (chosen != choice->endpoint.endpoint_id) {
            return TDC_ERR_AMBIGUOUS;
        }
    } else if (error != TDC_ERR_NOT_FOUND) {
        return error;
    }

    controller->wireless.explicit_connect = true;
    controller->wireless.requested_connect_id = choice->endpoint.endpoint_id;
    return submit_connect(controller, &endpoint, choice->endpoint.endpoint_id);
}

TdcError tdc_pair_dispatch(TdcController *controller,
                           const TdcCommand *command,
                           TdcPairingSecret **secret)
{
    TdcStateSnapshot *state = &controller->state;
    TdcRequest request = {0};
    TdcError error;
    size_t index;

    if (command->kind == TDC_CMD_CANCEL_PAIRING) {
        if (!tdc_pair_token_equal(command->data.cancel_pair,
                                  state->pairing.token)) {
            return TDC_ERR_STALE;
        }
        if (!tdc_pair_busy(state)) {
            return TDC_ERR_INVALID_STATE;
        }
        tdc_pair_finish(controller, TDC_PAIR_CANCELED,
                        TDC_ERR_CANCELED, true);
        return TDC_OK;
    }

    if (command->kind == TDC_CMD_CHOOSE_CONNECT_ENDPOINT) {
        return choose_endpoint(controller, &command->data.connect_choice);
    }
    if (state->dependencies.applying || tdc_pair_busy(state)
        || state->operations[TDC_OP_DISCONNECT].active) {
        return TDC_ERR_BUSY;
    }

    switch (command->kind) {
    case TDC_CMD_PAIR_AND_CONNECT:
        return start_pair(controller, &command->data.pair, secret);

    case TDC_CMD_CONNECT:
        return start_connect(controller, &command->data.connect);

    case TDC_CMD_DISCONNECT:
        error = tdc_device_find(&state->devices, command->data.disconnect,
                                &index);
        if (error != TDC_OK) {
            return error;
        }
        if (state->devices.devices[index].transport.kind
            != TDC_TRANSPORT_WIFI) {
            return TDC_ERR_INVALID_ARGUMENT;
        }
        if (state->explicit_start_active && state->has_selection
            && state->selected.transport_key
                   == command->data.disconnect.transport_key
            && state->selected.transport_incarnation
                   == command->data.disconnect.transport_incarnation) {
            return TDC_ERR_BUSY;
        }
        request.kind = TDC_REQ_DISCONNECT;
        request.data.disconnect_transport =
            state->devices.devices[index].transport;
        return tdc_core_submit(controller, TDC_OP_DISCONNECT, &request);

    default:
        return TDC_ERR_INVALID_ARGUMENT;
    }
}

TdcError tdc_pair_receive(TdcController *controller,
                          const TdcEvent *event)
{
    TdcStateSnapshot *state = &controller->state;
    TdcPairProgress *progress = &state->pairing;
    TdcError error;

    if (event->kind == TDC_EVENT_DISCONNECT_COMPLETED) {
        tdc_core_end(controller, TDC_OP_DISCONNECT, false);
        return event->error;
    }
    if (progress->expires_at_us != 0
        && controller->now_us >= progress->expires_at_us) {
        return pair_failure(controller, TDC_ERR_TIMEOUT);
    }
    if (event->error != TDC_OK) {
        return pair_failure(controller, event->error);
    }

    switch (event->kind) {
    case TDC_EVENT_PAIR_PROGRESS: {
        const TdcPairProgress *report = &event->data.pair_progress;

        if (report->error != TDC_OK) {
            return pair_failure(controller, report->error);
        }
        switch (report->stage) {
        case TDC_PAIR_WAITING_FOR_SERVICE:
            return progress->stage == TDC_PAIR_WAITING_FOR_SERVICE
                ? TDC_OK : TDC_ERR_STALE;
        case TDC_PAIR_PAIRING:
            error = match_qr_instance(controller);
            if (error != TDC_OK) {
                return error;
            }
            if (progress->stage != TDC_PAIR_PAIRING
                || report->pairing_endpoint_id
                       != progress->pairing_endpoint_id) {
                return TDC_ERR_STALE;
            }
            return TDC_OK;
        case TDC_PAIR_CONNECTING:
            return progress->stage == TDC_PAIR_CONNECTING
                ? TDC_OK : TDC_ERR_STALE;
        case TDC_PAIR_FAILED:
            return pair_failure(controller, TDC_ERR_PAIR_FAILED);
        case TDC_PAIR_CANCELED:
            return pair_failure(controller, TDC_ERR_CANCELED);
        case TDC_PAIR_EXPIRED:
            return pair_failure(controller, TDC_ERR_TIMEOUT);
        default:
            return TDC_ERR_INVALID_STATE;
        }
    }

    case TDC_EVENT_PAIR_COMPLETED: {
        const TdcAdbPairResult *result = &event->data.pair_completed.result;

        tdc_core_end(controller, TDC_OP_PAIR, false);
        if (!result->paired) {
            return pair_failure(controller, TDC_ERR_PAIR_FAILED);
        }
        if (result->has_guid) {
            if (!tdc_core_text(result->guid, sizeof result->guid, false)) {
                return pair_failure(controller, TDC_ERR_MALFORMED);
            }
            memcpy(controller->wireless.guid, result->guid,
                   strlen(result->guid) + 1u);
        }
        progress->expires_at_us = 0;
        progress->stage = TDC_PAIR_CHECKING_AUTO_CONNECT;
        return auto_connect(controller);
    }

    case TDC_EVENT_CONNECT_COMPLETED: {
        const TdcAdbConnectResult *result =
            &event->data.connect_completed.result;

        tdc_core_end(controller, TDC_OP_CONNECT, false);
        if (!result->connected && !result->already_connected) {
            return pair_failure(controller, TDC_ERR_CONNECT_FAILED);
        }
        if (result->has_endpoint
            && (!tdc_core_text(result->endpoint.host,
                               sizeof result->endpoint.host, false)
                || !tdc_endpoint_equal(&result->endpoint,
                                       &controller->wireless.connect_endpoint))) {
            return pair_failure(controller, TDC_ERR_IDENTITY_MISMATCH);
        }
        progress->stage = TDC_PAIR_WAITING_FOR_AUTHORIZATION;
        error = check_authorization(controller);
        if (error == TDC_ERR_NOT_FOUND) {
            if (!state->operations[TDC_OP_TRACK_DEVICES].active) {
                TdcRequest request = {0};

                request.kind = TDC_REQ_REFRESH_DEVICES;
                error = tdc_core_submit(controller, TDC_OP_TRACK_DEVICES,
                                        &request);
                if (error != TDC_OK) {
                    return pair_failure(controller, error);
                }
            }
            return TDC_OK;
        }
        if (error != TDC_OK) {
            return pair_failure(controller, error);
        }
        return TDC_OK;
    }

    default:
        return TDC_ERR_INVALID_ARGUMENT;
    }
}

TdcError tdc_reconnect_schedule(TdcController *controller)
{
    TdcStateSnapshot *state = &controller->state;
    TdcReconnectState *reconnect = &state->reconnect;
    const TdcDevice *previous = &controller->reconnect_device;
    TdcRequest request = {0};
    uint64_t delay = TDC_RECONNECT_INITIAL_US;
    uint32_t i;
    TdcError error;

    if (!state->explicit_start_active
        || !state->config.session.bounded_reconnect
        || !previous->identity_verified
        || !tdc_core_text(previous->identity.value,
                          sizeof previous->identity.value, false)
        || previous->transport.kind == TDC_TRANSPORT_UNKNOWN) {
        return TDC_ERR_DEVICE_DISCONNECTED;
    }

    if (!reconnect->active) {
        *reconnect = (TdcReconnectState){0};
        reconnect->active = true;
        reconnect->attempt_limit = TDC_RECONNECT_LIMIT;
        reconnect->deadline_us =
            tdc_core_deadline(controller->now_us, TDC_RECONNECT_WINDOW_US);
        reconnect->verified_identity = previous->identity;
        reconnect->transport_kind = previous->transport.kind;
    }

    if (reconnect->attempt >= reconnect->attempt_limit
        || controller->now_us >= reconnect->deadline_us) {
        reconnect->active = false;
        return TDC_ERR_TIMEOUT;
    }

    for (i = 0; i < reconnect->attempt && delay < TDC_RECONNECT_MAX_US; ++i) {
        delay *= UINT64_C(2);
    }
    if (delay > TDC_RECONNECT_MAX_US) {
        delay = TDC_RECONNECT_MAX_US;
    }
    if (delay > reconnect->deadline_us - controller->now_us) {
        delay = reconnect->deadline_us - controller->now_us;
    }

    ++reconnect->attempt;
    reconnect->next_attempt_us = tdc_core_deadline(controller->now_us, delay);
    state->session = TDC_SESSION_RECONNECTING;
    request.kind = TDC_REQ_SCHEDULE_TIMER;
    request.data.timer.delay_us = delay;
    error = tdc_core_submit(controller, TDC_OP_RECONNECT, &request);
    if (error != TDC_OK) {
        reconnect->active = false;
    }
    return error;
}

TdcError tdc_reconnect_target(TdcController *controller,
                              size_t *out_index)
{
    const TdcStateSnapshot *state = &controller->state;
    const TdcReconnectState *reconnect = &state->reconnect;
    const TdcDevice *candidate;
    TdcError error;

    if (out_index == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    if (!state->explicit_start_active || !reconnect->active
        || !state->config.session.bounded_reconnect) {
        return TDC_ERR_INVALID_STATE;
    }
    if (controller->now_us >= reconnect->deadline_us) {
        return TDC_ERR_TIMEOUT;
    }
    if (controller->now_us < reconnect->next_attempt_us) {
        return TDC_ERR_STALE;
    }

    error = tdc_device_find_rebind(&controller->reconnect_device,
                                   &state->devices, out_index);
    if (error != TDC_OK) {
        return error;
    }
    candidate = &state->devices.devices[*out_index];
    if (!candidate->identity_verified
        || candidate->transport.kind != reconnect->transport_kind
        || !tdc_device_id_equal(&candidate->identity,
                                &reconnect->verified_identity)) {
        return TDC_ERR_IDENTITY_MISMATCH;
    }
    if (candidate->state != TDC_DEV_AUTHORIZED) {
        return TDC_ERR_DEVICE_OFFLINE;
    }
    return TDC_OK;
}
