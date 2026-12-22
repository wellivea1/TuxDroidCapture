#include "scrcpy_argv.h"
#include "tdc/protocol.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static bool push_arg(TdcScrcpyArgv *out, const char *arg)
{
    if (arg == NULL || out->argc + 1u >= TDC_SCRCPY_MAX_ARGS) {
        return false;
    }
    size_t len = strlen(arg) + 1u;
    if (out->pool_used + len > TDC_SCRCPY_POOL_BYTES) {
        return false;
    }
    char *dst = out->pool + out->pool_used;
    memcpy(dst, arg, len);
    out->pool_used += len;
    out->argv[out->argc++] = dst;
    out->argv[out->argc] = NULL;
    return true;
}

static bool push_kv_u32(TdcScrcpyArgv *out, const char *prefix, uint32_t value)
{
    char buf[128];
    int n = snprintf(buf, sizeof(buf), "%s%u", prefix, value);
    if (n <= 0 || (size_t)n >= sizeof(buf)) {
        return false;
    }
    return push_arg(out, buf);
}

TdcError tdc_scrcpy_build_argv(const char *scrcpy_exe,
                               const TdcLaunchPlan *plan,
                               int export_fd,
                               TdcScrcpyArgv *out_argv)
{
    if (plan == NULL || out_argv == NULL || export_fd < 0
        || plan->transport.serial[0] == '\0') {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    memset(out_argv, 0, sizeof(*out_argv));

    const char *exe = (scrcpy_exe != NULL && scrcpy_exe[0] != '\0')
                          ? scrcpy_exe
                          : "scrcpy-tdc";

    if (!push_arg(out_argv, exe)
        || !push_arg(out_argv, "-s")
        || !push_arg(out_argv, plan->transport.serial)
        || !push_arg(out_argv, "--no-window")
        || !push_arg(out_argv, "--no-control")
        || !push_kv_u32(out_argv, "--export-fd=", (uint32_t)export_fd)) {
        return TDC_ERR_CAPACITY;
    }

    const TdcCaptureProfile *prof = &plan->profile.requested;

    if (prof->kind == TDC_SOURCE_CAMERA) {
        if (!push_arg(out_argv, "--video-source=camera")) {
            return TDC_ERR_CAPACITY;
        }
        const TdcCameraRef *cam = &prof->source.camera.camera;
        if (cam->kind == TDC_CAMERA_PHYSICAL) {
            char selector[TDC_SERIAL_MAX];
            TdcError serr = tdc_device_profile_physical_selector(cam, selector);
            if (serr != TDC_OK) {
                return serr;
            }
            char arg[TDC_SERIAL_MAX + 48u];
            int n = snprintf(arg, sizeof(arg), "--camera-id=tdc-physical:%s", selector);
            if (n <= 0 || (size_t)n >= sizeof(arg) || !push_arg(out_argv, arg)) {
                return TDC_ERR_CAPACITY;
            }
        } else if (cam->kind == TDC_CAMERA_LOGICAL && cam->camera_id[0] != '\0') {
            char arg[TDC_CAMERA_ID_MAX + 32u];
            int n = snprintf(arg, sizeof(arg), "--camera-id=%s", cam->camera_id);
            if (n <= 0 || (size_t)n >= sizeof(arg) || !push_arg(out_argv, arg)) {
                return TDC_ERR_CAPACITY;
            }
        }

        if (prof->size.width > 0u && prof->size.height > 0u) {
            char arg[64];
            int n = snprintf(arg, sizeof(arg), "--camera-size=%ux%u",
                             prof->size.width, prof->size.height);
            if (n <= 0 || (size_t)n >= sizeof(arg) || !push_arg(out_argv, arg)) {
                return TDC_ERR_CAPACITY;
            }
        } else {
            /* Bound Auto camera capture to <= 1920 on sensor aspect ratio so
             * high-MP phone cameras (e.g. 4080x3072) never exceed Export
             * Protocol v4's TDC_FRAME_MAX_DIM (3840) limit or pick 1:1 crops. */
            if (!push_kv_u32(out_argv, "--max-size=", 1920u)
                || !push_arg(out_argv, "--camera-ar=sensor")) {
                return TDC_ERR_CAPACITY;
            }
        }
        if (prof->fps > 0u && !push_kv_u32(out_argv, "--camera-fps=", prof->fps)) {
            return TDC_ERR_CAPACITY;
        }
        if (prof->source.camera.hardware_zoom > 0.0
            && fabs(prof->source.camera.hardware_zoom - 1.0) >= 1e-3) {
            char arg[64];
            int n = snprintf(arg, sizeof(arg), "--camera-zoom=%.3f",
                             prof->source.camera.hardware_zoom);
            if (n <= 0 || (size_t)n >= sizeof(arg) || !push_arg(out_argv, arg)) {
                return TDC_ERR_CAPACITY;
            }
        }
    } else {
        if (!push_arg(out_argv, "--video-source=display")) {
            return TDC_ERR_CAPACITY;
        }
        if (!push_kv_u32(out_argv, "--display-id=", prof->source.screen.display_id)) {
            return TDC_ERR_CAPACITY;
        }
        if (prof->size.width > 0u || prof->size.height > 0u) {
            uint32_t max_dim = (prof->size.width > prof->size.height)
                                   ? prof->size.width
                                   : prof->size.height;
            if (max_dim > TDC_FRAME_MAX_DIM) {
                max_dim = TDC_FRAME_MAX_DIM;
            }
            if (!push_kv_u32(out_argv, "--max-size=", max_dim)) {
                return TDC_ERR_CAPACITY;
            }
        } else {
            if (!push_kv_u32(out_argv, "--max-size=", 1920u)) {
                return TDC_ERR_CAPACITY;
            }
        }
        if (prof->fps > 0u && !push_kv_u32(out_argv, "--max-fps=", prof->fps)) {
            return TDC_ERR_CAPACITY;
        }
    }

    switch (prof->codec) {
    case TDC_VIDEO_CODEC_H264:
        if (!push_arg(out_argv, "--video-codec=h264")) return TDC_ERR_CAPACITY;
        break;
    case TDC_VIDEO_CODEC_H265:
        if (!push_arg(out_argv, "--video-codec=h265")) return TDC_ERR_CAPACITY;
        break;
    case TDC_VIDEO_CODEC_AV1:
        if (!push_arg(out_argv, "--video-codec=av1")) return TDC_ERR_CAPACITY;
        break;
    case TDC_VIDEO_CODEC_AUTO:
    default:
        break;
    }

    if (prof->bitrate_bps > 0u && !push_kv_u32(out_argv, "--video-bit-rate=", prof->bitrate_bps)) {
        return TDC_ERR_CAPACITY;
    }

    if (prof->encoder[0] != '\0') {
        char arg[TDC_ENCODER_NAME_MAX + 32u];
        int n = snprintf(arg, sizeof(arg), "--video-encoder=%s", prof->encoder);
        if (n <= 0 || (size_t)n >= sizeof(arg) || !push_arg(out_argv, arg)) {
            return TDC_ERR_CAPACITY;
        }
    }

    switch (prof->orientation) {
    case TDC_ORIENTATION_0:
        if (!push_arg(out_argv, "--capture-orientation=0")) return TDC_ERR_CAPACITY;
        break;
    case TDC_ORIENTATION_90:
        if (!push_arg(out_argv, "--capture-orientation=90")) return TDC_ERR_CAPACITY;
        break;
    case TDC_ORIENTATION_180:
        if (!push_arg(out_argv, "--capture-orientation=180")) return TDC_ERR_CAPACITY;
        break;
    case TDC_ORIENTATION_270:
        if (!push_arg(out_argv, "--capture-orientation=270")) return TDC_ERR_CAPACITY;
        break;
    case TDC_ORIENTATION_AUTO:
    default:
        break;
    }

    if (prof->audio_source == TDC_AUDIO_PHONE_MIC) {
        if (!push_arg(out_argv, "--audio-source=mic")
            || !push_arg(out_argv, "--audio-codec=raw")) {
            return TDC_ERR_CAPACITY;
        }
    } else {
        if (!push_arg(out_argv, "--no-audio")) {
            return TDC_ERR_CAPACITY;
        }
    }

    return TDC_OK;
}
