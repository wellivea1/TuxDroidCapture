#ifndef TDC_MDNS_PROVIDER_H
#define TDC_MDNS_PROVIDER_H

#include "tdc/device.h"

#include <glib.h>
#include <stdbool.h>

/*
 * Native Avahi mDNS discovery provider integrated with GLib GMainContext
 * (owned by Agent A).
 *
 * Browses:
 *   - _adb-tls-connect._tcp  -> TDC_MDNS_SERVICE_CONNECT
 *   - _adb-tls-pairing._tcp  -> TDC_MDNS_SERVICE_PAIRING
 *
 * Emits incremental TdcMdnsBatch callbacks directly on the GLib main context.
 * Degrades cleanly if avahi-daemon is unavailable or restarts.
 */

typedef struct TdcAvahiBrowser TdcAvahiBrowser;

typedef void (*TdcMdnsBatchFn)(const TdcMdnsBatch *batch,
                               uint64_t now_us,
                               void *user_data);

TdcAvahiBrowser *tdc_avahi_browser_create(GMainContext *context,
                                          TdcMdnsBatchFn on_batch,
                                          void *user_data);

void tdc_avahi_browser_destroy(TdcAvahiBrowser *browser);

void tdc_avahi_browser_refresh(TdcAvahiBrowser *browser);

bool tdc_avahi_browser_is_running(const TdcAvahiBrowser *browser);

#endif /* TDC_MDNS_PROVIDER_H */
