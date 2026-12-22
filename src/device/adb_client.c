#define _GNU_SOURCE

#include "adb_client.h"
#include "platform_internal.h"
#include "process.h"
#include "tdc/protocol.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

const char *tdc_adb_resolve_exe(const char *custom_path)
{
    if (custom_path != NULL && custom_path[0] != '\0') {
        return custom_path;
    }
    return "adb";
}

bool tdc_adb_format_endpoint(const TdcEndpoint *ep, char *out, size_t out_cap)
{
    if (ep == NULL || out == NULL || out_cap < 8u || ep->host[0] == '\0' || ep->port == 0u) {
        return false;
    }
    int n = 0;
    if (ep->family == TDC_ADDRESS_IPV6) {
        bool is_link_local = (strncasecmp(ep->host, "fe80:", 5u) == 0);
        uint32_t zone_idx = (ep->scope_id > 0u) ? ep->scope_id : ep->ifindex;
        char ifname[IF_NAMESIZE];
        if (is_link_local && zone_idx > 0u && if_indextoname(zone_idx, ifname) != NULL) {
            n = snprintf(out, out_cap, "[%s%%%s]:%u", ep->host, ifname, (unsigned)ep->port);
        } else {
            n = snprintf(out, out_cap, "[%s]:%u", ep->host, (unsigned)ep->port);
        }
    } else {
        n = snprintf(out, out_cap, "%s:%u", ep->host, (unsigned)ep->port);
    }
    return n > 0 && (size_t)n < out_cap;
}

/* Queries running ADB daemon on loopback 127.0.0.1:5037 using smart-socket protocol
 * `000chost:version` -> `OKAY00040029` (0x29 = 41). Never starts or kills adb server. */
static bool probe_adb_server_protocol_version(int timeout_ms, uint32_t *out_version)
{
    if (out_version != NULL) {
        *out_version = 0u;
    }

    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return false;
    }

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(5037u);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    int rc = connect(fd, (struct sockaddr *)&addr, sizeof(addr));
    if (rc < 0 && errno != EINPROGRESS) {
        close(fd);
        return false;
    }

    struct pollfd pfd;
    pfd.fd = fd;
    pfd.events = POLLOUT;
    pfd.revents = 0;
    if (poll(&pfd, 1u, (timeout_ms > 0) ? timeout_ms : 500) <= 0 || !(pfd.revents & POLLOUT)) {
        close(fd);
        return false;
    }

    int so_err = 0;
    socklen_t so_len = (socklen_t)sizeof(so_err);
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &so_len) != 0 || so_err != 0) {
        close(fd);
        return false;
    }

    static const char req[] = "000chost:version";
    size_t sent = 0u;
    while (sent < sizeof(req) - 1u) {
        ssize_t w = send(fd, req + sent, (sizeof(req) - 1u) - sent, MSG_NOSIGNAL);
        if (w > 0) {
            sent += (size_t)w;
        } else if (w < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
            pfd.events = POLLOUT;
            if (poll(&pfd, 1u, 300) <= 0) {
                close(fd);
                return false;
            }
        } else {
            close(fd);
            return false;
        }
    }

    /* Expect "OKAY" + 4-hex-digit length + hex protocol version (e.g. "OKAY00040029"). */
    char resp[32];
    memset(resp, 0, sizeof(resp));
    size_t got = 0u;
    while (got < 12u) {
        pfd.events = POLLIN;
        if (poll(&pfd, 1u, (timeout_ms > 0) ? timeout_ms : 500) <= 0) {
            break;
        }
        ssize_t r = recv(fd, resp + got, sizeof(resp) - 1u - got, 0);
        if (r > 0) {
            got += (size_t)r;
        } else if (r == 0) {
            break;
        } else if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
            break;
        }
    }
    close(fd);

    if (got < 8u || memcmp(resp, "OKAY", 4u) != 0) {
        return false;
    }
    char len_hex[5];
    memcpy(len_hex, resp + 4u, 4u);
    len_hex[4] = '\0';
    unsigned long payload_len = strtoul(len_hex, NULL, 16);
    if (payload_len == 0u || payload_len > 16u || got < 8u + payload_len) {
        return false;
    }

    char ver_hex[17];
    memcpy(ver_hex, resp + 8u, payload_len);
    ver_hex[payload_len] = '\0';
    char *endptr = NULL;
    unsigned long ver = strtoul(ver_hex, &endptr, 16);
    if (endptr == ver_hex || *endptr != '\0' || ver == 0u || ver > UINT32_MAX) {
        return false;
    }
    if (out_version != NULL) {
        *out_version = (uint32_t)ver;
    }
    return true;
}

TdcError tdc_adb_check_guard(const char *adb_exe,
                             int timeout_ms,
                             const volatile int *cancel_flag,
                             TdcAdbGuard *out_guard)
{
    if (out_guard == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    memset(out_guard, 0, sizeof(*out_guard));

    const char *exe = tdc_adb_resolve_exe(adb_exe);
    const char *argv[] = {exe, "version", NULL};
    char out[4096];
    char err[1024];
    TdcProcessCaptureResult res;

    if (!tdc_process_run_capture(argv, NULL, 0u,
                                 (timeout_ms > 0) ? timeout_ms : 3000,
                                 cancel_flag,
                                 out, sizeof(out), err, sizeof(err), &res)) {
        out_guard->state = TDC_ADB_GUARD_MISSING;
        out_guard->error = TDC_ERR_ADB_MISSING;
        return TDC_ERR_ADB_MISSING;
    }
    if (res.canceled) {
        out_guard->state = TDC_ADB_GUARD_FAILED;
        out_guard->error = TDC_ERR_CANCELED;
        return TDC_ERR_CANCELED;
    }
    if (res.timed_out) {
        out_guard->state = TDC_ADB_GUARD_FAILED;
        out_guard->error = TDC_ERR_TIMEOUT;
        return TDC_ERR_TIMEOUT;
    }

    uint32_t client_ver = 0u;
    TdcError parse_err = tdc_adb_parse_version(out, res.stdout_len, &client_ver);
    if (parse_err != TDC_OK) {
        out_guard->state = TDC_ADB_GUARD_FAILED;
        out_guard->error = TDC_ERR_ADB_PROTOCOL;
        return TDC_ERR_ADB_PROTOCOL;
    }
    out_guard->client_protocol_version = client_ver;

    uint32_t server_ver = 0u;
    if (probe_adb_server_protocol_version(500, &server_ver)) {
        out_guard->server_version_known = true;
        out_guard->server_protocol_version = server_ver;
        if (server_ver != client_ver) {
            out_guard->state = TDC_ADB_GUARD_CONFLICT;
            out_guard->error = TDC_ERR_ADB_CONFLICT;
            return TDC_ERR_ADB_CONFLICT;
        }
        out_guard->state = TDC_ADB_GUARD_COMPATIBLE;
        out_guard->error = TDC_OK;
        return TDC_OK;
    }

    out_guard->server_version_known = false;
    out_guard->state = TDC_ADB_GUARD_NO_SERVER;
    out_guard->error = TDC_OK;
    return TDC_OK;
}

TdcError tdc_adb_list_devices(const char *adb_exe,
                              int timeout_ms,
                              const volatile int *cancel_flag,
                              TdcDeviceList *out_devices)
{
    if (out_devices == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    const char *exe = tdc_adb_resolve_exe(adb_exe);
    const char *argv[] = {exe, "devices", "-l", NULL};
    char *out = (char *)malloc(65536u);
    char err[2048];
    if (out == NULL) {
        return TDC_ERR_NO_MEMORY;
    }

    TdcProcessCaptureResult res;
    bool ok = tdc_process_run_capture(argv, NULL, 0u,
                                      (timeout_ms > 0) ? timeout_ms : 4000,
                                      cancel_flag,
                                      out, 65536u, err, sizeof(err), &res);
    if (!ok) {
        free(out);
        return TDC_ERR_ADB_MISSING;
    }
    if (res.canceled) {
        free(out);
        return TDC_ERR_CANCELED;
    }
    if (res.timed_out) {
        free(out);
        return TDC_ERR_TIMEOUT;
    }
    if (res.exit_code != 0) {
        free(out);
        return TDC_ERR_ADB_UNAVAILABLE;
    }

    TdcError perr = tdc_adb_parse_devices(out, res.stdout_len, out_devices);
    free(out);
    return perr;
}

TdcError tdc_adb_read_identity(const char *adb_exe,
                               const char *serial,
                               int timeout_ms,
                               const volatile int *cancel_flag,
                               TdcDeviceId *out_identity)
{
    if (serial == NULL || serial[0] == '\0' || out_identity == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    const char *argv[] = {tdc_adb_resolve_exe(adb_exe), "-s", serial,
                          "shell", "getprop", "ro.serialno", NULL};
    char out[512];
    char err[512];
    TdcProcessCaptureResult res;

    if (!tdc_process_run_capture(argv, NULL, 0u,
                                 (timeout_ms > 0) ? timeout_ms : 2000,
                                 cancel_flag,
                                 out, sizeof(out), err, sizeof(err), &res)) {
        return TDC_ERR_ADB_MISSING;
    }
    if (res.canceled) {
        return TDC_ERR_CANCELED;
    }
    if (res.timed_out) {
        return TDC_ERR_TIMEOUT;
    }
    if (res.exit_code != 0) {
        return TDC_ERR_ADB_UNAVAILABLE;
    }
    return tdc_adb_parse_hardware_serial(out, res.stdout_len, out_identity);
}

TdcError tdc_adb_list_mdns(const char *adb_exe,
                           uint64_t now_us,
                           uint64_t ttl_us,
                           int timeout_ms,
                           const volatile int *cancel_flag,
                           TdcMdnsBatch *out_batch)
{
    if (out_batch == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    const char *exe = tdc_adb_resolve_exe(adb_exe);
    const char *argv[] = {exe, "mdns", "services", NULL};
    char *out = (char *)malloc(65536u);
    char err[2048];
    if (out == NULL) {
        return TDC_ERR_NO_MEMORY;
    }

    TdcProcessCaptureResult res;
    bool ok = tdc_process_run_capture(argv, NULL, 0u,
                                      (timeout_ms > 0) ? timeout_ms : 4000,
                                      cancel_flag,
                                      out, 65536u, err, sizeof(err), &res);
    if (!ok) {
        free(out);
        return TDC_ERR_ADB_MISSING;
    }
    if (res.canceled) {
        free(out);
        return TDC_ERR_CANCELED;
    }
    if (res.timed_out) {
        free(out);
        return TDC_ERR_TIMEOUT;
    }
    if (res.exit_code != 0) {
        free(out);
        return TDC_ERR_ADB_UNAVAILABLE;
    }

    TdcError perr = tdc_adb_parse_mdns(out, res.stdout_len, now_us, ttl_us, out_batch);
    free(out);
    return perr;
}

TdcError tdc_adb_connect_endpoint(const char *adb_exe,
                                  const TdcEndpoint *endpoint,
                                  int timeout_ms,
                                  const volatile int *cancel_flag,
                                  TdcAdbConnectResult *out_result)
{
    if (endpoint == NULL || out_result == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    char target[TDC_HOST_MAX + 32u];
    if (!tdc_adb_format_endpoint(endpoint, target, sizeof(target))) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    const char *exe = tdc_adb_resolve_exe(adb_exe);
    const char *argv[] = {exe, "connect", target, NULL};
    char out[4096];
    char err[2048];
    TdcProcessCaptureResult res;

    if (!tdc_process_run_capture(argv, NULL, 0u,
                                 (timeout_ms > 0) ? timeout_ms : 10000,
                                 cancel_flag,
                                 out, sizeof(out), err, sizeof(err), &res)) {
        return TDC_ERR_ADB_MISSING;
    }
    if (res.canceled) {
        return TDC_ERR_CANCELED;
    }
    if (res.timed_out) {
        return TDC_ERR_TIMEOUT;
    }

    char combined[sizeof(out) + sizeof(err) + 2u];
    size_t combined_len = 0u;
    if (res.stdout_len > 0u) {
        size_t n = (res.stdout_len < sizeof(out)) ? res.stdout_len : (sizeof(out) - 1u);
        memcpy(combined + combined_len, out, n);
        combined_len += n;
    }
    if (res.stderr_len > 0u) {
        if (combined_len > 0u && combined[combined_len - 1u] != '\n') {
            combined[combined_len++] = '\n';
        }
        size_t n = (res.stderr_len < sizeof(err)) ? res.stderr_len : (sizeof(err) - 1u);
        memcpy(combined + combined_len, err, n);
        combined_len += n;
    }
    combined[combined_len] = '\0';

    return tdc_adb_parse_connect(combined, combined_len, out_result);
}

TdcError tdc_adb_disconnect_serial(const char *adb_exe,
                                   const char *serial,
                                   int timeout_ms,
                                   const volatile int *cancel_flag)
{
    if (serial == NULL || serial[0] == '\0') {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    const char *exe = tdc_adb_resolve_exe(adb_exe);
    const char *argv[] = {exe, "disconnect", serial, NULL};
    char out[1024];
    char err[1024];
    TdcProcessCaptureResult res;

    if (!tdc_process_run_capture(argv, NULL, 0u,
                                 (timeout_ms > 0) ? timeout_ms : 5000,
                                 cancel_flag,
                                 out, sizeof(out), err, sizeof(err), &res)) {
        return TDC_ERR_ADB_MISSING;
    }
    if (res.canceled) {
        return TDC_ERR_CANCELED;
    }
    if (res.timed_out) {
        return TDC_ERR_TIMEOUT;
    }
    return (res.exit_code == 0) ? TDC_OK : TDC_ERR_IO;
}

static uint32_t parse_max_fps_in_braces(const char *line)
{
    const char *p = strstr(line, "fps={");
    if (p == NULL) {
        p = strstr(line, "fps=[");
    }
    if (p == NULL) {
        return 0u;
    }
    p += 5u;
    uint32_t best = 0u;
    while (*p != '\0' && *p != '}' && *p != ']') {
        if (*p >= '0' && *p <= '9') {
            char *end = NULL;
            unsigned long v = strtoul(p, &end, 10);
            if (end > p && v <= 240u && (uint32_t)v > best) {
                best = (uint32_t)v;
            }
            p = (end > p) ? end : (p + 1);
        } else {
            p++;
        }
    }
    return best;
}

static bool parse_double_after(const char *line, const char *key, double *out_val)
{
    const char *p = strstr(line, key);
    if (p == NULL) {
        return false;
    }
    p += strlen(key);
    char *end = NULL;
    double v = strtod(p, &end);
    if (end == p) {
        return false;
    }
    *out_val = v;
    return true;
}

static bool camera_shape_within_protocol(unsigned long w, unsigned long h)
{
    return w >= 64u && h >= 64u
        && w >= TDC_FRAME_MIN_DIM && h >= TDC_FRAME_MIN_DIM
        && w <= TDC_FRAME_MAX_DIM && h <= TDC_FRAME_MAX_DIM
        && (w & 1u) == 0u && (h & 1u) == 0u
        && (uint64_t)w * (uint64_t)h <= (uint64_t)TDC_FRAME_MAX_PIXELS;
}

static void parse_camera_line(const char *line,
                              TdcCapabilities *caps,
                              int *cur_cam_idx,
                              uint32_t *cur_cam_max_fps)
{
    const char *id_pos = strstr(line, "--camera-id=");
    if (id_pos == NULL || caps->camera_count >= TDC_MAX_CAMERAS) {
        return;
    }
    id_pos += 12u;
    size_t id_len = 0u;
    while (id_pos[id_len] != '\0' && id_pos[id_len] != ' ' && id_pos[id_len] != '\t'
           && id_pos[id_len] != '(' && id_pos[id_len] != '\r' && id_pos[id_len] != '\n') {
        id_len++;
    }
    if (id_len == 0u || id_len >= TDC_CAMERA_ID_MAX * 2u) {
        return;
    }

    TdcCameraInfo *cam = &caps->cameras[caps->camera_count];
    memset(cam, 0, sizeof(*cam));

    static const char phys_prefix[] = "tdc-physical:";
    if (id_len > sizeof(phys_prefix) - 1u
        && strncmp(id_pos, phys_prefix, sizeof(phys_prefix) - 1u) == 0) {
        const char *rest = id_pos + (sizeof(phys_prefix) - 1u);
        size_t rest_len = id_len - (sizeof(phys_prefix) - 1u);
        const char *colon = (const char *)memchr(rest, ':', rest_len);
        if (colon == NULL || colon == rest || (size_t)(colon - rest) >= TDC_CAMERA_ID_MAX) {
            return;
        }
        size_t log_len = (size_t)(colon - rest);
        size_t phy_len = rest_len - log_len - 1u;
        if (phy_len == 0u || phy_len >= TDC_CAMERA_ID_MAX) {
            return;
        }
        cam->camera.kind = TDC_CAMERA_PHYSICAL;
        memcpy(cam->camera.camera_id, rest, log_len);
        cam->camera.camera_id[log_len] = '\0';
        memcpy(cam->camera.physical_id, colon + 1u, phy_len);
        cam->camera.physical_id[phy_len] = '\0';
        cam->physical_binding_supported = true;
    } else {
        if (id_len >= TDC_CAMERA_ID_MAX) {
            return;
        }
        cam->camera.kind = TDC_CAMERA_LOGICAL;
        memcpy(cam->camera.camera_id, id_pos, id_len);
        cam->camera.camera_id[id_len] = '\0';
    }

    if (strstr(line, "(back") != NULL || strstr(line, " back,") != NULL) {
        cam->facing = TDC_CAMERA_FACING_BACK;
    } else if (strstr(line, "(front") != NULL || strstr(line, " front,") != NULL) {
        cam->facing = TDC_CAMERA_FACING_FRONT;
    } else if (strstr(line, "(external") != NULL || strstr(line, " external,") != NULL) {
        cam->facing = TDC_CAMERA_FACING_EXTERNAL;
    } else {
        cam->facing = TDC_CAMERA_FACING_UNKNOWN;
    }

    double focal = 0.0;
    if (parse_double_after(line, "focal-mm=", &focal) && focal > 0.0) {
        cam->has_focal_length = true;
        cam->focal_length_mm = focal;
    }
    double sw = 0.0;
    if (parse_double_after(line, "sensor-width-mm=", &sw) && sw > 0.0) {
        cam->has_sensor_size = true;
        cam->sensor_width_mm = sw;
    }
    const char *zr = strstr(line, "zoom-range=[");
    if (zr != NULL) {
        double zmin = 0.0, zmax = 0.0;
        if (sscanf(zr + 12u, "%lf , %lf", &zmin, &zmax) == 2 && zmin > 0.0 && zmax >= zmin) {
            cam->has_zoom_range = true;
            cam->min_zoom = zmin;
            cam->max_zoom = zmax;
        }
    }

    uint32_t max_fps = parse_max_fps_in_braces(line);
    if (cur_cam_max_fps != NULL) {
        *cur_cam_max_fps = max_fps;
    }
    /* Seed sensor size from header line if valid within Export Protocol v4 bounds. */
    const char *paren = strchr(line, '(');
    if (paren != NULL) {
        const char *scan = paren;
        while ((scan = strchr(scan, 'x')) != NULL) {
            if (scan > paren && scan[-1] >= '0' && scan[-1] <= '9'
                && scan[1] >= '0' && scan[1] <= '9') {
                const char *wstart = scan - 1;
                while (wstart > paren && wstart[-1] >= '0' && wstart[-1] <= '9') {
                    wstart--;
                }
                unsigned long w = strtoul(wstart, NULL, 10);
                unsigned long h = strtoul(scan + 1, NULL, 10);
                if (camera_shape_within_protocol(w, h)) {
                    cam->sizes[0].size.width = (uint32_t)w;
                    cam->sizes[0].size.height = (uint32_t)h;
                    cam->sizes[0].max_fps = max_fps;
                    cam->sizes[0].max_fps_known = (max_fps > 0u);
                    cam->size_count = 1u;
                    break;
                }
            }
            scan++;
        }
    }

    *cur_cam_idx = (int)caps->camera_count;
    caps->camera_count++;
    caps->camera_supported = true;
}

TdcError tdc_scrcpy_parse_capabilities(const char *text,
                                       size_t length,
                                       TdcProbeToken token,
                                       TdcCapabilities *out_caps)
{
    if (text == NULL || out_caps == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    memset(out_caps, 0, sizeof(*out_caps));
    out_caps->token = token;
    out_caps->phone_mic_supported = true;

    int cur_cam = -1;
    uint32_t cur_cam_max_fps = 0u;
    size_t pos = 0u;
    while (pos < length) {
        size_t end = pos;
        while (end < length && text[end] != '\n') {
            end++;
        }
        size_t line_len = end - pos;
        if (line_len > 0u && text[pos + line_len - 1u] == '\r') {
            line_len--;
        }

        char line[512];
        size_t copy_len = (line_len < sizeof(line) - 1u) ? line_len : (sizeof(line) - 1u);
        memcpy(line, text + pos, copy_len);
        line[copy_len] = '\0';

        if (strstr(line, "[TDC camera API 1]") != NULL) {
            out_caps->physical_camera_extension = true;
        } else if (strstr(line, "--camera-id=") != NULL) {
            parse_camera_line(line, out_caps, &cur_cam, &cur_cam_max_fps);
        } else if (cur_cam >= 0 && strstr(line, "- ") != NULL) {
            const char *dash = strstr(line, "- ");
            unsigned long w = 0u, h = 0u;
            if (sscanf(dash + 2u, "%lux%lu", &w, &h) == 2
                && camera_shape_within_protocol(w, h)) {
                TdcCameraInfo *cam = &out_caps->cameras[cur_cam];
                bool dup = false;
                for (size_t i = 0u; i < cam->size_count; ++i) {
                    if (cam->sizes[i].size.width == (uint32_t)w
                        && cam->sizes[i].size.height == (uint32_t)h) {
                        dup = true;
                        break;
                    }
                }
                if (!dup && cam->size_count < TDC_MAX_SIZES) {
                    uint32_t line_fps = parse_max_fps_in_braces(line);
                    uint32_t inherit_fps = (line_fps > 0u) ? line_fps : cur_cam_max_fps;
                    cam->sizes[cam->size_count].size.width = (uint32_t)w;
                    cam->sizes[cam->size_count].size.height = (uint32_t)h;
                    cam->sizes[cam->size_count].max_fps = inherit_fps;
                    cam->sizes[cam->size_count].max_fps_known = (inherit_fps > 0u);
                    cam->size_count++;
                }
            }
        } else if (strstr(line, "--display-id=") != NULL) {
            cur_cam = -1;
            if (out_caps->display_count < TDC_MAX_DISPLAYS) {
                const char *dp = strstr(line, "--display-id=");
                unsigned long did = 0u;
                unsigned long dw = 0u, dh = 0u;
                if (sscanf(dp + 13u, "%lu", &did) == 1) {
                    TdcDisplayInfo *disp = &out_caps->displays[out_caps->display_count];
                    memset(disp, 0, sizeof(*disp));
                    disp->display_id = (uint32_t)did;
                    (void)snprintf(disp->name, sizeof(disp->name), "Display %lu", did);
                    const char *lp = strchr(dp, '(');
                    if (lp != NULL && sscanf(lp + 1u, "%lux%lu", &dw, &dh) == 2) {
                        disp->native_size.width = (uint32_t)dw;
                        disp->native_size.height = (uint32_t)dh;
                    }
                    out_caps->display_count++;
                    out_caps->screen_supported = true;
                }
            }
        } else if (strstr(line, "--video-codec=") != NULL && strstr(line, "--video-encoder=") != NULL) {
            cur_cam = -1;
            if (out_caps->encoder_count < TDC_MAX_ENCODERS) {
                TdcVideoCodec vc = TDC_VIDEO_CODEC_AUTO;
                if (strstr(line, "--video-codec=h264") != NULL) {
                    vc = TDC_VIDEO_CODEC_H264;
                } else if (strstr(line, "--video-codec=h265") != NULL) {
                    vc = TDC_VIDEO_CODEC_H265;
                } else if (strstr(line, "--video-codec=av1") != NULL) {
                    vc = TDC_VIDEO_CODEC_AV1;
                }
                const char *ep = strstr(line, "--video-encoder=");
                if (vc != TDC_VIDEO_CODEC_AUTO && ep != NULL) {
                    ep += 16u;
                    size_t nlen = 0u;
                    while (ep[nlen] != '\0' && ep[nlen] != ' ' && ep[nlen] != '\t' && ep[nlen] != '\'') {
                        nlen++;
                    }
                    if (nlen > 0u && nlen < TDC_ENCODER_NAME_MAX) {
                        TdcEncoderInfo *enc = &out_caps->encoders[out_caps->encoder_count];
                        memset(enc, 0, sizeof(*enc));
                        enc->codec = vc;
                        memcpy(enc->name, ep, nlen);
                        enc->name[nlen] = '\0';
                        if (strstr(line, "(hw)") != NULL) {
                            enc->hardware_known = true;
                            enc->hardware = true;
                        } else if (strstr(line, "(sw)") != NULL) {
                            enc->hardware_known = true;
                            enc->hardware = false;
                        }
                        out_caps->encoder_count++;
                    }
                }
            }
        }

        pos = (end < length) ? (end + 1u) : length;
    }

    if (out_caps->display_count == 0u) {
        out_caps->display_count = 1u;
        out_caps->displays[0].display_id = 0u;
        strcpy(out_caps->displays[0].name, "Built-in Display");
        out_caps->screen_supported = true;
    }
    return TDC_OK;
}

TdcError tdc_adb_probe_capabilities(const char *scrcpy_exe,
                                    const char *server_path,
                                    const char *adb_exe,
                                    const char *serial,
                                    TdcProbeToken token,
                                    int timeout_ms,
                                    const volatile int *cancel_flag,
                                    TdcCapabilities *out_caps)
{
    if (serial == NULL || serial[0] == '\0' || out_caps == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    const char *exe = (scrcpy_exe != NULL && scrcpy_exe[0] != '\0') ? scrcpy_exe : "scrcpy-tdc";
    const char *adb = tdc_adb_resolve_exe(adb_exe);

    char env_adb[TDC_PATH_MAX + 16u];
    char env_srv[TDC_PATH_MAX + 32u];
    const char *envp[3] = { NULL, NULL, NULL };
    size_t envc = 0u;
    if (snprintf(env_adb, sizeof(env_adb), "ADB=%s", adb) > 0) {
        envp[envc++] = env_adb;
    }
    if (server_path != NULL && server_path[0] != '\0'
        && snprintf(env_srv, sizeof(env_srv), "SCRCPY_SERVER_PATH=%s", server_path) > 0) {
        envp[envc++] = env_srv;
    }

    const char *argv[] = {
        exe, "-s", serial,
        "--list-cameras", "--list-camera-sizes",
        "--list-displays", "--list-encoders",
        NULL
    };

    char *out = (char *)malloc(131072u);
    char *err = (char *)malloc(32768u);
    if (out == NULL || err == NULL) {
        free(out);
        free(err);
        return TDC_ERR_NO_MEMORY;
    }

    TdcProcessCaptureResult res;
    bool spawned = tdc_process_run_capture_env(argv, envp, NULL, 0u,
                                               (timeout_ms > 0) ? timeout_ms : 10000,
                                               cancel_flag,
                                               out, 131072u,
                                               err, 32768u,
                                               &res);
    if (!spawned) {
        free(out);
        free(err);
        return TDC_ERR_DEPENDENCY;
    }
    if (res.canceled) {
        free(out);
        free(err);
        return TDC_ERR_CANCELED;
    }
    if (res.timed_out) {
        free(out);
        free(err);
        return TDC_ERR_TIMEOUT;
    }

    /* scrcpy prints INFO lines to stdout or stderr depending on build; combine both. */
    size_t comb_len = res.stdout_len + res.stderr_len + 2u;
    char *comb = (char *)malloc(comb_len);
    if (comb == NULL) {
        free(out);
        free(err);
        return TDC_ERR_NO_MEMORY;
    }
    memcpy(comb, out, res.stdout_len);
    comb[res.stdout_len] = '\n';
    memcpy(comb + res.stdout_len + 1u, err, res.stderr_len);
    comb[res.stdout_len + 1u + res.stderr_len] = '\0';

    TdcError perr = tdc_scrcpy_parse_capabilities(comb,
                                                  res.stdout_len + 1u + res.stderr_len,
                                                  token,
                                                  out_caps);
    free(comb);
    free(out);
    free(err);

    if (res.exit_code != 0 && out_caps->camera_count == 0u && out_caps->encoder_count == 0u) {
        return TDC_ERR_PROBE_FAILED;
    }
    return perr;
}
