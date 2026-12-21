#include "tdc/profiles.h"

#include <stdio.h>
#include <string.h>

static TdcError validate_text(const char *text, size_t capacity)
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

static TdcError validate_camera_ref(const TdcCameraRef *camera)
{
    TdcError error;

    if (camera == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    if ((unsigned)camera->kind > (unsigned)TDC_CAMERA_PHYSICAL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    error = validate_text(camera->camera_id, TDC_CAMERA_ID_MAX);
    if (error != TDC_OK) {
        return error;
    }

    error = validate_text(camera->physical_id, TDC_CAMERA_ID_MAX);
    if (error != TDC_OK) {
        return error;
    }

    switch (camera->kind) {
    case TDC_CAMERA_AUTO:
        if (camera->camera_id[0] != '\0'
            || camera->physical_id[0] != '\0') {
            return TDC_ERR_INVALID_ARGUMENT;
        }
        break;

    case TDC_CAMERA_LOGICAL:
        if (camera->camera_id[0] == '\0'
            || camera->physical_id[0] != '\0') {
            return TDC_ERR_INVALID_ARGUMENT;
        }
        break;

    case TDC_CAMERA_PHYSICAL:
        if (camera->camera_id[0] == '\0'
            || camera->physical_id[0] == '\0') {
            return TDC_ERR_INVALID_ARGUMENT;
        }
        break;

    default:
        return TDC_ERR_INVALID_ARGUMENT;
    }

    return TDC_OK;
}

static bool selector_component_valid(const char *component)
{
    size_t i;

    for (i = 0u; component[i] != '\0'; ++i) {
        unsigned char byte = (unsigned char)component[i];

        if (byte < 0x20u || byte == 0x7fu || byte == ':') {
            return false;
        }
    }

    return true;
}

bool tdc_camera_ref_equal(const TdcCameraRef *a, const TdcCameraRef *b)
{
    if (validate_camera_ref(a) != TDC_OK
        || validate_camera_ref(b) != TDC_OK
        || a->kind != b->kind) {
        return false;
    }

    switch (a->kind) {
    case TDC_CAMERA_AUTO:
        return true;
    case TDC_CAMERA_LOGICAL:
        return strcmp(a->camera_id, b->camera_id) == 0;
    case TDC_CAMERA_PHYSICAL:
        return strcmp(a->camera_id, b->camera_id) == 0
            && strcmp(a->physical_id, b->physical_id) == 0;
    default:
        return false;
    }
}

TdcError tdc_device_profile_find_camera(
    const TdcCapabilities *capabilities,
    const TdcCameraRef *camera,
    size_t *out_index)
{
    TdcError error;
    size_t i;
    size_t found = 0u;
    bool matched = false;

    if (out_index == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    *out_index = 0u;

    if (capabilities == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    error = validate_camera_ref(camera);
    if (error != TDC_OK) {
        return error;
    }

    if (capabilities->camera_count > TDC_MAX_CAMERAS) {
        return TDC_ERR_CAPACITY;
    }

    if (camera->kind == TDC_CAMERA_PHYSICAL
        && !capabilities->physical_camera_extension) {
        return TDC_ERR_PHYSICAL_CAMERA_UNAVAILABLE;
    }

    for (i = 0u; i < capabilities->camera_count; ++i) {
        const TdcCameraInfo *info = &capabilities->cameras[i];

        error = validate_camera_ref(&info->camera);
        if (error != TDC_OK) {
            return error;
        }

        if (camera->kind == TDC_CAMERA_AUTO) {
            if (info->camera.kind != TDC_CAMERA_PHYSICAL && !matched) {
                found = i;
                matched = true;
            }
            continue;
        }

        if (!tdc_camera_ref_equal(camera, &info->camera)) {
            continue;
        }

        if (matched) {
            return TDC_ERR_AMBIGUOUS;
        }

        found = i;
        matched = true;
    }

    if (!matched) {
        return camera->kind == TDC_CAMERA_PHYSICAL
            ? TDC_ERR_PHYSICAL_CAMERA_UNAVAILABLE
            : TDC_ERR_NOT_FOUND;
    }

    if (camera->kind == TDC_CAMERA_PHYSICAL
        && !capabilities->cameras[found].physical_binding_supported) {
        return TDC_ERR_PHYSICAL_CAMERA_UNAVAILABLE;
    }

    *out_index = found;
    return TDC_OK;
}

TdcError tdc_device_profile_find_display(
    const TdcCapabilities *capabilities,
    uint32_t display_id,
    size_t *out_index)
{
    size_t i;
    size_t found = 0u;
    bool matched = false;

    if (out_index == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    *out_index = 0u;

    if (capabilities == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    if (capabilities->display_count > TDC_MAX_DISPLAYS) {
        return TDC_ERR_CAPACITY;
    }

    for (i = 0u; i < capabilities->display_count; ++i) {
        if (capabilities->displays[i].display_id == display_id) {
            if (matched) {
                return TDC_ERR_AMBIGUOUS;
            }
            found = i;
            matched = true;
        }
    }

    if (!matched) {
        return TDC_ERR_NOT_FOUND;
    }

    *out_index = found;
    return TDC_OK;
}

TdcError tdc_device_profile_camera_label(
    const TdcCameraInfo *camera,
    char out_label[TDC_LABEL_MAX])
{
    const char *facing;
    char text[2u * TDC_CAMERA_ID_MAX + 64u] = {0};
    TdcError error;
    int written;

    if (out_label == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    memset(out_label, 0, TDC_LABEL_MAX);

    if (camera == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    error = validate_camera_ref(&camera->camera);
    if (error != TDC_OK) {
        return error;
    }

    switch (camera->facing) {
    case TDC_CAMERA_FACING_UNKNOWN:
        facing = "Camera";
        break;
    case TDC_CAMERA_FACING_FRONT:
        facing = "Front camera";
        break;
    case TDC_CAMERA_FACING_BACK:
        facing = "Back camera";
        break;
    case TDC_CAMERA_FACING_EXTERNAL:
        facing = "External camera";
        break;
    default:
        return TDC_ERR_INVALID_ARGUMENT;
    }

    switch (camera->camera.kind) {
    case TDC_CAMERA_AUTO:
        written = snprintf(text, sizeof(text), "%s", "Auto");
        break;
    case TDC_CAMERA_LOGICAL:
        written = snprintf(text, sizeof(text), "%s %s",
                           facing, camera->camera.camera_id);
        break;
    case TDC_CAMERA_PHYSICAL:
        written = snprintf(text, sizeof(text), "%s %s (physical %s)",
                           facing, camera->camera.camera_id,
                           camera->camera.physical_id);
        break;
    default:
        return TDC_ERR_INVALID_ARGUMENT;
    }

    if (written < 0) {
        return TDC_ERR_FORMAT;
    }

    if ((size_t)written >= sizeof(text)
        || (size_t)written >= TDC_LABEL_MAX) {
        return TDC_ERR_TRUNCATED;
    }

    memcpy(out_label, text, (size_t)written + 1u);
    return TDC_OK;
}

TdcError tdc_device_profile_physical_selector(
    const TdcCameraRef *camera,
    char out_selector[TDC_SERIAL_MAX])
{
    TdcError error;
    int written;

    if (out_selector == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    memset(out_selector, 0, TDC_SERIAL_MAX);

    error = validate_camera_ref(camera);
    if (error != TDC_OK) {
        return error;
    }

    if (camera->kind != TDC_CAMERA_PHYSICAL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    if (!selector_component_valid(camera->camera_id)
        || !selector_component_valid(camera->physical_id)) {
        return TDC_ERR_MALFORMED;
    }

    /* The selector retains the logical parent and exact member ID. */
    written = snprintf(out_selector, TDC_SERIAL_MAX, "%s:%s",
                       camera->camera_id, camera->physical_id);

    if (written < 0) {
        out_selector[0] = '\0';
        return TDC_ERR_FORMAT;
    }

    if ((size_t)written >= TDC_SERIAL_MAX) {
        out_selector[0] = '\0';
        return TDC_ERR_TRUNCATED;
    }

    return TDC_OK;
}

TdcError tdc_device_profile_confirm_camera(
    const TdcCameraRef *requested,
    const TdcCameraRef *reported,
    bool physical_result_present)
{
    TdcError error = validate_camera_ref(requested);

    if (error != TDC_OK) {
        return error;
    }

    if (requested->kind == TDC_CAMERA_PHYSICAL) {
        if (!physical_result_present || reported == NULL
            || reported->kind != TDC_CAMERA_PHYSICAL
            || !tdc_camera_ref_equal(requested, reported)) {
            return TDC_ERR_PHYSICAL_CAMERA_UNCONFIRMED;
        }
        return TDC_OK;
    }

    if (reported == NULL) {
        return requested->kind == TDC_CAMERA_AUTO
            ? TDC_OK : TDC_ERR_IDENTITY_MISMATCH;
    }

    error = validate_camera_ref(reported);
    if (error != TDC_OK) {
        return error;
    }

    if (requested->kind == TDC_CAMERA_AUTO) {
        return TDC_OK;
    }

    if (reported->kind == TDC_CAMERA_AUTO
        || strcmp(requested->camera_id, reported->camera_id) != 0) {
        return TDC_ERR_IDENTITY_MISMATCH;
    }

    return TDC_OK;
}

TdcError tdc_device_profile_validate_encoder(
    const TdcCapabilities *capabilities,
    TdcVideoCodec codec,
    const char encoder[TDC_ENCODER_NAME_MAX])
{
    TdcError error;
    size_t i;
    bool name_found = false;
    bool compatible = false;
    bool automatic;

    if (capabilities == NULL || encoder == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    if ((unsigned)codec > (unsigned)TDC_VIDEO_CODEC_AV1) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    if (capabilities->encoder_count > TDC_MAX_ENCODERS) {
        return TDC_ERR_CAPACITY;
    }

    error = validate_text(encoder, TDC_ENCODER_NAME_MAX);
    if (error != TDC_OK) {
        return error;
    }

    automatic = encoder[0] == '\0';

    if (automatic && (codec == TDC_VIDEO_CODEC_AUTO
                      || capabilities->encoder_count == 0u)) {
        return TDC_OK;
    }

    for (i = 0u; i < capabilities->encoder_count; ++i) {
        const TdcEncoderInfo *info = &capabilities->encoders[i];

        if (info->codec == TDC_VIDEO_CODEC_AUTO
            || (unsigned)info->codec > (unsigned)TDC_VIDEO_CODEC_AV1) {
            return TDC_ERR_MALFORMED;
        }

        error = validate_text(info->name, TDC_ENCODER_NAME_MAX);
        if (error != TDC_OK) {
            return error;
        }

        if (info->name[0] == '\0') {
            return TDC_ERR_MALFORMED;
        }

        if (!automatic && strcmp(encoder, info->name) != 0) {
            continue;
        }

        name_found = true;

        if (codec == TDC_VIDEO_CODEC_AUTO || codec == info->codec) {
            compatible = true;
        }
    }

    if (compatible) {
        return TDC_OK;
    }

    if (!automatic && !name_found) {
        return TDC_ERR_NOT_FOUND;
    }

    return TDC_ERR_UNSUPPORTED;
}
