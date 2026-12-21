#include "tdc/profiles.h"

#include <math.h>
#include <string.h>

/* Structural limits apply before device-specific capability checks. */
#define PROFILE_MAX_DIMENSION 16384u
#define PROFILE_MAX_FPS 240u
#define PROFILE_MAX_BITRATE UINT32_C(1000000000)

static TdcError profile_issue(TdcProfileIssue *issue,
                              TdcError error,
                              TdcSetting setting)
{
    if (issue != NULL) {
        memset(issue, 0, sizeof(*issue));
        issue->error = error;
        issue->setting = setting;
    }
    return error;
}

static TdcError profile_text(const char *text, size_t capacity)
{
    size_t i = 0u;

    if (text == NULL || capacity == 0u) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    while (i < capacity) {
        unsigned char first = (unsigned char)text[i++];
        unsigned char lower = 0x80u;
        unsigned char upper = 0xbfu;
        size_t remaining;

        if (first == 0u) {
            return TDC_OK;
        }
        if (first < 0x80u) {
            continue;
        }

        if (first >= 0xc2u && first <= 0xdfu) {
            remaining = 1u;
        } else if (first >= 0xe0u && first <= 0xefu) {
            remaining = 2u;
            if (first == 0xe0u) {
                lower = 0xa0u;
            } else if (first == 0xedu) {
                upper = 0x9fu;
            }
        } else if (first >= 0xf0u && first <= 0xf4u) {
            remaining = 3u;
            if (first == 0xf0u) {
                lower = 0x90u;
            } else if (first == 0xf4u) {
                upper = 0x8fu;
            }
        } else {
            return TDC_ERR_INVALID_UTF8;
        }

        while (remaining != 0u) {
            unsigned char next;

            if (i >= capacity) {
                return TDC_ERR_TRUNCATED;
            }

            next = (unsigned char)text[i++];
            if (next < lower || next > upper) {
                return TDC_ERR_INVALID_UTF8;
            }

            lower = 0x80u;
            upper = 0xbfu;
            --remaining;
        }
    }

    return TDC_ERR_TRUNCATED;
}

static bool probe_assigned(TdcProbeToken token)
{
    return token.transport_key != TDC_TRANSPORT_KEY_NONE
        && token.transport_incarnation != TDC_GENERATION_NONE
        && token.probe_rev != TDC_REVISION_NONE;
}

static bool session_assigned(TdcSessionToken token)
{
    return token.session_gen != TDC_GENERATION_NONE
        && token.launch_plan_rev != TDC_REVISION_NONE;
}

static bool same_size(TdcSize a, TdcSize b)
{
    return a.width == b.width && a.height == b.height;
}

static bool valid_size(TdcSize size)
{
    return (size.width == 0u) == (size.height == 0u)
        && size.width <= PROFILE_MAX_DIMENSION
        && size.height <= PROFILE_MAX_DIMENSION;
}

static TdcSetting resolve_preset(TdcCaptureProfile *profile)
{
    TdcSize expected = {0u, 0u};
    uint32_t fps = 0u;

    switch (profile->preset) {
    case TDC_PROFILE_AUTO:
    case TDC_PROFILE_CUSTOM:
        return TDC_SETTING_NONE;

    case TDC_PROFILE_720P30:
        expected.width = 1280u;
        expected.height = 720u;
        fps = 30u;
        break;

    case TDC_PROFILE_1080P30:
        expected.width = 1920u;
        expected.height = 1080u;
        fps = 30u;
        break;

    case TDC_PROFILE_1080P60:
        expected.width = 1920u;
        expected.height = 1080u;
        fps = 60u;
        break;

    case TDC_PROFILE_4K30:
        expected.width = 3840u;
        expected.height = 2160u;
        fps = 30u;
        break;

    default:
        return TDC_SETTING_PROFILE;
    }

    if ((profile->size.width != 0u || profile->size.height != 0u)
        && !same_size(profile->size, expected)) {
        return TDC_SETTING_SIZE;
    }

    if (profile->fps != 0u && profile->fps != fps) {
        return TDC_SETTING_FPS;
    }

    profile->size = expected;
    profile->fps = fps;
    return TDC_SETTING_NONE;
}

static TdcError check_camera_request(const TdcCameraProfile *camera,
                                     TdcProfileIssue *issue)
{
    const TdcCameraRef *ref = &camera->camera;
    TdcError error;

    error = profile_text(ref->camera_id, TDC_CAMERA_ID_MAX);
    if (error != TDC_OK) {
        return profile_issue(issue, error, TDC_SETTING_CAMERA);
    }

    error = profile_text(ref->physical_id, TDC_CAMERA_ID_MAX);
    if (error != TDC_OK) {
        return profile_issue(issue, error, TDC_SETTING_CAMERA);
    }

    switch (ref->kind) {
    case TDC_CAMERA_AUTO:
        if (ref->camera_id[0] != '\0' || ref->physical_id[0] != '\0') {
            return profile_issue(issue, TDC_ERR_INVALID_PROFILE,
                                 TDC_SETTING_CAMERA);
        }
        break;

    case TDC_CAMERA_LOGICAL:
        if (ref->camera_id[0] == '\0' || ref->physical_id[0] != '\0') {
            return profile_issue(issue, TDC_ERR_INVALID_PROFILE,
                                 TDC_SETTING_CAMERA);
        }
        break;

    case TDC_CAMERA_PHYSICAL:
    {
        char selector[TDC_SERIAL_MAX] = {0};

        error = tdc_device_profile_physical_selector(ref, selector);
        if (error != TDC_OK) {
            return profile_issue(issue, error, TDC_SETTING_CAMERA);
        }
        break;
    }

    default:
        return profile_issue(issue, TDC_ERR_INVALID_PROFILE,
                             TDC_SETTING_CAMERA);
    }

    if (!isfinite(camera->hardware_zoom) || camera->hardware_zoom <= 0.0) {
        return profile_issue(issue, TDC_ERR_OUT_OF_RANGE,
                             TDC_SETTING_HARDWARE_ZOOM);
    }

    return TDC_OK;
}

static TdcError check_camera_mode(const TdcCameraInfo *info,
                                  const TdcCaptureProfile *profile,
                                  TdcProfileIssue *issue)
{
    double zoom = profile->source.camera.hardware_zoom;
    bool size_matched = false;
    bool fps_matched = false;
    size_t i;

    if (info->size_count > TDC_MAX_SIZES) {
        return profile_issue(issue, TDC_ERR_CAPACITY, TDC_SETTING_SIZE);
    }

    if (info->has_zoom_range) {
        if (!isfinite(info->min_zoom) || !isfinite(info->max_zoom)
            || info->min_zoom <= 0.0
            || info->max_zoom < info->min_zoom) {
            return profile_issue(issue, TDC_ERR_MALFORMED,
                                 TDC_SETTING_HARDWARE_ZOOM);
        }

        if (zoom < info->min_zoom || zoom > info->max_zoom) {
            return profile_issue(issue, TDC_ERR_OUT_OF_RANGE,
                                 TDC_SETTING_HARDWARE_ZOOM);
        }
    } else if (zoom != 1.0) {
        return profile_issue(issue, TDC_ERR_UNSUPPORTED,
                             TDC_SETTING_HARDWARE_ZOOM);
    }

    if (info->size_count == 0u) {
        if (profile->size.width != 0u) {
            return profile_issue(issue, TDC_ERR_UNSUPPORTED,
                                 TDC_SETTING_SIZE);
        }
        return TDC_OK;
    }

    for (i = 0u; i < info->size_count; ++i) {
        const TdcCaptureSize *mode = &info->sizes[i];

        if (mode->size.width == 0u || mode->size.height == 0u
            || (mode->max_fps_known && mode->max_fps == 0u)) {
            return profile_issue(issue, TDC_ERR_MALFORMED,
                                 TDC_SETTING_SIZE);
        }

        if (profile->size.width != 0u
            && !same_size(profile->size, mode->size)) {
            continue;
        }

        size_matched = true;

        if (profile->fps == 0u || !mode->max_fps_known
            || profile->fps <= mode->max_fps) {
            fps_matched = true;
        }
    }

    if (!size_matched) {
        return profile_issue(issue, TDC_ERR_UNSUPPORTED,
                             TDC_SETTING_SIZE);
    }

    if (!fps_matched) {
        return profile_issue(issue, TDC_ERR_OUT_OF_RANGE,
                             TDC_SETTING_FPS);
    }

    return TDC_OK;
}

static TdcError validate_camera_capabilities(
    const TdcCapabilities *capabilities,
    const TdcCaptureProfile *profile,
    TdcProfileIssue *issue)
{
    const TdcCameraRef *ref = &profile->source.camera.camera;
    size_t index = 0u;
    TdcError error;

    if (!capabilities->camera_supported) {
        return profile_issue(
            issue,
            ref->kind == TDC_CAMERA_PHYSICAL
                ? TDC_ERR_PHYSICAL_CAMERA_UNAVAILABLE
                : TDC_ERR_UNSUPPORTED,
            TDC_SETTING_CAMERA);
    }

    error = tdc_device_profile_find_camera(capabilities, ref, &index);
    if (error != TDC_OK) {
        return profile_issue(issue, error, TDC_SETTING_CAMERA);
    }

    if (ref->kind != TDC_CAMERA_AUTO) {
        return check_camera_mode(&capabilities->cameras[index],
                                 profile, issue);
    }

    /* An automatic request may use any compatible logical camera. */
    {
        TdcProfileIssue first_issue = {TDC_OK, TDC_SETTING_NONE};
        size_t i;

        for (i = 0u; i < capabilities->camera_count; ++i) {
            const TdcCameraInfo *info = &capabilities->cameras[i];
            TdcProfileIssue candidate = {TDC_OK, TDC_SETTING_NONE};

            if (info->camera.kind == TDC_CAMERA_PHYSICAL) {
                continue;
            }

            error = check_camera_mode(info, profile, &candidate);
            if (error == TDC_OK) {
                return TDC_OK;
            }

            if (error == TDC_ERR_CAPACITY || error == TDC_ERR_MALFORMED) {
                return profile_issue(issue, error, candidate.setting);
            }

            if (first_issue.error == TDC_OK) {
                first_issue = candidate;
            }
        }

        if (first_issue.error != TDC_OK) {
            return profile_issue(issue, first_issue.error,
                                 first_issue.setting);
        }
    }

    return profile_issue(issue, TDC_ERR_NOT_FOUND, TDC_SETTING_CAMERA);
}

static TdcError validate_display_capabilities(
    const TdcCapabilities *capabilities,
    const TdcCaptureProfile *profile,
    TdcProfileIssue *issue)
{
    const TdcDisplayInfo *display;
    size_t index = 0u;
    TdcError error;

    if (!capabilities->screen_supported) {
        return profile_issue(issue, TDC_ERR_UNSUPPORTED,
                             TDC_SETTING_VIDEO_SOURCE);
    }

    error = tdc_device_profile_find_display(
        capabilities, profile->source.screen.display_id, &index);
    if (error != TDC_OK) {
        return profile_issue(issue, error, TDC_SETTING_DISPLAY);
    }

    display = &capabilities->displays[index];

    if ((unsigned)display->orientation > (unsigned)TDC_ORIENTATION_270
        || (display->native_size.width == 0u)
           != (display->native_size.height == 0u)) {
        return profile_issue(issue, TDC_ERR_MALFORMED,
                             TDC_SETTING_DISPLAY);
    }

    if (profile->size.width != 0u && display->native_size.width != 0u) {
        bool normal = profile->size.width <= display->native_size.width
                   && profile->size.height <= display->native_size.height;
        bool rotated = profile->size.width <= display->native_size.height
                    && profile->size.height <= display->native_size.width;

        if (!normal && !rotated) {
            return profile_issue(issue, TDC_ERR_OUT_OF_RANGE,
                                 TDC_SETTING_SIZE);
        }
    }

    if (display->refresh_rate_known) {
        TdcRate rate = display->refresh_rate;

        if (rate.numerator == 0u || rate.denominator == 0u) {
            return profile_issue(issue, TDC_ERR_MALFORMED,
                                 TDC_SETTING_DISPLAY);
        }

        /* A nominal 60 FPS request accommodates a 59.94 Hz display. */
        if (profile->fps != 0u
            && (uint64_t)(profile->fps - 1u) * rate.denominator
               >= rate.numerator) {
            return profile_issue(issue, TDC_ERR_OUT_OF_RANGE,
                                 TDC_SETTING_FPS);
        }
    }

    return TDC_OK;
}

static TdcError validate_encoder_capabilities(
    const TdcCapabilities *capabilities,
    const TdcCaptureProfile *profile,
    TdcProfileIssue *issue)
{
    TdcError error;
    size_t i;
    bool compatible = false;
    bool fits = false;

    error = tdc_device_profile_validate_encoder(
        capabilities, profile->codec, profile->encoder);
    if (error != TDC_OK) {
        return profile_issue(
            issue, error,
            profile->encoder[0] == '\0'
                ? TDC_SETTING_CODEC : TDC_SETTING_ENCODER);
    }

    if (capabilities->encoder_count == 0u) {
        return TDC_OK;
    }

    for (i = 0u; i < capabilities->encoder_count; ++i) {
        const TdcEncoderInfo *encoder = &capabilities->encoders[i];

        error = profile_text(encoder->name, TDC_ENCODER_NAME_MAX);
        if (error != TDC_OK) {
            return profile_issue(issue, error, TDC_SETTING_ENCODER);
        }

        if (encoder->name[0] == '\0'
            || encoder->codec == TDC_VIDEO_CODEC_AUTO
            || (unsigned)encoder->codec > (unsigned)TDC_VIDEO_CODEC_AV1) {
            return profile_issue(issue, TDC_ERR_MALFORMED,
                                 TDC_SETTING_ENCODER);
        }

        if (profile->codec != TDC_VIDEO_CODEC_AUTO
            && profile->codec != encoder->codec) {
            continue;
        }

        if (profile->encoder[0] != '\0'
            && strcmp(profile->encoder, encoder->name) != 0) {
            continue;
        }

        compatible = true;

        if (encoder->maximum_size_known
            && (encoder->maximum_size.width == 0u
                || encoder->maximum_size.height == 0u)) {
            return profile_issue(issue, TDC_ERR_MALFORMED,
                                 TDC_SETTING_ENCODER);
        }

        if (!encoder->maximum_size_known || profile->size.width == 0u
            || (profile->size.width <= encoder->maximum_size.width
                && profile->size.height <= encoder->maximum_size.height)) {
            fits = true;
        }
    }

    if (!compatible) {
        return profile_issue(issue, TDC_ERR_UNSUPPORTED,
                             TDC_SETTING_ENCODER);
    }

    if (!fits) {
        return profile_issue(issue, TDC_ERR_UNSUPPORTED,
                             TDC_SETTING_SIZE);
    }

    return TDC_OK;
}

static TdcError check_start_options(const TdcStartOptions *options)
{
    TdcSize output_size;
    TdcError error;

    if (options == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    output_size.width = options->preferred_output.width;
    output_size.height = options->preferred_output.height;

    if (!valid_size(output_size)
        || options->preferred_output.fps > PROFILE_MAX_FPS) {
        return TDC_ERR_OUT_OF_RANGE;
    }

    if ((unsigned)options->pacing > (unsigned)TDC_PACING_MINIMUM) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    error = profile_text(options->v4l2_device, TDC_V4L2_DEVICE_MAX);
    if (error != TDC_OK) {
        return error;
    }

    if (options->v4l2_enabled && options->v4l2_device[0] == '\0') {
        return TDC_ERR_INVALID_PROFILE;
    }

    return TDC_OK;
}

static TdcError check_device_state(TdcDeviceState state)
{
    switch (state) {
    case TDC_DEV_AUTHORIZED:
        return TDC_OK;
    case TDC_DEV_UNAUTHORIZED:
        return TDC_ERR_DEVICE_UNAUTHORIZED;
    case TDC_DEV_OFFLINE:
        return TDC_ERR_DEVICE_OFFLINE;
    case TDC_DEV_NO_PERMISSIONS:
        return TDC_ERR_DEVICE_NO_PERMISSIONS;
    case TDC_DEV_UNKNOWN:
        return TDC_ERR_DEVICE_DISCONNECTED;
    case TDC_DEV_BOOTLOADER:
    case TDC_DEV_RECOVERY:
    case TDC_DEV_SIDELOAD:
        return TDC_ERR_UNSUPPORTED;
    default:
        return TDC_ERR_INVALID_ARGUMENT;
    }
}

void tdc_capture_profile_defaults(TdcVideoSource kind,
                                  TdcCaptureProfile *out_profile)
{
    if (out_profile == NULL) {
        return;
    }

    memset(out_profile, 0, sizeof(*out_profile));
    out_profile->kind = kind;
    out_profile->preset = TDC_PROFILE_AUTO;
    out_profile->orientation = TDC_ORIENTATION_AUTO;
    out_profile->codec = TDC_VIDEO_CODEC_AUTO;
    out_profile->audio_source = TDC_AUDIO_OFF;

    if (kind == TDC_SOURCE_CAMERA) {
        out_profile->source.camera.camera.kind = TDC_CAMERA_AUTO;
        out_profile->source.camera.hardware_zoom = 1.0;
    } else if (kind == TDC_SOURCE_SCREEN) {
        out_profile->source.screen.display_id = 0u;
    }
}

TdcError tdc_capture_profile_check(const TdcCaptureProfile *profile,
                                   TdcProfileIssue *out_issue)
{
    TdcCaptureProfile resolved;
    TdcSetting conflict;
    TdcError error;

    if (profile == NULL) {
        return profile_issue(out_issue, TDC_ERR_INVALID_ARGUMENT,
                             TDC_SETTING_NONE);
    }

    if (profile->kind != TDC_SOURCE_CAMERA
        && profile->kind != TDC_SOURCE_SCREEN) {
        return profile_issue(out_issue, TDC_ERR_INVALID_PROFILE,
                             TDC_SETTING_VIDEO_SOURCE);
    }

    if ((unsigned)profile->preset > (unsigned)TDC_PROFILE_CUSTOM) {
        return profile_issue(out_issue, TDC_ERR_INVALID_PROFILE,
                             TDC_SETTING_PROFILE);
    }

    if (!valid_size(profile->size)) {
        return profile_issue(out_issue, TDC_ERR_OUT_OF_RANGE,
                             TDC_SETTING_SIZE);
    }

    if (profile->fps > PROFILE_MAX_FPS) {
        return profile_issue(out_issue, TDC_ERR_OUT_OF_RANGE,
                             TDC_SETTING_FPS);
    }

    resolved = *profile;
    conflict = resolve_preset(&resolved);
    if (conflict != TDC_SETTING_NONE) {
        return profile_issue(out_issue, TDC_ERR_INVALID_PROFILE, conflict);
    }

    if ((unsigned)profile->orientation > (unsigned)TDC_ORIENTATION_270) {
        return profile_issue(out_issue, TDC_ERR_INVALID_PROFILE,
                             TDC_SETTING_ORIENTATION);
    }

    if ((unsigned)profile->codec > (unsigned)TDC_VIDEO_CODEC_AV1) {
        return profile_issue(out_issue, TDC_ERR_INVALID_PROFILE,
                             TDC_SETTING_CODEC);
    }

    if (profile->bitrate_bps > PROFILE_MAX_BITRATE) {
        return profile_issue(out_issue, TDC_ERR_OUT_OF_RANGE,
                             TDC_SETTING_BITRATE);
    }

    error = profile_text(profile->encoder, TDC_ENCODER_NAME_MAX);
    if (error != TDC_OK) {
        return profile_issue(out_issue, error, TDC_SETTING_ENCODER);
    }

    if (profile->audio_source != TDC_AUDIO_OFF
        && profile->audio_source != TDC_AUDIO_PHONE_MIC) {
        return profile_issue(out_issue, TDC_ERR_INVALID_PROFILE,
                             TDC_SETTING_AUDIO_SOURCE);
    }

    if (profile->kind == TDC_SOURCE_CAMERA) {
        error = check_camera_request(&profile->source.camera, out_issue);
        if (error != TDC_OK) {
            return error;
        }
    }

    return profile_issue(out_issue, TDC_OK, TDC_SETTING_NONE);
}

TdcError tdc_capture_profile_validate(
    const TdcDraftProfile *draft,
    const TdcCapabilities *capabilities,
    TdcProbeToken expected_probe,
    TdcRevision validated_rev,
    TdcValidatedProfile *out_validated,
    TdcProfileIssue *out_issue)
{
    TdcValidatedProfile result;
    TdcError error;

    if (out_validated == NULL) {
        return profile_issue(out_issue, TDC_ERR_INVALID_ARGUMENT,
                             TDC_SETTING_NONE);
    }

    memset(out_validated, 0, sizeof(*out_validated));
    memset(&result, 0, sizeof(result));

    if (draft == NULL || capabilities == NULL
        || draft->draft_rev == TDC_REVISION_NONE
        || validated_rev == TDC_REVISION_NONE) {
        return profile_issue(out_issue, TDC_ERR_INVALID_ARGUMENT,
                             TDC_SETTING_PROFILE);
    }

    if (!probe_assigned(expected_probe)
        || !tdc_probe_token_equal(capabilities->token, expected_probe)) {
        return profile_issue(out_issue, TDC_ERR_STALE,
                             TDC_SETTING_DEVICE);
    }

    if (capabilities->camera_count > TDC_MAX_CAMERAS
        || capabilities->display_count > TDC_MAX_DISPLAYS
        || capabilities->encoder_count > TDC_MAX_ENCODERS) {
        return profile_issue(out_issue, TDC_ERR_CAPACITY,
                             TDC_SETTING_DEVICE);
    }

    error = tdc_capture_profile_check(&draft->value, out_issue);
    if (error != TDC_OK) {
        return error;
    }

    result.draft_rev = draft->draft_rev;
    result.validated_rev = validated_rev;
    result.probe = expected_probe;
    result.requested = draft->value;
    (void)resolve_preset(&result.requested);

    if (result.requested.kind == TDC_SOURCE_CAMERA) {
        error = validate_camera_capabilities(
            capabilities, &result.requested, out_issue);
    } else {
        error = validate_display_capabilities(
            capabilities, &result.requested, out_issue);
    }

    if (error != TDC_OK) {
        return error;
    }

    if (result.requested.audio_source == TDC_AUDIO_PHONE_MIC
        && !capabilities->phone_mic_supported) {
        return profile_issue(out_issue, TDC_ERR_UNSUPPORTED,
                             TDC_SETTING_AUDIO_SOURCE);
    }

    error = validate_encoder_capabilities(
        capabilities, &result.requested, out_issue);
    if (error != TDC_OK) {
        return error;
    }

    *out_validated = result;
    return profile_issue(out_issue, TDC_OK, TDC_SETTING_NONE);
}

bool tdc_capture_profile_equal(const TdcCaptureProfile *a,
                               const TdcCaptureProfile *b)
{
    TdcCaptureProfile left;
    TdcCaptureProfile right;

    if (a == NULL || b == NULL
        || a->kind != b->kind
        || a->preset != b->preset
        || a->orientation != b->orientation
        || a->codec != b->codec
        || a->bitrate_bps != b->bitrate_bps
        || a->audio_source != b->audio_source) {
        return false;
    }

    if (profile_text(a->encoder, TDC_ENCODER_NAME_MAX) != TDC_OK
        || profile_text(b->encoder, TDC_ENCODER_NAME_MAX) != TDC_OK
        || strcmp(a->encoder, b->encoder) != 0) {
        return false;
    }

    left = *a;
    right = *b;

    if (resolve_preset(&left) != TDC_SETTING_NONE
        || resolve_preset(&right) != TDC_SETTING_NONE
        || !same_size(left.size, right.size)
        || left.fps != right.fps) {
        return false;
    }

    switch (a->kind) {
    case TDC_SOURCE_CAMERA:
        return tdc_camera_ref_equal(&a->source.camera.camera,
                                    &b->source.camera.camera)
            && a->source.camera.hardware_zoom
               == b->source.camera.hardware_zoom;

    case TDC_SOURCE_SCREEN:
        return a->source.screen.display_id == b->source.screen.display_id;

    default:
        return false;
    }
}

TdcError tdc_capture_profile_build_launch_plan(
    const TdcValidatedProfile *validated,
    const TdcDevice *device,
    const TdcStartOptions *start_options,
    TdcSessionToken token,
    TdcRevision dependencies_rev,
    TdcLaunchPlan *out_plan)
{
    TdcLaunchPlan result;
    TdcError error;

    if (out_plan == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    memset(out_plan, 0, sizeof(*out_plan));
    memset(&result, 0, sizeof(result));

    if (validated == NULL || device == NULL || start_options == NULL
        || !session_assigned(token)
        || dependencies_rev == TDC_REVISION_NONE
        || validated->draft_rev == TDC_REVISION_NONE
        || validated->validated_rev == TDC_REVISION_NONE) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    if (!probe_assigned(validated->probe)
        || validated->probe.transport_key != device->transport.transport_key
        || validated->probe.transport_incarnation
           != device->transport.transport_incarnation) {
        return TDC_ERR_STALE;
    }

    error = check_device_state(device->state);
    if (error != TDC_OK) {
        return error;
    }

    if ((unsigned)device->transport.kind > (unsigned)TDC_TRANSPORT_EMULATOR) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    error = profile_text(device->identity.value, TDC_DEVICE_ID_MAX);
    if (error != TDC_OK) {
        return error;
    }

    error = profile_text(device->transport.serial, TDC_SERIAL_MAX);
    if (error != TDC_OK) {
        return error;
    }

    error = tdc_capture_profile_check(&validated->requested, NULL);
    if (error != TDC_OK) {
        return error;
    }

    error = check_start_options(start_options);
    if (error != TDC_OK) {
        return error;
    }

    /* Every member is owned by the plan and copied synchronously. */
    result.token = token;
    result.dependencies_rev = dependencies_rev;
    result.device_id = device->identity;
    result.transport = device->transport;
    result.profile = *validated;
    (void)resolve_preset(&result.profile.requested);
    result.start_options = *start_options;

    *out_plan = result;
    return TDC_OK;
}

TdcError tdc_capture_profile_complete(
    const TdcProfileState *current,
    const TdcEffectiveProfile *completion,
    TdcProfileState *out_state)
{
    const TdcPendingProfile *pending;
    const TdcLaunchPlan *plan;
    const TdcValidatedProfile *requested;
    TdcEffectiveProfile applied;
    TdcProfileState result;
    TdcError error;

    if (current == NULL || completion == NULL || out_state == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    result = *current;
    applied = *completion;
    *out_state = result;

    pending = &result.pending;
    if (pending->phase != TDC_PENDING_APPLYING
        || !pending->has_launch_plan) {
        return TDC_ERR_STALE;
    }

    plan = &pending->launch_plan;
    requested = &plan->profile;

    if (!session_assigned(applied.token)
        || !tdc_session_token_equal(plan->token, applied.token)
        || requested->draft_rev == TDC_REVISION_NONE
        || requested->validated_rev == TDC_REVISION_NONE
        || applied.applied_draft_rev != requested->draft_rev
        || applied.applied_validated_rev != requested->validated_rev
        || pending->requested.draft_rev != requested->draft_rev
        || pending->requested.validated_rev != requested->validated_rev
        || !tdc_probe_token_equal(pending->requested.probe,
                                  requested->probe)
        || !tdc_capture_profile_equal(&pending->requested.requested,
                                      &requested->requested)) {
        return TDC_ERR_STALE;
    }

    if (!applied.valid) {
        return TDC_ERR_INVALID_STATE;
    }

    if (requested->requested.kind == TDC_SOURCE_CAMERA) {
        const TdcCameraRef *camera =
            &requested->requested.source.camera.camera;

        if (camera->kind == TDC_CAMERA_PHYSICAL) {
            error = tdc_device_profile_confirm_camera(
                camera, &applied.confirmed_camera,
                applied.physical_member_confirmed);
            if (error != TDC_OK) {
                return error;
            }
        }
    }

    if (applied.actual.kind != requested->requested.kind) {
        return TDC_ERR_INVALID_PROFILE;
    }

    error = tdc_capture_profile_check(&applied.actual, NULL);
    if (error != TDC_OK) {
        return error;
    }

    if (applied.actual.kind == TDC_SOURCE_CAMERA) {
        const TdcCameraRef *camera =
            &requested->requested.source.camera.camera;
        const TdcCameraRef *actual =
            &applied.actual.source.camera.camera;

        if (camera->kind == TDC_CAMERA_PHYSICAL) {
            if (!tdc_camera_ref_equal(camera, actual)) {
                return TDC_ERR_PHYSICAL_CAMERA_UNCONFIRMED;
            }
        } else if (camera->kind == TDC_CAMERA_LOGICAL) {
            error = tdc_device_profile_confirm_camera(
                camera, actual, applied.physical_member_confirmed);
            if (error != TDC_OK) {
                return error;
            }
        }

        if (applied.physical_member_confirmed
            && (applied.confirmed_camera.kind != TDC_CAMERA_PHYSICAL
                || !tdc_camera_ref_equal(&applied.confirmed_camera,
                                         &applied.confirmed_camera))) {
            return TDC_ERR_PHYSICAL_CAMERA_UNCONFIRMED;
        }
    } else {
        if (applied.actual.source.screen.display_id
            != requested->requested.source.screen.display_id) {
            return TDC_ERR_IDENTITY_MISMATCH;
        }

        applied.physical_member_confirmed = false;
        memset(&applied.confirmed_camera, 0,
               sizeof(applied.confirmed_camera));
    }

    if (applied.actual.audio_source != requested->requested.audio_source) {
        return TDC_ERR_INVALID_PROFILE;
    }

    /* Start preferences remain latched throughout this launch attempt. */
    applied.start_options = plan->start_options;

    result.effective = applied;
    memset(&result.pending, 0, sizeof(result.pending));
    result.pending.phase = TDC_PENDING_NONE;

    /* Draft and validation records may already belong to a newer edit. */
    *out_state = result;
    return TDC_OK;
}
