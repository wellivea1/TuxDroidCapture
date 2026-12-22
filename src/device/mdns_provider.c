#define _GNU_SOURCE

#include "mdns_provider.h"
#include "platform_internal.h"

#include <avahi-client/client.h>
#include <avahi-client/lookup.h>
#include <avahi-common/address.h>
#include <avahi-common/error.h>
#include <avahi-glib/glib-watch.h>

#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define TDC_AVAHI_RECORD_TTL_US UINT64_C(60000000)

struct TdcAvahiBrowser {
    AvahiGLibPoll       *glib_poll;
    AvahiClient         *client;
    AvahiServiceBrowser *connect_browser;
    AvahiServiceBrowser *pairing_browser;
    TdcMdnsBatchFn       on_batch;
    void                *user_data;
    bool                 running;
};

static TdcMdnsServiceType map_service_type(const char *type)
{
    if (type == NULL) {
        return TDC_MDNS_SERVICE_UNKNOWN;
    }
    if (strcmp(type, "_adb-tls-connect._tcp") == 0) {
        return TDC_MDNS_SERVICE_CONNECT;
    }
    if (strcmp(type, "_adb-tls-pairing._tcp") == 0) {
        return TDC_MDNS_SERVICE_PAIRING;
    }
    return TDC_MDNS_SERVICE_UNKNOWN;
}

static void copy_bounded(char *dst, size_t dst_cap, const char *src)
{
    if (dst == NULL || dst_cap == 0u) {
        return;
    }
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    size_t len = strlen(src);
    if (len >= dst_cap) {
        len = dst_cap - 1u;
    }
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static void on_service_resolved(AvahiServiceResolver *resolver,
                                AvahiIfIndex interface,
                                AvahiProtocol protocol,
                                AvahiResolverEvent event,
                                const char *name,
                                const char *type,
                                const char *domain,
                                const char *host_name,
                                const AvahiAddress *address,
                                uint16_t port,
                                AvahiStringList *txt,
                                AvahiLookupResultFlags flags,
                                void *userdata)
{
    (void)protocol;
    (void)domain;
    (void)txt;
    (void)flags;

    TdcAvahiBrowser *prov = (TdcAvahiBrowser *)userdata;
    if (event == AVAHI_RESOLVER_FOUND && prov != NULL && prov->on_batch != NULL
        && address != NULL && port > 0u) {
        TdcMdnsServiceType stype = map_service_type(type);
        if (stype != TDC_MDNS_SERVICE_UNKNOWN) {
            char addr_str[AVAHI_ADDRESS_STR_MAX];
            if (avahi_address_snprint(addr_str, sizeof(addr_str), address) != NULL) {
                uint64_t now_us = tdc_clock_monotonic_ns() / 1000ULL;
                TdcMdnsBatch batch;
                memset(&batch, 0, sizeof(batch));
                batch.provider = TDC_MDNS_PROVIDER_AVAHI;
                batch.replace_provider = false;
                batch.count = 1u;

                TdcMdnsService *svc = &batch.services[0];
                svc->provider = TDC_MDNS_PROVIDER_AVAHI;
                svc->type = stype;
                svc->change = TDC_MDNS_UPSERT;
                copy_bounded(svc->instance, sizeof(svc->instance), name);
                copy_bounded(svc->srv_target, sizeof(svc->srv_target), host_name);
                svc->endpoint.family = (address->proto == AVAHI_PROTO_INET6)
                                           ? TDC_ADDRESS_IPV6
                                           : TDC_ADDRESS_IPV4;
                copy_bounded(svc->endpoint.host, sizeof(svc->endpoint.host), addr_str);
                svc->endpoint.ifindex = (interface > 0) ? (uint32_t)interface : 0u;
                bool is_link_local_v6 = (address->proto == AVAHI_PROTO_INET6)
                                        && (strncasecmp(addr_str, "fe80:", 5u) == 0);
                svc->endpoint.scope_id = (is_link_local_v6 && interface > 0)
                                             ? (uint32_t)interface
                                             : 0u;
                svc->endpoint.port = port;
                svc->seen_at_us = now_us;
                svc->expires_at_us = now_us + TDC_AVAHI_RECORD_TTL_US;

                prov->on_batch(&batch, now_us, prov->user_data);
            }
        }
    }

    avahi_service_resolver_free(resolver);
}

static void on_browse_event(AvahiServiceBrowser *browser,
                            AvahiIfIndex interface,
                            AvahiProtocol protocol,
                            AvahiBrowserEvent event,
                            const char *name,
                            const char *type,
                            const char *domain,
                            AvahiLookupResultFlags flags,
                            void *userdata)
{
    (void)browser;
    (void)flags;

    TdcAvahiBrowser *prov = (TdcAvahiBrowser *)userdata;
    if (prov == NULL || prov->client == NULL) {
        return;
    }

    if (event == AVAHI_BROWSER_NEW) {
        (void)avahi_service_resolver_new(prov->client,
                                         interface,
                                         protocol,
                                         name,
                                         type,
                                         domain,
                                         protocol,
                                         (AvahiLookupFlags)0,
                                         on_service_resolved,
                                         prov);
    } else if (event == AVAHI_BROWSER_REMOVE && prov->on_batch != NULL) {
        TdcMdnsServiceType stype = map_service_type(type);
        if (stype != TDC_MDNS_SERVICE_UNKNOWN) {
            uint64_t now_us = tdc_clock_monotonic_ns() / 1000ULL;
            TdcMdnsBatch batch;
            memset(&batch, 0, sizeof(batch));
            batch.provider = TDC_MDNS_PROVIDER_AVAHI;
            batch.replace_provider = false;
            batch.count = 1u;

            TdcMdnsService *svc = &batch.services[0];
            svc->provider = TDC_MDNS_PROVIDER_AVAHI;
            svc->type = stype;
            svc->change = TDC_MDNS_REMOVE;
            copy_bounded(svc->instance, sizeof(svc->instance), name);
            svc->endpoint.ifindex = (interface > 0) ? (uint32_t)interface : 0u;
            svc->seen_at_us = now_us;
            svc->expires_at_us = now_us;

            prov->on_batch(&batch, now_us, prov->user_data);
        }
    }
}

static void stop_browsers(TdcAvahiBrowser *prov)
{
    if (prov->connect_browser != NULL) {
        avahi_service_browser_free(prov->connect_browser);
        prov->connect_browser = NULL;
    }
    if (prov->pairing_browser != NULL) {
        avahi_service_browser_free(prov->pairing_browser);
        prov->pairing_browser = NULL;
    }
}

static void start_browsers(TdcAvahiBrowser *prov)
{
    stop_browsers(prov);
    if (prov->client == NULL) {
        return;
    }
    prov->connect_browser = avahi_service_browser_new(
        prov->client, AVAHI_IF_UNSPEC, AVAHI_PROTO_UNSPEC,
        "_adb-tls-connect._tcp", NULL, (AvahiLookupFlags)0,
        on_browse_event, prov);
    prov->pairing_browser = avahi_service_browser_new(
        prov->client, AVAHI_IF_UNSPEC, AVAHI_PROTO_UNSPEC,
        "_adb-tls-pairing._tcp", NULL, (AvahiLookupFlags)0,
        on_browse_event, prov);
}

static void on_client_state(AvahiClient *client, AvahiClientState state, void *userdata)
{
    TdcAvahiBrowser *prov = (TdcAvahiBrowser *)userdata;
    if (prov == NULL) {
        return;
    }
    prov->client = client;

    switch (state) {
    case AVAHI_CLIENT_S_RUNNING:
        prov->running = true;
        start_browsers(prov);
        break;
    case AVAHI_CLIENT_FAILURE:
    case AVAHI_CLIENT_CONNECTING:
    case AVAHI_CLIENT_S_COLLISION:
    case AVAHI_CLIENT_S_REGISTERING:
    default:
        prov->running = false;
        stop_browsers(prov);
        break;
    }
}

TdcAvahiBrowser *tdc_avahi_browser_create(GMainContext *context,
                                          TdcMdnsBatchFn on_batch,
                                          void *user_data)
{
    TdcAvahiBrowser *prov = (TdcAvahiBrowser *)calloc(1u, sizeof(*prov));
    if (prov == NULL) {
        return NULL;
    }
    prov->on_batch = on_batch;
    prov->user_data = user_data;

    prov->glib_poll = avahi_glib_poll_new(context, G_PRIORITY_DEFAULT);
    if (prov->glib_poll == NULL) {
        free(prov);
        return NULL;
    }

    int err = 0;
    prov->client = avahi_client_new(avahi_glib_poll_get(prov->glib_poll),
                                    AVAHI_CLIENT_NO_FAIL,
                                    on_client_state,
                                    prov,
                                    &err);
    if (prov->client == NULL) {
        avahi_glib_poll_free(prov->glib_poll);
        free(prov);
        return NULL;
    }
    return prov;
}

void tdc_avahi_browser_destroy(TdcAvahiBrowser *provider)
{
    if (provider == NULL) {
        return;
    }
    stop_browsers(provider);
    if (provider->client != NULL) {
        avahi_client_free(provider->client);
        provider->client = NULL;
    }
    if (provider->glib_poll != NULL) {
        avahi_glib_poll_free(provider->glib_poll);
        provider->glib_poll = NULL;
    }
    free(provider);
}

void tdc_avahi_browser_refresh(TdcAvahiBrowser *provider)
{
    if (provider == NULL || !provider->running || provider->client == NULL) {
        return;
    }
    start_browsers(provider);
}

bool tdc_avahi_browser_is_running(const TdcAvahiBrowser *provider)
{
    return provider != NULL && provider->running;
}
