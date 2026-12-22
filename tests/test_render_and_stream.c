#define _GNU_SOURCE

#include "adb_client.h"
#include "cpu_renderer.h"
#include "export_stream.h"
#include "scrcpy_argv.h"
#include "tdc/composition.h"
#include "tdc/profiles.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static void test_cpu_renderer_with_composition(void)
{
    /* Build a 64x32 NV12 source frame: left half bright (Y=220), right half dark (Y=40). */
    const uint32_t sw = 64u, sh = 32u;
    size_t src_sz = tdc_slate_buffer_size(sw, sh, TDC_SLATE_FMT_NV12);
    uint8_t *src_nv12 = (uint8_t *)malloc(src_sz);
    assert(src_nv12 != NULL);
    for (uint32_t y = 0u; y < sh; ++y) {
        for (uint32_t x = 0u; x < sw; ++x) {
            src_nv12[y * sw + x] = (x < sw / 2u) ? 220u : 40u;
        }
    }
    memset(src_nv12 + (size_t)sw * sh, 128, (size_t)sw * sh / 2u);

    TdcCpuSourceFrame src = {
        .width = sw,
        .height = sh,
        .format = TDC_DIAG_VIDEO_NV12,
        .data = src_nv12,
        .size = src_sz,
    };

    TdcComposition comp;
    tdc_composition_defaults(&comp);

    /* 1. Standard unmirrored 64x32 -> 64x32 BGRA: left pixel bright, right pixel dark. */
    uint8_t bgra[64u * 32u * 4u];
    assert(tdc_cpu_compose_bgra(&src, &comp, TDC_COMPOSITION_PREVIEW, 64u, 32u, bgra, sizeof(bgra)));
    assert(bgra[(16u * 64u + 8u) * 4u + 1u] > 200u);   /* left G bright */
    assert(bgra[(16u * 64u + 56u) * 4u + 1u] < 50u);   /* right G dark */

    /* 2. Horizontal mirror swaps bright side to the right! */
    comp.transform.mirror = true;
    assert(tdc_cpu_compose_bgra(&src, &comp, TDC_COMPOSITION_PREVIEW, 64u, 32u, bgra, sizeof(bgra)));
    assert(bgra[(16u * 64u + 8u) * 4u + 1u] < 50u);    /* left G now dark */
    assert(bgra[(16u * 64u + 56u) * 4u + 1u] > 200u);  /* right G now bright */

    /* 3. Fit mode with 90-degree rotation into 64x64: pillarbox margins remain opaque black. */
    comp.transform.mirror = false;
    comp.transform.rotation = TDC_ROTATION_90;
    comp.transform.framing = TDC_FRAMING_FIT;
    uint8_t sq_bgra[64u * 64u * 4u];
    uint8_t sq_nv12[64u * 64u * 3u / 2u];
    assert(tdc_cpu_compose_output(&src, &comp, 64u, 64u, TDC_SLATE_FMT_NV12,
                                  sq_bgra, sizeof(sq_bgra), sq_nv12, sizeof(sq_nv12)));
    /* Left margin (x=2, y=32) is outside pillarboxed 32x64 image -> black (0,0,0,255). */
    assert(sq_bgra[(32u * 64u + 2u) * 4u + 0u] == 0u);
    assert(sq_bgra[(32u * 64u + 2u) * 4u + 3u] == 255u);
    /* Top vs bottom inside rotated image shows bright/dark split along Y axis. */
    assert(sq_nv12[8u * 64u + 32u] != sq_nv12[56u * 64u + 32u]);

    /* Untransformed native YUV never needs an RGB round trip. */
    uint8_t native[64u * 32u * 3u / 2u];
    assert(!tdc_cpu_copy_native_nv12(&src, &comp, sw, sh, native, sizeof(native)));
    tdc_composition_defaults(&comp);
    assert(tdc_cpu_copy_native_nv12(&src, &comp, sw, sh, native, sizeof(native)));
    assert(memcmp(native, src_nv12, src_sz) == 0);
    assert(!tdc_cpu_copy_native_nv12(&src, &comp, sw, sh, native, sizeof(native) - 1));
    src.format = TDC_DIAG_VIDEO_I420;
    memset(src_nv12 + sw * sh, 40, sw * sh / 4);
    memset(src_nv12 + sw * sh * 5 / 4, 220, sw * sh / 4);
    assert(tdc_cpu_copy_native_nv12(&src, &comp, sw, sh, native, sizeof(native)));
    for (size_t i = sw * sh; i < src_sz; i += 2)
        assert(native[i] == 40 && native[i + 1] == 220);
    comp.digital_zoom = 1.25;
    assert(!tdc_cpu_copy_native_nv12(&src, &comp, sw, sh, native, sizeof(native)));
    free(src_nv12);
}

static void test_export_stream_af_unix(void)
{
    int sv[2] = {-1, -1};
    assert(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) == 0);

    TdcExportReader reader;
    tdc_export_reader_init(&reader, sv[0]);

    /* Packet 1: small video packet */
    uint8_t small_payload[16];
    for (size_t i = 0u; i < sizeof(small_payload); ++i) {
        small_payload[i] = (uint8_t)(i + 1u);
    }
    TdcWireHeader h1 = {
        .magic = TDC_EXPORT_MAGIC,
        .version = TDC_EXPORT_VERSION,
        .type = TDC_WIRE_MSG_PACKET,
        .stream = TDC_WIRE_STREAM_VIDEO,
        .codec = TDC_WIRE_CODEC_H264,
        .width = 1280u,
        .height = 720u,
        .flags = TDC_WIRE_FLAG_KEYFRAME,
        .size = sizeof(small_payload),
        .sequence = 1u,
        .pts_us = 123456LL,
    };
    assert(tdc_export_write_packet(sv[1], &h1, small_payload) == TDC_OK);

    TdcWireHeader rx_hdr;
    const uint8_t *rx_buf = NULL;
    assert(tdc_export_read_packet(&reader, 1000, NULL, &rx_hdr, &rx_buf) == TDC_OK);
    assert(rx_hdr.sequence == 1u && rx_hdr.size == sizeof(small_payload) && rx_hdr.pts_us == 123456LL);
    assert(memcmp(rx_buf, small_payload, sizeof(small_payload)) == 0);

    /* Packet 2: heartbeat (0 payload, seq=2) */
    TdcWireHeader h2 = {
        .magic = TDC_EXPORT_MAGIC,
        .version = TDC_EXPORT_VERSION,
        .type = TDC_WIRE_MSG_HEARTBEAT,
        .stream = TDC_WIRE_STREAM_VIDEO,
        .codec = TDC_WIRE_CODEC_NONE,
        .size = 0u,
        .sequence = 2u,
        .pts_us = 200000LL,
    };
    assert(tdc_export_write_packet(sv[1], &h2, NULL) == TDC_OK);
    assert(tdc_export_read_packet(&reader, 1000, NULL, &rx_hdr, &rx_buf) == TDC_OK);
    assert(rx_hdr.type == TDC_WIRE_MSG_HEARTBEAT && rx_hdr.sequence == 2u && rx_buf == NULL);

    /* Packet 3: out-of-order sequence (seq=4 skipping 3) MUST be rejected! */
    TdcWireHeader h3 = h2;
    h3.sequence = 4u;
    assert(tdc_export_write_packet(sv[1], &h3, NULL) == TDC_OK);
    assert(tdc_export_read_packet(&reader, 1000, NULL, &rx_hdr, &rx_buf) == TDC_ERR_EXPORT_PROTOCOL);

    tdc_export_reader_destroy(&reader);
    close(sv[0]);
    close(sv[1]);
}

static void test_scrcpy_argv_builder(void)
{
    TdcLaunchPlan plan;
    memset(&plan, 0, sizeof(plan));
    strcpy(plan.transport.serial, "R5CX123456");
    tdc_capture_profile_defaults(TDC_SOURCE_CAMERA, &plan.profile.requested);
    plan.profile.requested.size.width = 1920u;
    plan.profile.requested.size.height = 1080u;
    plan.profile.requested.fps = 60u;
    plan.profile.requested.codec = TDC_VIDEO_CODEC_H265;
    plan.profile.requested.bitrate_bps = 12000000u;
    plan.profile.requested.audio_source = TDC_AUDIO_PHONE_MIC;
    plan.profile.requested.source.camera.camera.kind = TDC_CAMERA_PHYSICAL;
    strcpy(plan.profile.requested.source.camera.camera.camera_id, "0");
    strcpy(plan.profile.requested.source.camera.camera.physical_id, "2");

    TdcScrcpyArgv args;
    assert(tdc_scrcpy_build_argv("/usr/bin/scrcpy-tdc", &plan, 7, &args) == TDC_OK);
    assert(args.argc >= 10u);
    assert(args.argv[args.argc] == NULL);
    assert(strcmp(args.argv[0], "/usr/bin/scrcpy-tdc") == 0);

    bool found_fd = false, found_phys = false, found_mic = false, found_codec = false;
    for (size_t i = 0u; i < args.argc; ++i) {
        if (strcmp(args.argv[i], "--export-fd=7") == 0) found_fd = true;
        if (strcmp(args.argv[i], "--camera-id=tdc-physical:0:2") == 0) found_phys = true;
        if (strcmp(args.argv[i], "--audio-source=mic") == 0) found_mic = true;
        if (strcmp(args.argv[i], "--video-codec=h265") == 0) found_codec = true;
    }
    assert(found_fd && found_phys && found_mic && found_codec);

    /* Auto camera resolution MUST bound capture to <= 1920 on sensor AR so
     * high-MP cameras (>3840) never trip Export Protocol v4 shape bounds. */
    TdcLaunchPlan auto_plan;
    memset(&auto_plan, 0, sizeof(auto_plan));
    strcpy(auto_plan.transport.serial, "192.168.0.132:42447");
    tdc_capture_profile_defaults(TDC_SOURCE_CAMERA, &auto_plan.profile.requested);
    TdcScrcpyArgv auto_args;
    assert(tdc_scrcpy_build_argv("/usr/bin/scrcpy-tdc", &auto_plan, 7, &auto_args) == TDC_OK);
    bool found_max = false, found_ar = false, found_zoom = false;
    for (size_t i = 0u; i < auto_args.argc; ++i) {
        if (strcmp(auto_args.argv[i], "--max-size=1920") == 0) found_max = true;
        if (strcmp(auto_args.argv[i], "--camera-ar=sensor") == 0) found_ar = true;
        if (strncmp(auto_args.argv[i], "--camera-zoom=", 14u) == 0) found_zoom = true;
    }
    assert(found_max && found_ar && !found_zoom);
}

static void test_scrcpy_capability_parser(void)
{
    const char *sample =
        "[server] INFO: List of cameras: [TDC camera API 1]\n"
        "    --camera-id=0    (back, 4000x3000, fps={15, 30, 60}, zoom-range=[0.6, 10.0], focal-mm=5.4, sensor-width-mm=8.16)\n"
        "        - 1920x1080\n"
        "        - 1280x720\n"
        "    --camera-id=tdc-physical:0:2    (back, 4000x3000, fps={30}, zoom-range=[1, 1], focal-mm=2.2, sensor-width-mm=4.8)\n"
        "        - 1920x1080\n"
        "    --camera-id=1    (front, 3264x2448, fps={30})\n"
        "[server] INFO: List of displays:\n"
        "    --display-id=0    (1080x2340)\n"
        "[server] INFO: List of video encoders:\n"
        "    --video-codec=h264 --video-encoder=c2.qti.avc.encoder (hw)\n"
        "    --video-codec=h265 --video-encoder=c2.qti.hevc.encoder (hw)\n";

    TdcProbeToken tok = { .transport_key = 1u, .transport_incarnation = 1u, .probe_rev = 1u };
    TdcCapabilities caps;
    assert(tdc_scrcpy_parse_capabilities(sample, strlen(sample), tok, &caps) == TDC_OK);
    assert(caps.physical_camera_extension);
    assert(caps.camera_supported && caps.camera_count == 3u);
    assert(caps.cameras[0].camera.kind == TDC_CAMERA_LOGICAL);
    /* 4000x3000 exceeds TDC_FRAME_MAX_DIM (3840) and must be filtered out;
     * 1920x1080 and 1280x720 must inherit max_fps=60 from the camera header. */
    assert(caps.cameras[0].size_count == 2u);
    assert(caps.cameras[0].sizes[0].size.width == 1920u && caps.cameras[0].sizes[0].max_fps == 60u);
    assert(caps.cameras[2].size_count == 1u && caps.cameras[2].sizes[0].size.width == 3264u);
    assert(caps.cameras[1].camera.kind == TDC_CAMERA_PHYSICAL);
    assert(strcmp(caps.cameras[1].camera.camera_id, "0") == 0);
    assert(strcmp(caps.cameras[1].camera.physical_id, "2") == 0);
    assert(caps.cameras[1].physical_binding_supported);
    assert(caps.cameras[1].has_focal_length && caps.cameras[1].focal_length_mm > 2.1);
    assert(caps.screen_supported && caps.display_count == 1u);
    assert(caps.displays[0].native_size.width == 1080u && caps.displays[0].native_size.height == 2340u);
    assert(caps.encoder_count == 2u && caps.encoders[0].hardware_known && caps.encoders[0].hardware);
}

int main(void)
{
    test_cpu_renderer_with_composition();
    test_export_stream_af_unix();
    test_scrcpy_argv_builder();
    test_scrcpy_capability_parser();
    puts("test_render_and_stream: PASS");
    return 0;
}
