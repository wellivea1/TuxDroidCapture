#ifndef TDC_DEVICE_H
#define TDC_DEVICE_H

#include "tdc/types.h"
#include "tdc/revisions.h"

#define TDC_ADB_TEXT_MAX         262144u
#define TDC_PAIR_CODE_MAX             7u
#define TDC_QR_INSTANCE_MAX          18u
#define TDC_QR_PASSWORD_MAX          17u
#define TDC_QR_PAYLOAD_MAX           96u
#define TDC_QR_TTL_US         UINT64_C(120000000)

typedef enum TdcAdbGuardState {
    TDC_ADB_GUARD_UNCHECKED = 0,
    TDC_ADB_GUARD_CHECKING,
    TDC_ADB_GUARD_COMPATIBLE,
    TDC_ADB_GUARD_NO_SERVER,
    TDC_ADB_GUARD_CONFLICT,
    TDC_ADB_GUARD_MISSING,
    TDC_ADB_GUARD_FAILED
} TdcAdbGuardState;

typedef struct TdcAdbGuard {
    TdcAdbGuardState state;
    uint32_t client_protocol_version;
    uint32_t server_protocol_version;
    bool server_version_known;
    TdcError error;
} TdcAdbGuard;

typedef enum TdcTransportKind {
    TDC_TRANSPORT_UNKNOWN = 0,
    TDC_TRANSPORT_USB,
    TDC_TRANSPORT_WIFI,
    TDC_TRANSPORT_EMULATOR
} TdcTransportKind;

typedef enum TdcDeviceState {
    TDC_DEV_UNKNOWN = 0,
    TDC_DEV_AUTHORIZED,
    TDC_DEV_UNAUTHORIZED,
    TDC_DEV_OFFLINE,
    TDC_DEV_NO_PERMISSIONS,
    TDC_DEV_BOOTLOADER,
    TDC_DEV_RECOVERY,
    TDC_DEV_SIDELOAD
} TdcDeviceState;

typedef enum TdcAddressFamily {
    TDC_ADDRESS_UNSPECIFIED = 0,
    TDC_ADDRESS_IPV4,
    TDC_ADDRESS_IPV6,
    TDC_ADDRESS_HOSTNAME
} TdcAddressFamily;

/* IPv6 addresses are stored without brackets or a textual zone suffix.
 * The interface and scope fields preserve link-local address identity.
 */
typedef struct TdcEndpoint {
    TdcAddressFamily family;
    char host[TDC_HOST_MAX];
    uint32_t ifindex;
    uint32_t scope_id;
    uint16_t port;
} TdcEndpoint;

/* A transport key is local to one inventory lifetime. A verified rebind
 * advances transport_incarnation and invalidates cached capabilities.
 */
typedef struct TdcTransportRef {
    TdcTransportKey transport_key;
    TdcGeneration transport_incarnation;
    TdcTransportKind kind;
    uint64_t adb_transport_id;
    bool has_adb_transport_id;
    char serial[TDC_SERIAL_MAX];
} TdcTransportRef;

typedef struct TdcDevice {
    TdcTransportRef transport;
    TdcDeviceState state;
    TdcDeviceId identity;
    bool identity_verified;
    char product[TDC_PRODUCT_MAX];
    char model[TDC_MODEL_MAX];
    char device_name[TDC_DEVICE_NAME_MAX];
    char usb_path[TDC_USB_PATH_MAX];
    char adb_guid[TDC_GUID_MAX];
    bool has_endpoint;
    TdcEndpoint endpoint;
} TdcDevice;

typedef struct TdcDeviceList {
    TdcRevision inventory_rev;
    size_t count;
    TdcDevice devices[TDC_MAX_DEVICES];
} TdcDeviceList;

typedef enum TdcMdnsProvider {
    TDC_MDNS_PROVIDER_UNKNOWN = 0,
    TDC_MDNS_PROVIDER_AVAHI,
    TDC_MDNS_PROVIDER_ADB
} TdcMdnsProvider;

typedef enum TdcMdnsServiceType {
    TDC_MDNS_SERVICE_UNKNOWN = 0,
    TDC_MDNS_SERVICE_CONNECT,
    TDC_MDNS_SERVICE_PAIRING
} TdcMdnsServiceType;

typedef enum TdcMdnsChange {
    TDC_MDNS_UPSERT = 0,
    TDC_MDNS_REMOVE
} TdcMdnsChange;

typedef struct TdcMdnsService {
    TdcEndpointId endpoint_id;
    TdcMdnsProvider provider;
    TdcMdnsServiceType type;
    TdcMdnsChange change;
    char instance[TDC_MDNS_INSTANCE_MAX];
    char srv_target[TDC_HOST_MAX];
    TdcEndpoint endpoint;
    TdcDeviceId verified_identity;
    bool identity_verified;
    uint64_t seen_at_us;
    uint64_t expires_at_us;
} TdcMdnsService;

/* A replacement covers only the specified provider. An incremental batch
 * can contain explicit removals. Endpoint IDs are never silently reused.
 */
typedef struct TdcMdnsBatch {
    TdcMdnsProvider provider;
    bool replace_provider;
    size_t count;
    TdcMdnsService services[TDC_MAX_MDNS];
} TdcMdnsBatch;

typedef struct TdcDiscovery {
    TdcGeneration discovery_gen;
    size_t count;
    TdcMdnsService services[TDC_MAX_MDNS];
} TdcDiscovery;

typedef enum TdcCorrelationKind {
    TDC_CORRELATION_NONE = 0,
    TDC_CORRELATION_VERIFIED_DEVICE,
    TDC_CORRELATION_SERVICE_INSTANCE,
    TDC_CORRELATION_SRV_INTERFACE,
    TDC_CORRELATION_HOST_INTERFACE,
    TDC_CORRELATION_AMBIGUOUS
} TdcCorrelationKind;

typedef struct TdcEndpointSet {
    size_t count;
    TdcEndpointId ids[TDC_MAX_MDNS];
} TdcEndpointSet;

typedef struct TdcNearbyPhone {
    TdcNearbyId nearby_id;
    TdcCorrelationKind correlation;
    TdcDeviceId identity;
    bool identity_verified;
    char label[TDC_LABEL_MAX];
    TdcEndpointSet pairing;
    TdcEndpointSet connect;
    TdcEndpointId unique_pairing_id;
    TdcEndpointId unique_connect_id;
    bool requires_endpoint_choice;
    bool already_connected;
} TdcNearbyPhone;

typedef struct TdcNearbyList {
    TdcGeneration discovery_gen;
    size_t count;
    TdcNearbyPhone phones[TDC_MAX_NEARBY];
} TdcNearbyList;

typedef struct TdcDiscoveredEndpoint {
    TdcGeneration discovery_gen;
    TdcEndpointId endpoint_id;
} TdcDiscoveredEndpoint;

typedef enum TdcEndpointTargetKind {
    TDC_TARGET_NONE = 0,
    TDC_TARGET_DISCOVERED,
    TDC_TARGET_MANUAL
} TdcEndpointTargetKind;

typedef union TdcEndpointTargetValue {
    TdcDiscoveredEndpoint discovered;
    TdcEndpoint manual;
} TdcEndpointTargetValue;

typedef struct TdcEndpointTarget {
    TdcEndpointTargetKind kind;
    TdcEndpointTargetValue value;
} TdcEndpointTarget;

typedef enum TdcPairMethod {
    TDC_PAIR_CODE = 0,
    TDC_PAIR_QR
} TdcPairMethod;

typedef enum TdcPairStage {
    TDC_PAIR_IDLE = 0,
    TDC_PAIR_WAITING_FOR_SERVICE,
    TDC_PAIR_PAIRING,
    TDC_PAIR_CHECKING_AUTO_CONNECT,
    TDC_PAIR_CHOOSING_ENDPOINT,
    TDC_PAIR_CONNECTING,
    TDC_PAIR_WAITING_FOR_AUTHORIZATION,
    TDC_PAIR_COMPLETED,
    TDC_PAIR_FAILED,
    TDC_PAIR_CANCELED,
    TDC_PAIR_EXPIRED
} TdcPairStage;

typedef struct TdcAdbPairResult {
    bool paired;
    bool has_guid;
    char guid[TDC_GUID_MAX];
} TdcAdbPairResult;

typedef struct TdcAdbConnectResult {
    bool connected;
    bool already_connected;
    bool has_endpoint;
    TdcEndpoint endpoint;
} TdcAdbConnectResult;

/* Public pairing progress contains no credential or QR payload. */
typedef struct TdcPairProgress {
    TdcPairToken token;
    TdcPairMethod method;
    TdcPairStage stage;
    TdcNearbyId nearby_id;
    TdcEndpointId pairing_endpoint_id;
    TdcEndpointId connect_endpoint_id;
    TdcEndpointSet connect_choices;
    uint64_t expires_at_us;
    TdcError error;
} TdcPairProgress;

/* Pure ADB parsers accept bounded, length-delimited input. The length
 * excludes any terminating NUL and must not exceed TDC_ADB_TEXT_MAX.
 * Embedded NULs, invalid identifiers and capacity overflow are errors.
 * Parsed inventories acquire application keys in the inventory reducer.
 */
TdcError tdc_adb_parse_version(const char text[],
                               size_t length,
                               uint32_t *out_version);

TdcError tdc_adb_parse_devices(const char text[],
                               size_t length,
                               TdcDeviceList *out_devices);

/* Parses `getprop ro.serialno`. Placeholder serials shared between phones are
 * rejected, because the result identifies one phone's saved settings. */
TdcError tdc_adb_parse_hardware_serial(const char text[],
                                       size_t length,
                                       TdcDeviceId *out_identity);

TdcError tdc_adb_parse_mdns(const char text[],
                            size_t length,
                            uint64_t now_us,
                            uint64_t ttl_us,
                            TdcMdnsBatch *out_batch);

TdcError tdc_adb_parse_endpoint(const char text[],
                                size_t length,
                                TdcEndpoint *out_endpoint);

TdcError tdc_adb_parse_pair(const char text[],
                            size_t length,
                            TdcAdbPairResult *out_result);

TdcError tdc_adb_parse_connect(const char text[],
                               size_t length,
                               TdcAdbConnectResult *out_result);

bool tdc_device_id_equal(const TdcDeviceId *a, const TdcDeviceId *b);

bool tdc_endpoint_equal(const TdcEndpoint *a, const TdcEndpoint *b);

TdcError tdc_device_find(const TdcDeviceList *devices,
                         TdcTransportSelection selection,
                         size_t *out_index);

/* A rebind requires exactly one verified identity and transport-kind match. */
TdcError tdc_device_find_rebind(const TdcDevice *previous,
                                const TdcDeviceList *current,
                                size_t *out_index);

/* Discovery reduction and correlation are deterministic for a given time.
 * Correlate by verified identity, unique instance, unique SRV/interface,
 * then unique live host/interface. Preserve every ambiguous candidate.
 * Capacity overflow must never turn ambiguity into a unique match.
 */
TdcError tdc_discovery_apply(const TdcDiscovery *current,
                              const TdcMdnsBatch *batch,
                              uint64_t now_us,
                              TdcDiscovery *out_discovery);

TdcError tdc_discovery_resolve(const TdcDiscovery *discovery,
                                TdcDiscoveredEndpoint target,
                                TdcMdnsServiceType expected_type,
                                uint64_t now_us,
                                TdcEndpoint *out_endpoint);

TdcError tdc_nearby_correlate(const TdcDiscovery *discovery,
                              const TdcDeviceList *devices,
                              uint64_t now_us,
                              TdcNearbyList *out_nearby);

TdcError tdc_nearby_choose_connect(const TdcNearbyPhone *phone,
                                   TdcEndpointId explicit_choice,
                                   TdcEndpointId *out_endpoint_id);

/* Platform-owned, one-shot credential storage. A move clears the source
 * slot. Destruction securely erases the allocation before releasing it.
 * Credentials must never enter snapshots, configuration or event payloads.
 */
typedef struct TdcPairingSecret TdcPairingSecret;

/* The callback borrows the QR payload only for its duration. */
typedef TdcError (*TdcQrPayloadConsumer)(
    const char payload[TDC_QR_PAYLOAD_MAX],
    size_t length,
    void *user_data);

/* The mutable source code buffer is scrubbed on every return path. */
TdcError tdc_pairing_secret_from_code(
    char code[TDC_PAIR_CODE_MAX],
    TdcPairingSecret **out_secret);

TdcError tdc_pairing_secret_create_qr(
    char out_instance[TDC_QR_INSTANCE_MAX],
    TdcQrPayloadConsumer consume_payload,
    void *user_data,
    TdcPairingSecret **out_secret);

TdcPairingSecret *tdc_pairing_secret_take(TdcPairingSecret **source);

void tdc_pairing_secret_scrub(TdcPairingSecret *secret);

#endif
