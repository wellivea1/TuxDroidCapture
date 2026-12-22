#ifndef TDC_ADB_CLIENT_H
#define TDC_ADB_CLIENT_H

#include "tdc/types.h"
#include "tdc/device.h"
#include "tdc/profiles.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Linux ADB OS provider (owned by Agent A).
 *
 * Safety invariants:
 *   - NEVER invokes `adb kill-server` or kills user-owned ADB daemons.
 *   - Preflights loopback 127.0.0.1:5037 (`host:version`) to detect protocol
 *     mismatch before spawning any ADB CLI subprocess.
 *   - Formats IPv6 endpoints cleanly (`[host]:port` or `[host%if]:port` for
 *     link-local fe80::) without shell interpolation.
 *   - `tdc_adb_pair_execute()` consumes & scrubs TdcPairingSecret via stdin pipe
 *     only — pairing codes/passwords NEVER enter argv or logs.
 */

/* Resolves ADB binary path (uses custom_path if non-empty, otherwise "adb"). */
const char *tdc_adb_resolve_exe(const char *custom_path);

/* Formats a TdcEndpoint as "host:port" or "[ipv6]:port" for ADB CLI arguments. */
bool tdc_adb_format_endpoint(const TdcEndpoint *ep, char *out, size_t out_cap);

/* Checks loopback 127.0.0.1:5037 `host:version` + `adb version` compatibility.
 * Never starts or kills the ADB daemon. */
TdcError tdc_adb_check_guard(const char *adb_exe,
                             int timeout_ms,
                             const volatile int *cancel_flag,
                             TdcAdbGuard *out_guard);

/* Runs `adb devices -l` and parses via tdc_adb_parse_devices(). */
TdcError tdc_adb_list_devices(const char *adb_exe,
                              int timeout_ms,
                              const volatile int *cancel_flag,
                              TdcDeviceList *out_devices);

/* Reads the phone's own serial number over an authorized transport. A wireless
 * transport is named after its address, which changes, so this is what ties it
 * to the same phone's saved settings. */
TdcError tdc_adb_read_identity(const char *adb_exe,
                               const char *serial,
                               int timeout_ms,
                               const volatile int *cancel_flag,
                               TdcDeviceId *out_identity);

/* Runs `adb mdns services` and parses via tdc_adb_parse_mdns(). */
TdcError tdc_adb_list_mdns(const char *adb_exe,
                           uint64_t now_us,
                           uint64_t ttl_us,
                           int timeout_ms,
                           const volatile int *cancel_flag,
                           TdcMdnsBatch *out_batch);

/* Runs `adb connect <endpoint>` and parses via tdc_adb_parse_connect(). */
TdcError tdc_adb_connect_endpoint(const char *adb_exe,
                                  const TdcEndpoint *endpoint,
                                  int timeout_ms,
                                  const volatile int *cancel_flag,
                                  TdcAdbConnectResult *out_result);

/* Runs `adb disconnect <serial>`. */
TdcError tdc_adb_disconnect_serial(const char *adb_exe,
                                   const char *serial,
                                   int timeout_ms,
                                   const volatile int *cancel_flag);

/* Executes `adb pair <endpoint>` delivering secret strictly over stdin pipe.
 * Always consumes & scrubs *secret_slot on EVERY exit path. */
TdcError tdc_adb_pair_execute(const char *adb_exe,
                              const TdcEndpoint *endpoint,
                              TdcPairingSecret **secret_slot,
                              int timeout_ms,
                              const volatile int *cancel_flag,
                              TdcAdbPairResult *out_result);

/* Pure parser for `scrcpy-tdc --list-cameras --list-camera-sizes --list-displays --list-encoders`
 * including `[TDC camera API 1]` physical camera entries emitted by TdcPhysicalCameras.java. */
TdcError tdc_scrcpy_parse_capabilities(const char *text,
                                       size_t length,
                                       TdcProbeToken token,
                                       TdcCapabilities *out_caps);

/* Runs `scrcpy-tdc -s <serial> --list-cameras --list-camera-sizes --list-displays --list-encoders`
 * with explicit ADB and SCRCPY_SERVER_PATH environment overrides and parses into out_caps. */
TdcError tdc_adb_probe_capabilities(const char *scrcpy_exe,
                                    const char *server_path,
                                    const char *adb_exe,
                                    const char *serial,
                                    TdcProbeToken token,
                                    int timeout_ms,
                                    const volatile int *cancel_flag,
                                    TdcCapabilities *out_caps);

#endif /* TDC_ADB_CLIENT_H */
