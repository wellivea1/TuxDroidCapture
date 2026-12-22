#define _GNU_SOURCE

#include "adb_client.h"
#include "tdc/composition.h"
#include "tdc/config.h"
#include "tdc/device.h"
#include "tdc/diagnostics.h"
#include "tdc/profiles.h"

#include <assert.h>
#include <math.h>
#include <net/if.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void test_adb_parsers_and_correlator(void)
{
    uint32_t ver = 0u;
    const char *vtxt = "Android Debug Bridge version 1.0.41\nVersion 37.0.1-12345\n";
    assert(tdc_adb_parse_version(vtxt, strlen(vtxt), &ver) == TDC_OK);
    assert(ver == 41u);

    const char *dtxt =
        "List of devices attached\n"
        "R5CX9999999            device usb:1-2 product:dm1q model:SM_S911U1 device:dm1q transport_id:4\n"
        "192.168.1.50:41235     unauthorized transport_id:5\n";
    TdcDeviceList devs;
    assert(tdc_adb_parse_devices(dtxt, strlen(dtxt), &devs) == TDC_OK);
    assert(devs.count == 2u);
    assert(devs.devices[0].state == TDC_DEV_AUTHORIZED);
    assert(devs.devices[0].transport.kind == TDC_TRANSPORT_USB);
    assert(devs.devices[1].state == TDC_DEV_UNAUTHORIZED);
    assert(devs.devices[1].transport.kind == TDC_TRANSPORT_WIFI);

    /* The phone's own serial identifies a wireless transport. Values shared by
     * many phones must never select another phone's saved settings. */
    TdcDeviceId hw;
    assert(tdc_adb_parse_hardware_serial("R5CX9999999\r\n", 13u, &hw) == TDC_OK);
    assert(strcmp(hw.value, "R5CX9999999") == 0);
    static const char *const bad_serials[] = {
        "", "\n", "unknown\n", "0000000000\n", "0123456789ABCDEF\n",
        "????????\n", "two words\n", "error: closed\nR5CX9999999\n",
    };
    for (size_t i = 0u; i < sizeof(bad_serials) / sizeof(bad_serials[0]); ++i) {
        assert(tdc_adb_parse_hardware_serial(bad_serials[i], strlen(bad_serials[i]), &hw) != TDC_OK);
        assert(hw.value[0] == '\0');
    }

    /* Endpoint strict parser (IPv4, IPv6, invalid rejection) */
    TdcEndpoint ep;
    assert(tdc_adb_parse_endpoint("192.168.1.50:41235", 18u, &ep) == TDC_OK);
    assert(ep.family == TDC_ADDRESS_IPV4 && ep.port == 41235u);
    assert(tdc_adb_parse_endpoint("[fe80::1]:5555", 14u, &ep) == TDC_OK);
    assert(ep.family == TDC_ADDRESS_IPV6 && ep.port == 5555u);
    assert(tdc_adb_parse_endpoint("192.168.1.50:0", 14u, &ep) != TDC_OK);
    assert(tdc_adb_parse_endpoint("192.168.1.50:99999", 18u, &ep) != TDC_OK);

    /* Endpoint formatting: IPv4, global IPv6 (no %zone), link-local IPv6 (with %ifname) */
    char formatted[TDC_HOST_MAX + 32u];
    TdcEndpoint v4_ep;
    assert(tdc_adb_parse_endpoint("192.168.1.50:41235", 18u, &v4_ep) == TDC_OK);
    assert(tdc_adb_format_endpoint(&v4_ep, formatted, sizeof(formatted)));
    assert(strcmp(formatted, "192.168.1.50:41235") == 0);

    unsigned int lo_idx = if_nametoindex("lo");
    assert(lo_idx > 0u);
    TdcEndpoint global_v6;
    assert(tdc_adb_parse_endpoint("[2600:1700:1234::5]:41235", 25u, &global_v6) == TDC_OK);
    global_v6.scope_id = lo_idx;
    global_v6.ifindex = lo_idx;
    assert(tdc_adb_format_endpoint(&global_v6, formatted, sizeof(formatted)));
    assert(strcmp(formatted, "[2600:1700:1234::5]:41235") == 0);

    TdcEndpoint link_local_v6;
    assert(tdc_adb_parse_endpoint("[fe80::1]:41235", 15u, &link_local_v6) == TDC_OK);
    link_local_v6.scope_id = lo_idx;
    link_local_v6.ifindex = lo_idx;
    assert(tdc_adb_format_endpoint(&link_local_v6, formatted, sizeof(formatted)));
    assert(strcmp(formatted, "[fe80::1%lo]:41235") == 0);

    /* Pair & connect result parsing (including combined stdout prompt + stderr error) */
    TdcAdbPairResult pr;
    const char *ptxt =
        "Enter pairing code: \n"
        "Successfully paired to 192.168.1.50:37099 [guid=adb-R5CX9999999-abc123]\n";
    assert(tdc_adb_parse_pair(ptxt, strlen(ptxt), &pr) == TDC_OK);
    assert(pr.paired && pr.has_guid);
    assert(strcmp(pr.guid, "adb-R5CX9999999-abc123") == 0);

    const char *perr_txt =
        "Enter pairing code: \n"
        "Failed: Wrong password or connection was dropped.\n";
    assert(tdc_adb_parse_pair(perr_txt, strlen(perr_txt), &pr) == TDC_ERR_PAIR_FAILED);

    TdcAdbConnectResult cr;
    const char *ctxt = "connected to 192.168.1.50:41235\n";
    assert(tdc_adb_parse_connect(ctxt, strlen(ctxt), &cr) == TDC_OK);
    assert(cr.connected && !cr.already_connected);
    const char *cerr_txt = "failed to connect to 192.168.1.50:41235\n";
    assert(tdc_adb_parse_connect(cerr_txt, strlen(cerr_txt), &cr) == TDC_ERR_CONNECT_FAILED);

    /* mDNS parsing & strict nearby correlation */
    const char *mtxt =
        "adb-R5CX9999999-xyz\t_adb-tls-connect._tcp\t192.168.1.50:41235\n"
        "adb-R5CX9999999-xyz\t_adb-tls-pairing._tcp\t192.168.1.50:37099\n";
    TdcMdnsBatch batch;
    assert(tdc_adb_parse_mdns(mtxt, strlen(mtxt), 1000000ULL, 60000000ULL, &batch) == TDC_OK);
    assert(batch.count == 2u);

    TdcDiscovery disc, next_disc;
    memset(&disc, 0, sizeof(disc));
    assert(tdc_discovery_apply(&disc, &batch, 1000000ULL, &next_disc) == TDC_OK);
    assert(next_disc.count == 2u);

    TdcNearbyList nearby;
    assert(tdc_nearby_correlate(&next_disc, &devs, 2000000ULL, &nearby) == TDC_OK);
    assert(nearby.count == 1u);
    assert(nearby.phones[0].connect.count == 1u);
    assert(nearby.phones[0].pairing.count == 1u);
}

static void test_config_toml_roundtrip_and_write_protect(void)
{
    TdcConfig cfg;
    tdc_config_defaults(&cfg);
    /* V4L2 virtual camera output must be enabled by default so video apps see TuxDroid Camera. */
    assert(cfg.outputs.v4l2_enabled);
    assert(strcmp(cfg.outputs.v4l2_device, "/dev/video10") == 0);
    cfg.appearance.color_scheme = TDC_COLOR_DARK;
    cfg.video.preferred_width = 1920u;
    cfg.video.preferred_height = 1080u;
    cfg.video.preferred_fps = 60u;
    cfg.video.pacing = TDC_PACING_MINIMUM;
    cfg.outputs.v4l2_enabled = true;
    strcpy(cfg.outputs.v4l2_device, "/dev/video10");

    char *toml = (char *)malloc(TDC_CONFIG_TOML_MAX);
    assert(toml != NULL);
    size_t len = 0u;
    assert(tdc_config_encode_toml(&cfg, toml, TDC_CONFIG_TOML_MAX, &len) == TDC_OK);
    assert(len > 0u);

    TdcConfig decoded;
    TdcConfigReport rep;
    assert(tdc_config_decode_toml(toml, len, &decoded, &rep) == TDC_OK);
    assert(rep.status == TDC_CONFIG_LOADED);
    assert(tdc_config_can_save(&rep, false));
    assert(decoded.appearance.color_scheme == TDC_COLOR_DARK);
    assert(decoded.video.preferred_width == 1920u);
    assert(decoded.video.preferred_fps == 60u);
    assert(decoded.video.pacing == TDC_PACING_MINIMUM);

    /* Every pacing choice survives a restart. */
    for (int p = TDC_PACING_SMOOTH; p <= TDC_PACING_MINIMUM; ++p) {
        cfg.video.pacing = (TdcPacing)p;
        assert(tdc_config_encode_toml(&cfg, toml, TDC_CONFIG_TOML_MAX, &len) == TDC_OK);
        assert(strstr(toml, p == TDC_PACING_BALANCED ? "\"balanced\""
                          : p == TDC_PACING_SMOOTH ? "\"smooth\"" : "\"minimum\"") != NULL);
        assert(tdc_config_decode_toml(toml, len, &decoded, &rep) == TDC_OK);
        assert(rep.status == TDC_CONFIG_LOADED && decoded.video.pacing == (TdcPacing)p);
    }
    assert(decoded.outputs.v4l2_enabled);
    assert(strcmp(decoded.outputs.v4l2_device, "/dev/video10") == 0);

    /* Future schema version MUST be write-protected! */
    const char *future_toml = "schema_version = 999\n";
    TdcConfig fut_cfg;
    TdcConfigReport fut_rep;
    assert(tdc_config_decode_toml(future_toml, strlen(future_toml), &fut_cfg, &fut_rep) != TDC_OK);
    assert(fut_rep.status == TDC_CONFIG_FUTURE_VERSION);
    assert(fut_rep.write_protected);
    assert(!tdc_config_can_save(&fut_rep, true));

    free(toml);
}

static void test_composition_zoom_anchor_and_scaler(void)
{
    TdcComposition comp, zoomed;
    tdc_composition_defaults(&comp);

    TdcSize src = {1920u, 1080u};
    TdcSize dst = {1280u, 720u};
    TdcNormalizedPoint anchor = {0.25, 0.75};

    TdcCompositionRects r0, r1;
    TdcNormalizedPoint p0, p1;
    assert(tdc_composition_rects(&comp, src, dst, &r0) == TDC_OK);
    assert(tdc_composition_map_point(&r0, anchor, &p0) == TDC_OK);

    assert(tdc_composition_zoom_at(&comp, src, dst, anchor, 2.5, &zoomed) == TDC_OK);
    assert(tdc_composition_rects(&zoomed, src, dst, &r1) == TDC_OK);
    assert(tdc_composition_map_point(&r1, anchor, &p1) == TDC_OK);
    /* Zoom-at-anchor invariant: source point under cursor stays stationary! */
    assert(fabs(p1.x - p0.x) < 1e-4 && fabs(p1.y - p0.y) < 1e-4);

    /* EWA downscale fallback over 3.5x -> Lanczos 3 */
    TdcScalerSelection ssel;
    assert(tdc_composition_select_scaler(&comp, TDC_COMPOSITION_OUTPUT, 4.0, false, &ssel) == TDC_OK);
    assert(ssel.effective == TDC_SCALER_LANCZOS_3 && ssel.downscale_fallback);
}

static void test_diagnostics_and_allowlist_redaction(void)
{
    TdcDiagnostics diag;
    tdc_diagnostics_defaults(&diag);

    TdcDiagnosticEntry entry;
    memset(&entry, 0, sizeof(entry));
    entry.monotonic_us = 123456ULL;
    entry.level = TDC_LOG_INFO;
    entry.stage = TDC_STAGE_CAMERA_OUTPUT;
    entry.code = TDC_DIAG_STATE_CHANGED;
    entry.error = TDC_OK;
    assert(tdc_diagnostics_append(&diag.log, &entry) == TDC_OK);
    assert(diag.log.count == 1u);

    TdcRedactedDiagnostics red;
    assert(tdc_redaction_build(&diag, &red) == TDC_OK);

    size_t req_len = 0u;
    assert(tdc_redaction_encode(&red, NULL, 0u, &req_len) != TDC_OK);
    assert(req_len > 64u);

    char *buf = (char *)malloc(req_len + 1u);
    assert(buf != NULL);
    size_t written = 0u;
    assert(tdc_redaction_encode(&red, buf, req_len + 1u, &written) == TDC_OK);
    assert(written == req_len);
    assert(strstr(buf, "TuxDroid Capture diagnostics") != NULL);
    assert(strstr(buf, "schema_version=1") != NULL);
    free(buf);
}

static void test_live_host_adb_guard(void)
{
    /* Exercises real installed `adb version` + non-intrusive 127.0.0.1:5037 probe
     * without ever spawning or killing an adb server! */
    TdcAdbGuard guard;
    TdcError err = tdc_adb_check_guard("adb", 3000, NULL, &guard);
    printf("Host ADB guard: err=%d state=%d client_proto=%u server_known=%d\n",
           (int)err, (int)guard.state, guard.client_protocol_version,
           guard.server_version_known ? 1 : 0);
    assert(err == TDC_OK);
    assert(guard.client_protocol_version >= 41u);
    assert(guard.state == TDC_ADB_GUARD_COMPATIBLE || guard.state == TDC_ADB_GUARD_NO_SERVER);
}

int main(void)
{
    test_adb_parsers_and_correlator();
    test_config_toml_roundtrip_and_write_protect();
    test_composition_zoom_anchor_and_scaler();
    test_diagnostics_and_allowlist_redaction();
    test_live_host_adb_guard();
    puts("test_core_pure: PASS");
    return 0;
}
