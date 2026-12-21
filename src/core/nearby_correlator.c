#include "tdc/device.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

static size_t nearby_length(const char *text, size_t capacity)
{
    const char *end = memchr(text, '\0', capacity);

    return end == NULL ? capacity : (size_t)(end - text);
}

static bool nearby_utf8(const char *text, size_t length)
{
    size_t i = 0;

    while (i < length) {
        unsigned char c = (unsigned char)text[i++];
        uint32_t value;
        uint32_t minimum;
        size_t remaining;

        if (c < 0x80u) {
            if (c < 0x20u || c == 0x7fu) {
                return false;
            }
            continue;
        }
        if (c >= 0xc2u && c <= 0xdfu) {
            value = c & 0x1fu;
            minimum = 0x80u;
            remaining = 1;
        } else if (c >= 0xe0u && c <= 0xefu) {
            value = c & 0x0fu;
            minimum = 0x800u;
            remaining = 2;
        } else if (c >= 0xf0u && c <= 0xf4u) {
            value = c & 0x07u;
            minimum = 0x10000u;
            remaining = 3;
        } else {
            return false;
        }
        if (remaining > length - i) {
            return false;
        }
        while (remaining != 0) {
            c = (unsigned char)text[i++];
            if ((c & 0xc0u) != 0x80u) {
                return false;
            }
            value = (value << 6) | (c & 0x3fu);
            --remaining;
        }
        if (value < minimum || value > 0x10ffffu
            || (value >= 0xd800u && value <= 0xdfffu)) {
            return false;
        }
    }
    return true;
}

static bool nearby_string(const char *text, size_t capacity, bool optional)
{
    size_t length = nearby_length(text, capacity);

    return length < capacity && (optional || length != 0)
        && nearby_utf8(text, length);
}

static unsigned char nearby_lower(unsigned char c)
{
    if (c >= 'A' && c <= 'Z') {
        return (unsigned char)(c + ('a' - 'A'));
    }
    return c;
}

static bool nearby_host_equal(const char *a, const char *b)
{
    size_t a_length = nearby_length(a, TDC_HOST_MAX);
    size_t b_length = nearby_length(b, TDC_HOST_MAX);
    size_t i;

    if (a_length == 0 || b_length == 0
        || a_length == TDC_HOST_MAX || b_length == TDC_HOST_MAX) {
        return false;
    }
    if (a[a_length - 1] == '.') {
        --a_length;
    }
    if (b[b_length - 1] == '.') {
        --b_length;
    }
    if (a_length != b_length || a_length == 0) {
        return false;
    }
    for (i = 0; i < a_length; ++i) {
        if (nearby_lower((unsigned char)a[i])
            != nearby_lower((unsigned char)b[i])) {
            return false;
        }
    }
    return true;
}

static bool nearby_endpoint_valid(const TdcEndpoint *endpoint)
{
    size_t i;
    size_t length;

    if (endpoint->family != TDC_ADDRESS_IPV4
        && endpoint->family != TDC_ADDRESS_IPV6
        && endpoint->family != TDC_ADDRESS_HOSTNAME) {
        return false;
    }
    if (endpoint->port == 0
        || !nearby_string(endpoint->host, sizeof(endpoint->host), false)) {
        return false;
    }
    length = nearby_length(endpoint->host, sizeof(endpoint->host));
    for (i = 0; i < length; ++i) {
        unsigned char c = (unsigned char)endpoint->host[i];

        if (c <= 0x20u || c == '[' || c == ']' || c == '%'
            || (c == ':' && endpoint->family != TDC_ADDRESS_IPV6)) {
            return false;
        }
    }
    return true;
}

bool tdc_device_id_equal(const TdcDeviceId *a, const TdcDeviceId *b)
{
    size_t a_length;
    size_t b_length;

    if (a == NULL || b == NULL) {
        return false;
    }
    a_length = nearby_length(a->value, sizeof(a->value));
    b_length = nearby_length(b->value, sizeof(b->value));
    return a_length != 0 && a_length < sizeof(a->value)
        && a_length == b_length
        && memcmp(a->value, b->value, a_length) == 0
        && nearby_utf8(a->value, a_length);
}

bool tdc_endpoint_equal(const TdcEndpoint *a, const TdcEndpoint *b)
{
    if (a == NULL || b == NULL
        || !nearby_endpoint_valid(a) || !nearby_endpoint_valid(b)) {
        return false;
    }
    return a->family == b->family
        && a->port == b->port
        && a->ifindex == b->ifindex
        && a->scope_id == b->scope_id
        && nearby_host_equal(a->host, b->host);
}

TdcError tdc_device_find(const TdcDeviceList *devices,
                         TdcTransportSelection selection,
                         size_t *out_index)
{
    size_t i;
    size_t found = SIZE_MAX;
    bool key_found = false;

    if (devices == NULL || out_index == NULL
        || selection.transport_key == TDC_TRANSPORT_KEY_NONE
        || selection.transport_incarnation == TDC_GENERATION_NONE) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    if (devices->count > TDC_MAX_DEVICES) {
        return TDC_ERR_CAPACITY;
    }

    for (i = 0; i < devices->count; ++i) {
        const TdcTransportRef *transport = &devices->devices[i].transport;

        if (transport->transport_key != selection.transport_key) {
            continue;
        }
        key_found = true;
        if (transport->transport_incarnation
            != selection.transport_incarnation) {
            continue;
        }
        if (found != SIZE_MAX) {
            return TDC_ERR_AMBIGUOUS;
        }
        found = i;
    }
    if (found == SIZE_MAX) {
        return key_found ? TDC_ERR_STALE : TDC_ERR_NOT_FOUND;
    }
    *out_index = found;
    return TDC_OK;
}

TdcError tdc_device_find_rebind(const TdcDevice *previous,
                                const TdcDeviceList *current,
                                size_t *out_index)
{
    size_t i;
    size_t found = SIZE_MAX;

    if (previous == NULL || current == NULL || out_index == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    if (current->count > TDC_MAX_DEVICES) {
        return TDC_ERR_CAPACITY;
    }
    if (!previous->identity_verified
        || !nearby_string(previous->identity.value,
                          sizeof(previous->identity.value), false)
        || (previous->transport.kind != TDC_TRANSPORT_USB
            && previous->transport.kind != TDC_TRANSPORT_WIFI
            && previous->transport.kind != TDC_TRANSPORT_EMULATOR)) {
        return TDC_ERR_IDENTITY_MISMATCH;
    }

    for (i = 0; i < current->count; ++i) {
        const TdcDevice *candidate = &current->devices[i];

        if (!candidate->identity_verified
            || candidate->transport.kind != previous->transport.kind
            || !tdc_device_id_equal(&candidate->identity,
                                    &previous->identity)) {
            continue;
        }
        if (found != SIZE_MAX) {
            return TDC_ERR_AMBIGUOUS;
        }
        found = i;
    }
    if (found == SIZE_MAX) {
        return TDC_ERR_NOT_FOUND;
    }
    *out_index = found;
    return TDC_OK;
}

static bool nearby_provider(TdcMdnsProvider provider)
{
    return provider == TDC_MDNS_PROVIDER_AVAHI
        || provider == TDC_MDNS_PROVIDER_ADB;
}

static bool nearby_service_type(TdcMdnsServiceType type)
{
    return type == TDC_MDNS_SERVICE_CONNECT
        || type == TDC_MDNS_SERVICE_PAIRING;
}

static TdcError nearby_service_check(const TdcMdnsService *service,
                                     bool require_id)
{
    if (!nearby_provider(service->provider)
        || !nearby_service_type(service->type)
        || service->change != TDC_MDNS_UPSERT
        || (require_id && service->endpoint_id == TDC_ENDPOINT_ID_NONE)) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    if (!nearby_string(service->instance, sizeof(service->instance), false)
        || !nearby_string(service->srv_target, sizeof(service->srv_target),
                          true)
        || !nearby_endpoint_valid(&service->endpoint)) {
        return TDC_ERR_MALFORMED;
    }
    if (service->identity_verified
        && !nearby_string(service->verified_identity.value,
                          sizeof(service->verified_identity.value), false)) {
        return TDC_ERR_IDENTITY_MISMATCH;
    }
    return TDC_OK;
}

static bool nearby_same_record(const TdcMdnsService *a,
                               const TdcMdnsService *b)
{
    return a->provider == b->provider && a->type == b->type
        && strncmp(a->instance, b->instance, TDC_MDNS_INSTANCE_MAX) == 0
        && tdc_endpoint_equal(&a->endpoint, &b->endpoint);
}

static bool nearby_identity_conflict(const TdcMdnsService *a,
                                     const TdcMdnsService *b)
{
    return a->identity_verified && b->identity_verified
        && !tdc_device_id_equal(&a->verified_identity,
                                &b->verified_identity);
}

typedef struct NearbyRecord {
    TdcMdnsService service;
    bool present;
    bool refreshed;
} NearbyRecord;

static bool nearby_removal_matches(const TdcMdnsService *record,
                                   const TdcMdnsService *removal)
{
    if (record->provider != removal->provider) {
        return false;
    }
    if (removal->endpoint_id != TDC_ENDPOINT_ID_NONE) {
        return record->endpoint_id == removal->endpoint_id;
    }
    if (record->type != removal->type
        || strncmp(record->instance, removal->instance,
                   TDC_MDNS_INSTANCE_MAX) != 0) {
        return false;
    }
    if (removal->endpoint.port != 0) {
        return tdc_endpoint_equal(&record->endpoint, &removal->endpoint);
    }
    return (removal->endpoint.ifindex == 0
            || removal->endpoint.ifindex == record->endpoint.ifindex)
        && (removal->endpoint.scope_id == 0
            || removal->endpoint.scope_id == record->endpoint.scope_id);
}

static TdcError nearby_check_removal(const TdcMdnsService *removal)
{
    if (removal->endpoint_id != TDC_ENDPOINT_ID_NONE) {
        return TDC_OK;
    }
    if (!nearby_service_type(removal->type)
        || !nearby_string(removal->instance, sizeof(removal->instance),
                          false)) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    if (removal->endpoint.port != 0
        && !nearby_endpoint_valid(&removal->endpoint)) {
        return TDC_ERR_MALFORMED;
    }
    return TDC_OK;
}

TdcError tdc_discovery_apply(const TdcDiscovery *current,
                              const TdcMdnsBatch *batch,
                              uint64_t now_us,
                              TdcDiscovery *out_discovery)
{
    NearbyRecord records[2u * TDC_MAX_MDNS];
    TdcDiscovery result;
    size_t record_count = 0;
    size_t i;
    size_t j;
    uint64_t generation;
    uint64_t first_id;
    uint64_t next_id;
    TdcError error;

    if (current == NULL || batch == NULL || out_discovery == NULL
        || !nearby_provider(batch->provider)) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    if (current->count > TDC_MAX_MDNS || batch->count > TDC_MAX_MDNS) {
        return TDC_ERR_CAPACITY;
    }

    memset(records, 0, sizeof(records));
    memset(&result, 0, sizeof(result));
    generation = current->discovery_gen;

    /* Each generation reserves a disjoint range of IDs. The generation
     * retains the high-water mark even after the final record expires.
     */
    for (i = 0; i < current->count; ++i) {
        const TdcMdnsService *service = &current->services[i];
        uint64_t owner;

        if (service->endpoint_id == TDC_ENDPOINT_ID_NONE) {
            return TDC_ERR_INVALID_STATE;
        }
        owner = (service->endpoint_id - 1u) / TDC_MAX_MDNS + 1u;
        if (generation < owner) {
            generation = owner;
        }
        for (j = 0; j < i; ++j) {
            if (current->services[j].endpoint_id == service->endpoint_id) {
                return TDC_ERR_AMBIGUOUS;
            }
        }
        if (service->expires_at_us <= now_us) {
            continue;
        }
        error = nearby_service_check(service, true);
        if (error != TDC_OK) {
            return error;
        }
        records[record_count].service = *service;
        records[record_count].present = true;
        ++record_count;
    }

    if (generation >= UINT64_MAX / TDC_MAX_MDNS) {
        return TDC_ERR_OUT_OF_RANGE;
    }
    first_id = generation * TDC_MAX_MDNS + 1u;
    next_id = first_id;
    result.discovery_gen = generation + 1u;

    for (i = 0; i < batch->count; ++i) {
        TdcMdnsService incoming = batch->services[i];
        size_t match = SIZE_MAX;

        if (incoming.provider == TDC_MDNS_PROVIDER_UNKNOWN) {
            incoming.provider = batch->provider;
        }
        if (incoming.provider != batch->provider) {
            return TDC_ERR_INVALID_ARGUMENT;
        }
        if (incoming.change == TDC_MDNS_REMOVE) {
            error = nearby_check_removal(&incoming);
            if (error != TDC_OK) {
                return error;
            }
            for (j = 0; j < record_count; ++j) {
                if (records[j].present
                    && nearby_removal_matches(&records[j].service,
                                              &incoming)) {
                    records[j].present = false;
                }
            }
            continue;
        }
        error = nearby_service_check(&incoming, false);
        if (error != TDC_OK) {
            return error;
        }

        for (j = 0; j < record_count; ++j) {
            const TdcMdnsService *old = &records[j].service;

            if (!records[j].present) {
                continue;
            }
            if (incoming.endpoint_id != TDC_ENDPOINT_ID_NONE
                && old->endpoint_id == incoming.endpoint_id
                && !nearby_same_record(old, &incoming)) {
                return TDC_ERR_IDENTITY_MISMATCH;
            }
            if (nearby_same_record(old, &incoming)) {
                if (match != SIZE_MAX) {
                    return TDC_ERR_AMBIGUOUS;
                }
                match = j;
            }
        }

        if (incoming.expires_at_us <= now_us) {
            if (match != SIZE_MAX
                && incoming.seen_at_us >= records[match].service.seen_at_us) {
                records[match].present = false;
            }
            continue;
        }

        if (match != SIZE_MAX) {
            const TdcMdnsService *old = &records[match].service;

            if (incoming.seen_at_us < old->seen_at_us) {
                records[match].refreshed = true;
                continue;
            }
            if (nearby_identity_conflict(old, &incoming)) {
                /* Reassignment invalidates any outstanding selection. */
                records[match].present = false;
                match = SIZE_MAX;
            } else {
                incoming.endpoint_id = old->endpoint_id;
                if (old->identity_verified && !incoming.identity_verified) {
                    incoming.identity_verified = true;
                    incoming.verified_identity = old->verified_identity;
                }
            }
        }
        if (match == SIZE_MAX) {
            if (record_count >= 2u * TDC_MAX_MDNS
                || next_id - first_id >= TDC_MAX_MDNS) {
                return TDC_ERR_CAPACITY;
            }
            /* Provider IDs are never trusted as application IDs. */
            incoming.endpoint_id = next_id;
            ++next_id;
            match = record_count++;
        }
        records[match].service = incoming;
        records[match].present = true;
        records[match].refreshed = true;
    }

    for (i = 0; i < record_count; ++i) {
        const NearbyRecord *record = &records[i];

        if (!record->present
            || (batch->replace_provider
                && record->service.provider == batch->provider
                && !record->refreshed)) {
            continue;
        }
        if (result.count >= TDC_MAX_MDNS) {
            return TDC_ERR_CAPACITY;
        }
        result.services[result.count++] = record->service;
    }

    *out_discovery = result;
    return TDC_OK;
}

TdcError tdc_discovery_resolve(const TdcDiscovery *discovery,
                                TdcDiscoveredEndpoint target,
                                TdcMdnsServiceType expected_type,
                                uint64_t now_us,
                                TdcEndpoint *out_endpoint)
{
    const TdcMdnsService *found = NULL;
    size_t i;
    TdcError error;

    if (discovery == NULL || out_endpoint == NULL
        || target.endpoint_id == TDC_ENDPOINT_ID_NONE
        || target.discovery_gen == TDC_GENERATION_NONE
        || !nearby_service_type(expected_type)) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    if (discovery->count > TDC_MAX_MDNS) {
        return TDC_ERR_CAPACITY;
    }
    if (target.discovery_gen != discovery->discovery_gen) {
        return TDC_ERR_STALE;
    }

    for (i = 0; i < discovery->count; ++i) {
        const TdcMdnsService *service = &discovery->services[i];

        if (service->endpoint_id != target.endpoint_id) {
            continue;
        }
        if (found != NULL) {
            return TDC_ERR_AMBIGUOUS;
        }
        found = service;
    }
    if (found == NULL || found->change == TDC_MDNS_REMOVE) {
        return TDC_ERR_NOT_FOUND;
    }
    if (found->expires_at_us <= now_us) {
        return TDC_ERR_ENDPOINT_EXPIRED;
    }
    if (found->type != expected_type) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    error = nearby_service_check(found, true);
    if (error != TDC_OK) {
        return error;
    }
    *out_endpoint = found->endpoint;
    return TDC_OK;
}

static size_t nearby_instance_length(const char *instance)
{
    static const char *const suffixes[] = {
        "._adb-tls-connect._tcp",
        "._adb-tls-pairing._tcp",
        "._adb._tcp"
    };
    size_t length = nearby_length(instance, TDC_MDNS_INSTANCE_MAX);
    size_t i;

    if (length == TDC_MDNS_INSTANCE_MAX) {
        return 0;
    }
    if (length != 0 && instance[length - 1] == '.') {
        --length;
    }
    if (length >= 6 && memcmp(instance + length - 6, ".local", 6) == 0) {
        length -= 6;
    }
    for (i = 0; i < sizeof(suffixes) / sizeof(suffixes[0]); ++i) {
        size_t n = strlen(suffixes[i]);

        if (n <= length && memcmp(instance + length - n,
                                  suffixes[i], n) == 0) {
            length -= n;
            break;
        }
    }
    return length;
}

static size_t nearby_adb_prefix(const char *instance, size_t length)
{
    size_t i;
    size_t suffix_length;
    bool random_suffix = true;

    if (length <= 4 || memcmp(instance, "adb-", 4) != 0) {
        return 0;
    }
    i = length;
    while (i > 4 && instance[i - 1] != '-') {
        --i;
    }
    if (i <= 5) {
        return length;
    }
    suffix_length = length - i;
    if (suffix_length == 6) {
        size_t j;

        for (j = i; j < length; ++j) {
            unsigned char c = nearby_lower((unsigned char)instance[j]);

            if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) {
                random_suffix = false;
                break;
            }
        }
    } else {
        random_suffix = false;
    }
    if (random_suffix || suffix_length == 0
        || (suffix_length == 4 && memcmp(instance + i, "pair", 4) == 0)
        || (suffix_length == 7
            && (memcmp(instance + i, "pairing", 7) == 0
                || memcmp(instance + i, "connect", 7) == 0))) {
        return i - 1;
    }
    return length;
}

static bool nearby_instance_match(const TdcMdnsService *a,
                                  const TdcMdnsService *b)
{
    size_t an = nearby_instance_length(a->instance);
    size_t bn = nearby_instance_length(b->instance);
    size_t ap;
    size_t bp;

    if (an == 0 || bn == 0) {
        return false;
    }
    if (an == bn && memcmp(a->instance, b->instance, an) == 0) {
        return true;
    }
    ap = nearby_adb_prefix(a->instance, an);
    bp = nearby_adb_prefix(b->instance, bn);
    return ap > 4 && ap == bp && (ap != an || bp != bn)
        && memcmp(a->instance, b->instance, ap) == 0;
}

static bool nearby_interface_match(const TdcMdnsService *a,
                                   const TdcMdnsService *b)
{
    return a->endpoint.ifindex == b->endpoint.ifindex
        && a->endpoint.scope_id == b->endpoint.scope_id;
}

static bool nearby_srv_match(const TdcMdnsService *a,
                             const TdcMdnsService *b)
{
    return nearby_interface_match(a, b)
        && nearby_host_equal(a->srv_target, b->srv_target);
}

static bool nearby_address_match(const TdcMdnsService *a,
                                 const TdcMdnsService *b)
{
    return nearby_interface_match(a, b)
        && a->endpoint.family == b->endpoint.family
        && nearby_host_equal(a->endpoint.host, b->endpoint.host);
}

typedef struct NearbyGroup {
    size_t members[TDC_MAX_MDNS];
    size_t count;
    bool verified;
    TdcDeviceId identity;
    TdcCorrelationKind correlation;
    bool ambiguous;
} NearbyGroup;

static bool nearby_group_matches(const NearbyGroup *group,
                                 const TdcDiscovery *discovery,
                                 const TdcMdnsService *service,
                                 TdcCorrelationKind level)
{
    size_t i;

    for (i = 0; i < group->count; ++i) {
        const TdcMdnsService *member =
            &discovery->services[group->members[i]];

        if (nearby_identity_conflict(member, service)
            || !nearby_instance_match(member, service)) {
            continue;
        }
        /* An address or SRV target can disambiguate an existing instance
         * match. Neither is independent evidence of device identity.
         */
        if (level == TDC_CORRELATION_SERVICE_INSTANCE
            || (level == TDC_CORRELATION_SRV_INTERFACE
                && nearby_srv_match(member, service))
            || (level == TDC_CORRELATION_HOST_INTERFACE
                && nearby_address_match(member, service))) {
            return true;
        }
    }
    return false;
}

static size_t nearby_verified_group(const NearbyGroup *groups,
                                    size_t count,
                                    const TdcDeviceId *identity)
{
    size_t i;

    for (i = 0; i < count; ++i) {
        if (groups[i].verified
            && tdc_device_id_equal(&groups[i].identity, identity)) {
            return i;
        }
    }
    return SIZE_MAX;
}

static size_t nearby_select_group(const NearbyGroup *groups,
                                  size_t count,
                                  const TdcDiscovery *discovery,
                                  const TdcMdnsService *service,
                                  TdcCorrelationKind *out_kind,
                                  bool *out_ambiguous)
{
    static const TdcCorrelationKind levels[] = {
        TDC_CORRELATION_SERVICE_INSTANCE,
        TDC_CORRELATION_SRV_INTERFACE,
        TDC_CORRELATION_HOST_INTERFACE
    };
    size_t level;
    size_t i;
    bool eligible[TDC_MAX_MDNS] = { false };
    size_t eligible_count = 0;

    *out_kind = TDC_CORRELATION_NONE;
    *out_ambiguous = false;

    for (i = 0; i < count; ++i) {
        if (groups[i].verified
            && nearby_group_matches(&groups[i], discovery, service,
                                    TDC_CORRELATION_SERVICE_INSTANCE)) {
            eligible[i] = true;
            ++eligible_count;
        }
    }

    if (eligible_count != 0) {
        for (level = 0; level < sizeof(levels) / sizeof(levels[0]); ++level) {
            size_t matches = 0;
            size_t found = SIZE_MAX;

            for (i = 0; i < count; ++i) {
                if (eligible[i]
                    && nearby_group_matches(&groups[i], discovery,
                                            service, levels[level])) {
                    ++matches;
                    found = i;
                }
            }
            if (matches == 1) {
                *out_kind = levels[level];
                return found;
            }
        }
        *out_ambiguous = true;
    }

    /* Keep unresolved candidates separate from verified devices. */
    for (i = 0; i < count; ++i) {
        if (!groups[i].verified
            && groups[i].ambiguous == *out_ambiguous
            && nearby_group_matches(&groups[i], discovery, service,
                                    TDC_CORRELATION_SERVICE_INSTANCE)) {
            *out_kind = TDC_CORRELATION_SERVICE_INSTANCE;
            return i;
        }
    }
    return SIZE_MAX;
}

static bool nearby_connected(const NearbyGroup *group,
                             const TdcDiscovery *discovery,
                             const TdcDeviceList *devices)
{
    size_t i;
    size_t j;

    for (i = 0; i < devices->count; ++i) {
        const TdcDevice *device = &devices->devices[i];

        if (device->state != TDC_DEV_AUTHORIZED) {
            continue;
        }
        if (group->verified && device->identity_verified) {
            if (tdc_device_id_equal(&group->identity, &device->identity)) {
                return true;
            }
            continue;
        }
        for (j = 0; j < group->count; ++j) {
            const TdcMdnsService *service =
                &discovery->services[group->members[j]];
            size_t guid_length;
            size_t instance_length;

            if (service->type == TDC_MDNS_SERVICE_CONNECT
                && device->has_endpoint
                && tdc_endpoint_equal(&device->endpoint,
                                      &service->endpoint)) {
                return true;
            }
            guid_length = nearby_length(device->adb_guid,
                                        sizeof(device->adb_guid));
            instance_length = nearby_instance_length(service->instance);
            if (device->transport.kind == TDC_TRANSPORT_WIFI
                && guid_length != 0 && guid_length < sizeof(device->adb_guid)
                && guid_length == instance_length
                && memcmp(device->adb_guid, service->instance,
                          guid_length) == 0) {
                return true;
            }
        }
    }
    return false;
}

static const TdcMdnsService *nearby_by_id(const TdcDiscovery *discovery,
                                         TdcEndpointId id)
{
    size_t i;

    for (i = 0; i < discovery->count; ++i) {
        if (discovery->services[i].endpoint_id == id) {
            return &discovery->services[i];
        }
    }
    return NULL;
}

static TdcError nearby_add_endpoint(TdcEndpointSet *set,
                                    const TdcDiscovery *discovery,
                                    const TdcMdnsService *service)
{
    size_t i;
    TdcEndpointId id = service->endpoint_id;

    for (i = 0; i < set->count; ++i) {
        const TdcMdnsService *other = nearby_by_id(discovery, set->ids[i]);

        if (other == NULL) {
            return TDC_ERR_INVALID_STATE;
        }
        if (tdc_endpoint_equal(&other->endpoint, &service->endpoint)) {
            if (set->ids[i] <= id) {
                return TDC_OK;
            }
            memmove(&set->ids[i], &set->ids[i + 1],
                    (set->count - i - 1) * sizeof(set->ids[0]));
            --set->count;
            break;
        }
    }
    if (set->count >= TDC_MAX_MDNS) {
        return TDC_ERR_CAPACITY;
    }

    i = set->count;
    while (i != 0 && set->ids[i - 1] > id) {
        set->ids[i] = set->ids[i - 1];
        --i;
    }
    set->ids[i] = id;
    ++set->count;
    return TDC_OK;
}

static TdcError nearby_build_phone(const NearbyGroup *group,
                                   const TdcDiscovery *discovery,
                                   const TdcDeviceList *devices,
                                   TdcNearbyPhone *phone)
{
    const TdcMdnsService *label_service = NULL;
    size_t i;
    size_t label_length;

    memset(phone, 0, sizeof(*phone));
    phone->identity_verified = group->verified;
    if (group->verified) {
        phone->identity = group->identity;
    }
    phone->correlation = group->ambiguous
        ? TDC_CORRELATION_AMBIGUOUS : group->correlation;

    for (i = 0; i < group->count; ++i) {
        const TdcMdnsService *service =
            &discovery->services[group->members[i]];
        TdcEndpointSet *set = service->type == TDC_MDNS_SERVICE_PAIRING
            ? &phone->pairing : &phone->connect;
        TdcError error = nearby_add_endpoint(set, discovery, service);

        if (error != TDC_OK) {
            return error;
        }
        if (phone->nearby_id == TDC_NEARBY_ID_NONE
            || service->endpoint_id < phone->nearby_id) {
            phone->nearby_id = service->endpoint_id;
        }
        if (label_service == NULL
            || (service->type == TDC_MDNS_SERVICE_CONNECT
                && label_service->type != TDC_MDNS_SERVICE_CONNECT)
            || (service->type == label_service->type
                && service->endpoint_id < label_service->endpoint_id)) {
            label_service = service;
        }
    }

    if (label_service == NULL) {
        return TDC_ERR_INVALID_STATE;
    }
    label_length = nearby_length(label_service->instance,
                                 sizeof(label_service->instance));
    if (label_length >= sizeof(phone->label)) {
        return TDC_ERR_CAPACITY;
    }
    memcpy(phone->label, label_service->instance, label_length + 1);

    if (phone->pairing.count == 1) {
        phone->unique_pairing_id = phone->pairing.ids[0];
    }
    if (phone->connect.count == 1 && !group->ambiguous) {
        phone->unique_connect_id = phone->connect.ids[0];
    }
    phone->requires_endpoint_choice = group->ambiguous
        || phone->pairing.count > 1 || phone->connect.count > 1;
    phone->already_connected = nearby_connected(group, discovery, devices);
    return TDC_OK;
}

TdcError tdc_nearby_correlate(const TdcDiscovery *discovery,
                              const TdcDeviceList *devices,
                              uint64_t now_us,
                              TdcNearbyList *out_nearby)
{
    NearbyGroup groups[TDC_MAX_MDNS];
    size_t live[TDC_MAX_MDNS];
    size_t live_count = 0;
    size_t group_count = 0;
    TdcNearbyList result;
    size_t i;
    size_t j;
    unsigned int pass;

    if (discovery == NULL || devices == NULL || out_nearby == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    if (discovery->count > TDC_MAX_MDNS || devices->count > TDC_MAX_DEVICES) {
        return TDC_ERR_CAPACITY;
    }
    memset(groups, 0, sizeof(groups));
    memset(&result, 0, sizeof(result));
    result.discovery_gen = discovery->discovery_gen;

    for (i = 0; i < discovery->count; ++i) {
        const TdcMdnsService *service = &discovery->services[i];
        TdcError error;

        if (service->change == TDC_MDNS_REMOVE
            || service->expires_at_us <= now_us) {
            continue;
        }
        error = nearby_service_check(service, true);
        if (error != TDC_OK) {
            return error;
        }
        for (j = 0; j < live_count; ++j) {
            if (discovery->services[live[j]].endpoint_id
                == service->endpoint_id) {
                return TDC_ERR_AMBIGUOUS;
            }
        }
        j = live_count;
        while (j != 0
               && discovery->services[live[j - 1]].endpoint_id
                   > service->endpoint_id) {
            live[j] = live[j - 1];
            --j;
        }
        live[j] = i;
        ++live_count;
    }

    /* Build every verified group before assigning any unverified service.
     * This prevents the first matching advertisement from winning a tie.
     */
    for (pass = 0; pass < 2; ++pass) {
        for (i = 0; i < live_count; ++i) {
            const TdcMdnsService *service = &discovery->services[live[i]];
            size_t index;
            TdcCorrelationKind kind = TDC_CORRELATION_NONE;
            bool ambiguous = false;
            NearbyGroup *group;

            if (service->identity_verified != (pass == 0)) {
                continue;
            }
            if (service->identity_verified) {
                index = nearby_verified_group(groups, group_count,
                                              &service->verified_identity);
                kind = TDC_CORRELATION_VERIFIED_DEVICE;
            } else {
                index = nearby_select_group(groups, group_count, discovery,
                                            service, &kind, &ambiguous);
            }

            if (index == SIZE_MAX) {
                if (group_count >= TDC_MAX_MDNS) {
                    return TDC_ERR_CAPACITY;
                }
                index = group_count++;
                groups[index].verified = service->identity_verified;
                groups[index].ambiguous = ambiguous;
                if (service->identity_verified) {
                    groups[index].identity = service->verified_identity;
                }
            }
            group = &groups[index];
            if (group->count >= TDC_MAX_MDNS) {
                return TDC_ERR_CAPACITY;
            }
            group->members[group->count++] = live[i];
            if (group->verified) {
                group->correlation = TDC_CORRELATION_VERIFIED_DEVICE;
            } else if (kind != TDC_CORRELATION_NONE) {
                group->correlation = kind;
            }
        }
    }

    if (group_count > TDC_MAX_NEARBY) {
        return TDC_ERR_CAPACITY;
    }
    for (i = 0; i < group_count; ++i) {
        TdcNearbyPhone phone;
        TdcError error = nearby_build_phone(&groups[i], discovery,
                                            devices, &phone);

        if (error != TDC_OK) {
            return error;
        }
        j = result.count;
        while (j != 0 && result.phones[j - 1].nearby_id > phone.nearby_id) {
            result.phones[j] = result.phones[j - 1];
            --j;
        }
        result.phones[j] = phone;
        ++result.count;
    }

    *out_nearby = result;
    return TDC_OK;
}

TdcError tdc_nearby_choose_connect(const TdcNearbyPhone *phone,
                                   TdcEndpointId explicit_choice,
                                   TdcEndpointId *out_endpoint_id)
{
    size_t i;
    size_t j;
    bool found = false;

    if (phone == NULL || out_endpoint_id == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    *out_endpoint_id = TDC_ENDPOINT_ID_NONE;
    if (phone->connect.count > TDC_MAX_MDNS
        || phone->pairing.count > TDC_MAX_MDNS) {
        return TDC_ERR_CAPACITY;
    }
    if (phone->connect.count == 0) {
        return TDC_ERR_NOT_FOUND;
    }

    for (i = 0; i < phone->connect.count; ++i) {
        TdcEndpointId id = phone->connect.ids[i];

        if (id == TDC_ENDPOINT_ID_NONE) {
            return TDC_ERR_INVALID_STATE;
        }
        for (j = 0; j < i; ++j) {
            if (phone->connect.ids[j] == id) {
                return TDC_ERR_INVALID_STATE;
            }
        }
        if (id == explicit_choice) {
            found = true;
        }
    }

    /* The phone contains the live snapshot produced by correlation.
     * Resolve the selected ID against its generation immediately before
     * submission to catch expiry or replacement after that snapshot.
     */
    if (explicit_choice != TDC_ENDPOINT_ID_NONE) {
        if (!found) {
            return TDC_ERR_NOT_FOUND;
        }
        *out_endpoint_id = explicit_choice;
        return TDC_OK;
    }
    if (phone->connect.count != 1
        || phone->correlation == TDC_CORRELATION_AMBIGUOUS) {
        return TDC_ERR_AMBIGUOUS;
    }
    if (phone->unique_connect_id != TDC_ENDPOINT_ID_NONE
        && phone->unique_connect_id != phone->connect.ids[0]) {
        return TDC_ERR_INVALID_STATE;
    }
    *out_endpoint_id = phone->connect.ids[0];
    return TDC_OK;
}
