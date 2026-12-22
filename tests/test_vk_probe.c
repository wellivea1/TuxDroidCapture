#include "vk_renderer.h"

#include <assert.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void dummy_hw_release(void *ud)
{
    int *called = (int *)ud;
    if (called != NULL) {
        (*called)++;
    }
}

static void verify_gpu_4scalers_and_transforms(TdcVkRenderer *vk)
{
    /* Synthetic 128x64 NV12 frame: left half bright (Y=220), right half dark (Y=40). */
    const uint32_t sw = 128u, sh = 64u;
    size_t src_bytes = (size_t)sw * sh * 3u / 2u;
    uint8_t *src_nv12 = (uint8_t *)malloc(src_bytes);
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
        .size = src_bytes,
    };

    const uint32_t ow = 128u, oh = 64u;
    uint8_t bgra[128u * 64u * 4u];
    uint8_t nv12[128u * 64u * 3u / 2u];

    /* 1. Exercise ALL 4 live GPU scalers + GPU NV12 BT.709 packing! */
    const TdcScaler scalers[4] = {
        TDC_SCALER_EWA_LANCZOS_SHARP,
        TDC_SCALER_LANCZOS_3,
        TDC_SCALER_BILINEAR,
        TDC_SCALER_NEAREST,
    };
    for (int i = 0; i < 4; ++i) {
        TdcComposition comp;
        tdc_composition_defaults(&comp);
        comp.output_scaler = scalers[i];

        assert(tdc_vk_renderer_compose(vk, &src, &comp, TDC_COMPOSITION_OUTPUT,
                                       ow, oh, bgra, sizeof(bgra), nv12, sizeof(nv12)));

        /* Left side bright, right side dark in BOTH BGRA and GPU-packed NV12! */
        uint8_t bgra_left_g  = bgra[(32u * ow + 20u) * 4u + 1u];
        uint8_t bgra_right_g = bgra[(32u * ow + 108u) * 4u + 1u];
        uint8_t nv12_left_y  = nv12[32u * ow + 20u];
        uint8_t nv12_right_y = nv12[32u * ow + 108u];
        assert(bgra_left_g > 200u && bgra_right_g < 50u);
        assert(nv12_left_y > 195u && nv12_right_y < 55u);
    }

    /* 2. Horizontal mirror swaps bright/dark sides on GPU! */
    TdcComposition mcomp;
    tdc_composition_defaults(&mcomp);
    mcomp.transform.mirror = true;
    mcomp.output_scaler = TDC_SCALER_EWA_LANCZOS_SHARP;
    assert(tdc_vk_renderer_compose(vk, &src, &mcomp, TDC_COMPOSITION_OUTPUT,
                                   ow, oh, bgra, sizeof(bgra), nv12, sizeof(nv12)));
    assert(bgra[(32u * ow + 20u) * 4u + 1u] < 50u);
    assert(bgra[(32u * ow + 108u) * 4u + 1u] > 200u);

    /* 3. 90-degree rotation + Fit pillarbox into 128x128: margins stay opaque black! */
    TdcComposition rcomp;
    tdc_composition_defaults(&rcomp);
    rcomp.transform.rotation = TDC_ROTATION_90;
    rcomp.transform.framing = TDC_FRAMING_FIT;
    rcomp.output_scaler = TDC_SCALER_LANCZOS_3;
    uint8_t sq_bgra[128u * 128u * 4u];
    assert(tdc_vk_renderer_compose(vk, &src, &rcomp, TDC_COMPOSITION_OUTPUT,
                                   128u, 128u, sq_bgra, sizeof(sq_bgra), NULL, 0u));
    /* Left pillarbox margin (x=4, y=64) must be opaque black (0,0,0,255). */
    assert(sq_bgra[(64u * 128u + 4u) * 4u + 1u] == 0u);
    assert(sq_bgra[(64u * 128u + 4u) * 4u + 3u] == 255u);
    /* Top vs bottom inside rotated center column must differ strongly. */
    uint8_t top_g = sq_bgra[(20u * 128u + 64u) * 4u + 1u];
    uint8_t bot_g = sq_bgra[(108u * 128u + 64u) * 4u + 1u];
    assert(abs((int)top_g - (int)bot_g) > 140);

    /* Dual-output single-submission path: EWA output NV12 + Lanczos-3 preview BGRA. */
    TdcComposition dual_comp;
    tdc_composition_defaults(&dual_comp);
    dual_comp.output_scaler = TDC_SCALER_EWA_LANCZOS_SHARP;
    dual_comp.preview_scaler = TDC_SCALER_LANCZOS_3;
    uint8_t dual_nv12[160u * 90u * 3u / 2u];
    uint8_t dual_prev[96u * 54u * 4u];
    assert(tdc_vk_renderer_compose_dual(vk, &src, &dual_comp,
                                        160u, 90u, NULL, 0u,
                                        dual_nv12, sizeof(dual_nv12),
                                        96u, 54u, dual_prev, sizeof(dual_prev)));
    assert(dual_nv12[45u * 160u + 20u] > 180u);
    assert(dual_nv12[45u * 160u + 140u] < 70u);
    assert(dual_prev[(27u * 96u + 12u) * 4u + 1u] > 180u);
    assert(dual_prev[(27u * 96u + 84u) * 4u + 1u] < 70u);

    /* Zero-copy linear BGRA DMA-BUF preview export + SYNC_FD release path. */
    if (tdc_vk_renderer_can_export_dmabuf(vk)) {
        TdcVkDmaBufPreview pout;
        memset(&pout, 0, sizeof(pout));
        pout.dmabuf_fd = -1;
        pout.acquire_sync_fd = -1;

        TdcVkComposeRequest ex;
        memset(&ex, 0, sizeof(ex));
        ex.cpu_src = &src;
        ex.comp = &dual_comp;
        ex.primary_target = TDC_COMPOSITION_OUTPUT;
        ex.out_width = 160u;
        ex.out_height = 90u;
        ex.out_nv12 = dual_nv12;
        ex.out_nv12_cap = sizeof(dual_nv12);
        ex.prev_width = 160u;
        ex.prev_height = 90u;
        ex.prev_dmabuf_out = &pout;
        ex.prev_same_as_output = true;
        assert(tdc_vk_renderer_compose_ex(vk, &ex));
        assert(pout.dmabuf_fd >= 0);
        assert(pout.width == 160u && pout.height == 90u);
        assert(pout.stride >= 160u * 4u);
        assert(pout.release_ctx != NULL);
        tdc_vk_dmabuf_preview_release(pout.release_ctx);

        /* Async preview-only path (no CPU readback -> SYNC_FD export!). */
        memset(&pout, 0, sizeof(pout));
        pout.dmabuf_fd = -1;
        pout.acquire_sync_fd = -1;
        ex.out_nv12 = NULL;
        ex.out_nv12_cap = 0u;
        assert(tdc_vk_renderer_compose_ex(vk, &ex));
        assert(pout.dmabuf_fd >= 0);
        assert(pout.release_ctx != NULL);
        tdc_vk_dmabuf_preview_release(pout.release_ctx);
        puts("Vulkan GPU zero-copy DMA-BUF preview export + SYNC_FD: OK");
    }

    /* Regression guard: no-op compose_ex with hw_release_fn MUST release hw_release_ud. */
    {
        int released = 0;
        TdcComposition noop_comp;
        tdc_composition_defaults(&noop_comp);
        TdcVkComposeRequest noop_req;
        memset(&noop_req, 0, sizeof(noop_req));
        noop_req.cpu_src = &src;
        noop_req.comp = &noop_comp;
        noop_req.primary_target = TDC_COMPOSITION_OUTPUT;
        noop_req.hw_release_fn = dummy_hw_release;
        noop_req.hw_release_ud = &released;
        assert(tdc_vk_renderer_compose_ex(vk, &noop_req));
        assert(released == 1);
    }

    free(src_nv12);
    puts("Vulkan GPU 4-scaler + dual-output + rotate/mirror/Fit + NV12 pack: OK");
}

/* Asking for a preview must not change the camera picture, whether the preview
 * is a copy of it or composed separately, and native size must not filter. */
static void verify_camera_before_preview(TdcVkRenderer *vk)
{
    if (!tdc_vk_renderer_can_export_dmabuf(vk))
        return;
    static uint8_t pixels[96 * 60 * 3 / 2];
    static uint8_t alone[sizeof(pixels)], shown[sizeof(pixels)], plain[sizeof(pixels)];
    for (size_t i = 0; i < sizeof(pixels); ++i)
        pixels[i] = (uint8_t)((i * 29u) ^ (i >> 3));
    TdcCpuSourceFrame src = {
        .width = 96, .height = 60, .format = TDC_DIAG_VIDEO_NV12,
        .data = pixels, .size = sizeof(pixels),
    };
    TdcComposition comp;
    tdc_composition_defaults(&comp);
    const TdcSize sizes[] = {{96, 60}, {64, 40}};
    for (unsigned i = 0; i < 2; ++i) {
        size_t bytes = (size_t)sizes[i].width * sizes[i].height * 3 / 2;
        TdcVkComposeRequest req = {
            .cpu_src = &src, .comp = &comp, .primary_target = TDC_COMPOSITION_OUTPUT,
            .out_width = sizes[i].width, .out_height = sizes[i].height,
            .out_nv12 = alone, .out_nv12_cap = sizeof(alone),
        };
        comp.output_scaler = TDC_SCALER_NEAREST;
        req.out_nv12 = plain;
        assert(tdc_vk_renderer_compose_ex(vk, &req));
        comp.output_scaler = TDC_SCALER_EWA_LANCZOS_SHARP;
        req.out_nv12 = alone;
        assert(tdc_vk_renderer_compose_ex(vk, &req));
        assert((memcmp(alone, plain, bytes) == 0) == (i == 0));

        /* More rounds than there are in-flight and export slots. */
        for (unsigned round = 0; round < 16; ++round) {
            bool copy = round % 2 == 0;
            int released = 0;
            TdcVkDmaBufPreview preview = {.dmabuf_fd = -1, .acquire_sync_fd = -1};
            comp.preview_scaler = copy ? comp.output_scaler : TDC_SCALER_LANCZOS_3;
            req.out_nv12 = shown;
            req.prev_width = copy ? sizes[i].width : 48;
            req.prev_height = copy ? sizes[i].height : 30;
            req.prev_same_as_output = copy;
            req.prev_dmabuf_out = &preview;
            req.hw_release_fn = dummy_hw_release;
            req.hw_release_ud = &released;
            memset(shown, 0, sizeof(shown));
            assert(tdc_vk_renderer_compose_ex(vk, &req));
            assert(released == 1 && preview.release_ctx != NULL && preview.dmabuf_fd >= 0);
            assert(preview.width == req.prev_width && preview.height == req.prev_height);
            assert(memcmp(alone, shown, bytes) == 0);
            if (preview.acquire_sync_fd >= 0) {
                struct pollfd done = {.fd = preview.acquire_sync_fd, .events = POLLIN};
                assert(poll(&done, 1, 2000) == 1);
            }
            tdc_vk_dmabuf_preview_release(preview.release_ctx);
        }
    }
    puts("Vulkan GPU camera picture independent of the preview: OK");
}

static void verify_ewa_fixed_grids(TdcVkRenderer *vk)
{
    /* Exercise all four subpixel phases, high contrast and image edges.
     * A tiny crop forces the general kernel with <0.0001 px displacement. */
    uint8_t pixels[96 * 60 * 3 / 2], fast[96 * 60 * 4], reference[sizeof(fast)];
    for (size_t i = 0; i < sizeof(pixels); ++i)
        pixels[i] = (uint8_t)((i * 29u) ^ (i >> 3));
    TdcCpuSourceFrame src = {
        .width = 96, .height = 60, .format = TDC_DIAG_VIDEO_NV12,
        .data = pixels, .size = sizeof(pixels),
    };
    TdcComposition comp;
    tdc_composition_defaults(&comp);
    comp.output_scaler = TDC_SCALER_EWA_LANCZOS_SHARP;
    const TdcSize sizes[] = {{64, 40}, {48, 30}};
    for (unsigned i = 0; i < 2; ++i) {
        TdcVkComposeRequest req = {
            .cpu_src = &src, .comp = &comp, .primary_target = TDC_COMPOSITION_OUTPUT,
            .out_width = sizes[i].width, .out_height = sizes[i].height,
            .out_bgra = fast, .out_bgra_cap = sizeof(fast),
        };
        comp.digital_zoom = 1.0;
        assert(tdc_vk_renderer_compose_ex(vk, &req));
        req.secondary_output = true;
        req.out_bgra = reference;
        comp.digital_zoom = 1.000001;
        assert(tdc_vk_renderer_compose_ex(vk, &req));
        for (size_t j = 0; j < sizes[i].width * sizes[i].height * 4; ++j)
            assert(abs((int)fast[j] - reference[j]) <= 1);
    }
}

int main(int argc, char **argv)
{
    /* 1. Verify EWA Lanczos Sharp Jinc LUT properties (matches mpv/WinDroidCapture). */
    float lut[TDC_EWA_LUT_ENTRIES];
    tdc_ewa_lanczos_sharp_lut(lut);
    assert(fabsf(lut[0] - 1.0f) < 1e-5f);
    assert(fabsf(lut[TDC_EWA_LUT_ENTRIES - 1u]) < 1e-5f);
    bool has_neg = false;
    for (uint32_t i = 0u; i < TDC_EWA_LUT_ENTRIES; ++i) {
        assert(isfinite(lut[i]));
        if (lut[i] < -0.05f) has_neg = true;
    }
    assert(has_neg);

    /* 2. Probe real Vulkan GPU, build all 5 pipelines, and run full 4-scaler composition! */
    const char *shader_dir = (argc > 1) ? argv[1] : NULL;
    TdcVkCapabilities caps;
    TdcVkRenderer *vk = tdc_vk_renderer_create(shader_dir, &caps);
    if (vk == NULL) {
        puts("SKIP: No Vulkan device available");
        return 77;
    }

    printf("Vulkan GPU: %s (hw=%d, dmabuf=%d, drm_mod=%d, fence_fd=%d, timeline=%d, shaders=%d)\n",
           caps.device_name,
           caps.is_hardware_gpu ? 1 : 0,
           caps.ext_dmabuf ? 1 : 0,
           caps.ext_drm_format_modifier ? 1 : 0,
           caps.ext_external_fence_fd ? 1 : 0,
           caps.ext_timeline_semaphore ? 1 : 0,
           tdc_vk_renderer_shaders_ready(vk) ? 1 : 0);

    assert(caps.available);
    if (shader_dir != NULL) {
        assert(tdc_vk_renderer_shaders_ready(vk));
        verify_gpu_4scalers_and_transforms(vk);
        verify_camera_before_preview(vk);
        verify_ewa_fixed_grids(vk);
    }

    tdc_vk_renderer_destroy(vk);
    puts("test_vk_probe: PASS");
    return 0;
}
