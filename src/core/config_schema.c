#include "tdc/config.h"

#include <errno.h>
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static size_t cfg_length(const char *text, size_t capacity)
{
    const char *end = memchr(text, '\0', capacity);

    return end == NULL ? capacity : (size_t)(end - text);
}

static bool cfg_utf8(const char *text, size_t length)
{
    size_t i = 0;

    while (i < length) {
        unsigned char c = (unsigned char)text[i++];
        uint32_t value;
        uint32_t minimum;
        size_t remaining;

        if (c < 0x80u) {
            continue;
        }
        if (c >= 0xc2u && c <= 0xdfu) {
            value = c & 0x1fu;
            minimum = 0x80u;
            remaining = 1;
        } else if (c >= 0xe0u && c <= 0xefu) {
            value = c & 0x0fu;
            minimum = 0x800u;
            remaining = 2;
        } else if (c >= 0xf0u && c <= 0xf4u) {
            value = c & 0x07u;
            minimum = 0x10000u;
            remaining = 3;
        } else {
            return false;
        }
        if (remaining > length - i) {
            return false;
        }
        while (remaining != 0) {
            c = (unsigned char)text[i++];
            if ((c & 0xc0u) != 0x80u) {
                return false;
            }
            value = (value << 6) | (c & 0x3fu);
            --remaining;
        }
        if (value < minimum || value > 0x10ffffu
            || (value >= 0xd800u && value <= 0xdfffu)) {
            return false;
        }
    }
    return true;
}

static TdcError cfg_string_check(const char *text,
                                 size_t capacity,
                                 bool required,
                                 bool identifier)
{
    size_t length = cfg_length(text, capacity);
    size_t i;

    if (length == capacity) {
        return TDC_ERR_CAPACITY;
    }
    if (required && length == 0) {
        return TDC_ERR_MALFORMED;
    }
    if (!cfg_utf8(text, length)) {
        return TDC_ERR_INVALID_UTF8;
    }
    if (identifier) {
        for (i = 0; i < length; ++i) {
            unsigned char c = (unsigned char)text[i];

            if (c < 0x20u || c == 0x7fu) {
                return TDC_ERR_MALFORMED;
            }
        }
    }
    return TDC_OK;
}

static TdcError cfg_issue(TdcConfigIssue *issue,
                          TdcError error,
                          TdcConfigSection section,
                          TdcSetting setting,
                          size_t index)
{
    if (issue != NULL) {
        memset(issue, 0, sizeof(*issue));
        issue->error = error;
        issue->section = section;
        issue->setting = setting;
        if (index != SIZE_MAX) {
            issue->has_device_index = true;
            issue->device_index = index;
        }
    }
    return error;
}

static TdcError cfg_identity_check(const TdcDeviceId *identity)
{
    TdcError error = cfg_string_check(identity->value,
                                      sizeof(identity->value), true, true);
    size_t i;
    bool nonspace = false;

    if (error != TDC_OK) {
        return error;
    }
    for (i = 0; identity->value[i] != '\0'; ++i) {
        if (identity->value[i] != ' ') {
            nonspace = true;
        }
    }
    return nonspace ? TDC_OK : TDC_ERR_MALFORMED;
}

static bool cfg_same_identity(const TdcDeviceId *a, const TdcDeviceId *b)
{
    size_t an = cfg_length(a->value, sizeof(a->value));
    size_t bn = cfg_length(b->value, sizeof(b->value));

    return an != 0 && an < sizeof(a->value) && an == bn
        && memcmp(a->value, b->value, an) == 0;
}

void tdc_config_defaults(TdcConfig *out_config)
{
    if (out_config == NULL) {
        return;
    }
    memset(out_config, 0, sizeof(*out_config));
    out_config->schema_version = TDC_CONFIG_SCHEMA_VERSION;
    out_config->appearance.color_scheme = TDC_COLOR_SYSTEM;
    out_config->video.preview_scaler = TDC_SCALER_EWA_LANCZOS_SHARP;
    out_config->video.output_scaler = TDC_SCALER_EWA_LANCZOS_SHARP;
    out_config->video.preferred_width = TDC_CONFIG_DEFAULT_WIDTH;
    out_config->video.preferred_height = TDC_CONFIG_DEFAULT_HEIGHT;
    out_config->video.preferred_fps = TDC_CONFIG_DEFAULT_FPS;
    out_config->video.pacing = TDC_PACING_SMOOTH;
    out_config->dependencies.adb.mode = TDC_DEPENDENCY_DEFAULT;
    out_config->dependencies.scrcpy.mode = TDC_DEPENDENCY_DEFAULT;
    out_config->session.auto_select = true;
    out_config->session.select_after_connect = true;
    out_config->session.bounded_reconnect = true;
    out_config->outputs.v4l2_enabled = true;
    memcpy(out_config->outputs.v4l2_device, "/dev/video10",
           sizeof("/dev/video10"));
}

void tdc_config_saved_device_defaults(const TdcDeviceId *identity,
                                       TdcSavedDevice *out_device)
{
    TdcDeviceId saved_identity;

    if (out_device == NULL) {
        return;
    }
    memset(&saved_identity, 0, sizeof(saved_identity));
    if (identity != NULL && cfg_identity_check(identity) == TDC_OK) {
        size_t length = cfg_length(identity->value, sizeof(identity->value));

        memcpy(saved_identity.value, identity->value, length + 1);
    }
    memset(out_device, 0, sizeof(*out_device));
    out_device->identity = saved_identity;
    out_device->last_kind = TDC_SOURCE_CAMERA;
    out_device->camera.kind = TDC_SOURCE_CAMERA;
    out_device->camera.preset = TDC_PROFILE_AUTO;
    out_device->camera.orientation = TDC_ORIENTATION_AUTO;
    out_device->camera.codec = TDC_VIDEO_CODEC_AUTO;
    out_device->camera.audio_source = TDC_AUDIO_OFF;
    out_device->camera.source.camera.camera.kind = TDC_CAMERA_AUTO;
    out_device->camera.source.camera.hardware_zoom = 1.0;
    out_device->screen.kind = TDC_SOURCE_SCREEN;
    out_device->screen.preset = TDC_PROFILE_AUTO;
    out_device->screen.orientation = TDC_ORIENTATION_AUTO;
    out_device->screen.codec = TDC_VIDEO_CODEC_AUTO;
    out_device->screen.audio_source = TDC_AUDIO_OFF;
    out_device->transform.rotation = TDC_ROTATION_0;
    out_device->transform.framing = TDC_FRAMING_FIT;
}

static TdcError cfg_dependency_check(const TdcDependencyOverride *override)
{
    TdcError error;

    if (override->mode != TDC_DEPENDENCY_DEFAULT
        && override->mode != TDC_DEPENDENCY_CUSTOM) {
        return TDC_ERR_OUT_OF_RANGE;
    }
    error = cfg_string_check(override->path, sizeof(override->path),
                             override->mode == TDC_DEPENDENCY_CUSTOM, false);
    if (error != TDC_OK) {
        return error;
    }
    if (override->mode == TDC_DEPENDENCY_CUSTOM
        && (override->path[0] != '/' || override->path[1] == '\0')) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    return TDC_OK;
}

TdcError tdc_config_validate_dependencies(
    const TdcDependenciesConfig *dependencies,
    TdcConfigIssue *out_issue)
{
    TdcError error;

    if (out_issue != NULL) {
        memset(out_issue, 0, sizeof(*out_issue));
    }
    if (dependencies == NULL) {
        return cfg_issue(out_issue, TDC_ERR_INVALID_ARGUMENT,
                         TDC_CONFIG_SECTION_DEPENDENCIES,
                         TDC_SETTING_NONE, SIZE_MAX);
    }

    error = cfg_dependency_check(&dependencies->adb);
    if (error != TDC_OK) {
        return cfg_issue(out_issue, error, TDC_CONFIG_SECTION_DEPENDENCIES,
                         TDC_SETTING_ADB_OVERRIDE, SIZE_MAX);
    }
    error = cfg_dependency_check(&dependencies->scrcpy);
    if (error != TDC_OK) {
        return cfg_issue(out_issue, error, TDC_CONFIG_SECTION_DEPENDENCIES,
                         TDC_SETTING_SCRCPY_OVERRIDE, SIZE_MAX);
    }
    return TDC_OK;
}

static bool cfg_scaler_valid(TdcScaler scaler)
{
    return scaler == TDC_SCALER_EWA_LANCZOS_SHARP
        || scaler == TDC_SCALER_LANCZOS_3
        || scaler == TDC_SCALER_BILINEAR
        || scaler == TDC_SCALER_NEAREST;
}

static TdcError cfg_profile_check(const TdcCaptureProfile *profile,
                                  TdcVideoSource expected_kind,
                                  size_t index,
                                  TdcConfigIssue *issue)
{
    TdcConfigSection section = expected_kind == TDC_SOURCE_CAMERA
        ? TDC_CONFIG_SECTION_CAMERA : TDC_CONFIG_SECTION_SCREEN;
    TdcError error;

    if (profile->kind != expected_kind) {
        return cfg_issue(issue, TDC_ERR_INVALID_PROFILE, section,
                         TDC_SETTING_VIDEO_SOURCE, index);
    }
    if ((unsigned int)profile->preset > (unsigned int)TDC_PROFILE_CUSTOM) {
        return cfg_issue(issue, TDC_ERR_INVALID_PROFILE, section,
                         TDC_SETTING_PROFILE, index);
    }
    if ((profile->size.width == 0) != (profile->size.height == 0)) {
        return cfg_issue(issue, TDC_ERR_INVALID_PROFILE, section,
                         TDC_SETTING_SIZE, index);
    }
    if ((unsigned int)profile->orientation
        > (unsigned int)TDC_ORIENTATION_270) {
        return cfg_issue(issue, TDC_ERR_INVALID_PROFILE, section,
                         TDC_SETTING_ORIENTATION, index);
    }
    if ((unsigned int)profile->codec > (unsigned int)TDC_VIDEO_CODEC_AV1) {
        return cfg_issue(issue, TDC_ERR_INVALID_PROFILE, section,
                         TDC_SETTING_CODEC, index);
    }
    if (profile->audio_source != TDC_AUDIO_OFF
        && profile->audio_source != TDC_AUDIO_PHONE_MIC) {
        return cfg_issue(issue, TDC_ERR_INVALID_PROFILE, section,
                         TDC_SETTING_AUDIO_SOURCE, index);
    }
    error = cfg_string_check(profile->encoder, sizeof(profile->encoder),
                             false, false);
    if (error != TDC_OK) {
        return cfg_issue(issue, error, section, TDC_SETTING_ENCODER, index);
    }

    if (expected_kind == TDC_SOURCE_CAMERA) {
        const TdcCameraProfile *camera = &profile->source.camera;
        const TdcCameraRef *ref = &camera->camera;

        if (!isfinite(camera->hardware_zoom) || camera->hardware_zoom <= 0.0) {
            return cfg_issue(issue, TDC_ERR_INVALID_PROFILE, section,
                             TDC_SETTING_HARDWARE_ZOOM, index);
        }
        if (ref->kind != TDC_CAMERA_AUTO
            && ref->kind != TDC_CAMERA_LOGICAL
            && ref->kind != TDC_CAMERA_PHYSICAL) {
            return cfg_issue(issue, TDC_ERR_INVALID_PROFILE, section,
                             TDC_SETTING_CAMERA, index);
        }
        error = cfg_string_check(ref->camera_id, sizeof(ref->camera_id),
                                 ref->kind != TDC_CAMERA_AUTO, true);
        if (error == TDC_OK) {
            error = cfg_string_check(ref->physical_id,
                                     sizeof(ref->physical_id),
                                     ref->kind == TDC_CAMERA_PHYSICAL, true);
        }
        if (error != TDC_OK) {
            return cfg_issue(issue, error, section, TDC_SETTING_CAMERA, index);
        }
        if ((ref->kind == TDC_CAMERA_AUTO && ref->camera_id[0] != '\0')
            || (ref->kind != TDC_CAMERA_PHYSICAL
                && ref->physical_id[0] != '\0')) {
            return cfg_issue(issue, TDC_ERR_INVALID_PROFILE, section,
                             TDC_SETTING_CAMERA, index);
        }
    }
    return TDC_OK;
}

static TdcError cfg_saved_check(const TdcSavedDevice *device,
                                size_t index,
                                TdcConfigIssue *issue)
{
    TdcError error = cfg_identity_check(&device->identity);

    if (error != TDC_OK) {
        return cfg_issue(issue, error, TDC_CONFIG_SECTION_DEVICE,
                         TDC_SETTING_DEVICE, index);
    }
    if (device->last_kind != TDC_SOURCE_CAMERA
        && device->last_kind != TDC_SOURCE_SCREEN) {
        return cfg_issue(issue, TDC_ERR_OUT_OF_RANGE,
                         TDC_CONFIG_SECTION_DEVICE,
                         TDC_SETTING_VIDEO_SOURCE, index);
    }
    if (device->transform.rotation != TDC_ROTATION_0
        && device->transform.rotation != TDC_ROTATION_90
        && device->transform.rotation != TDC_ROTATION_180
        && device->transform.rotation != TDC_ROTATION_270) {
        return cfg_issue(issue, TDC_ERR_OUT_OF_RANGE,
                         TDC_CONFIG_SECTION_DEVICE,
                         TDC_SETTING_OUTPUT_ROTATION, index);
    }
    if (device->transform.framing != TDC_FRAMING_FIT
        && device->transform.framing != TDC_FRAMING_FILL) {
        return cfg_issue(issue, TDC_ERR_OUT_OF_RANGE,
                         TDC_CONFIG_SECTION_DEVICE,
                         TDC_SETTING_FRAMING, index);
    }
    error = cfg_profile_check(&device->camera, TDC_SOURCE_CAMERA,
                              index, issue);
    if (error != TDC_OK) {
        return error;
    }
    return cfg_profile_check(&device->screen, TDC_SOURCE_SCREEN,
                             index, issue);
}

TdcError tdc_config_validate(const TdcConfig *config,
                             TdcConfigIssue *out_issue)
{
    TdcError error;
    size_t i;
    size_t j;

    if (out_issue != NULL) {
        memset(out_issue, 0, sizeof(*out_issue));
    }
    if (config == NULL) {
        return cfg_issue(out_issue, TDC_ERR_INVALID_ARGUMENT,
                         TDC_CONFIG_SECTION_ROOT, TDC_SETTING_NONE, SIZE_MAX);
    }
    if (config->schema_version != TDC_CONFIG_SCHEMA_VERSION) {
        error = config->schema_version > TDC_CONFIG_SCHEMA_VERSION
            ? TDC_ERR_CONFIG_FUTURE : TDC_ERR_CONFIG_MIGRATION;
        return cfg_issue(out_issue, error, TDC_CONFIG_SECTION_ROOT,
                         TDC_SETTING_NONE, SIZE_MAX);
    }
    if (config->appearance.color_scheme != TDC_COLOR_SYSTEM
        && config->appearance.color_scheme != TDC_COLOR_LIGHT
        && config->appearance.color_scheme != TDC_COLOR_DARK) {
        return cfg_issue(out_issue, TDC_ERR_OUT_OF_RANGE,
                         TDC_CONFIG_SECTION_APPEARANCE,
                         TDC_SETTING_APPEARANCE, SIZE_MAX);
    }
    if (!cfg_scaler_valid(config->video.preview_scaler)) {
        return cfg_issue(out_issue, TDC_ERR_OUT_OF_RANGE,
                         TDC_CONFIG_SECTION_VIDEO,
                         TDC_SETTING_PREVIEW_SCALER, SIZE_MAX);
    }
    if (!cfg_scaler_valid(config->video.output_scaler)) {
        return cfg_issue(out_issue, TDC_ERR_OUT_OF_RANGE,
                         TDC_CONFIG_SECTION_VIDEO,
                         TDC_SETTING_OUTPUT_SCALER, SIZE_MAX);
    }
    if (config->video.preferred_width < TDC_CONFIG_WIDTH_MIN
        || config->video.preferred_width > TDC_CONFIG_WIDTH_MAX
        || config->video.preferred_height < TDC_CONFIG_HEIGHT_MIN
        || config->video.preferred_height > TDC_CONFIG_HEIGHT_MAX
        || config->video.preferred_fps < TDC_CONFIG_FPS_MIN
        || config->video.preferred_fps > TDC_CONFIG_FPS_MAX) {
        return cfg_issue(out_issue, TDC_ERR_OUT_OF_RANGE,
                         TDC_CONFIG_SECTION_VIDEO,
                         TDC_SETTING_PREFERRED_OUTPUT_FORMAT, SIZE_MAX);
    }
    if (config->video.pacing != TDC_PACING_SMOOTH
        && config->video.pacing != TDC_PACING_BALANCED
        && config->video.pacing != TDC_PACING_MINIMUM) {
        return cfg_issue(out_issue, TDC_ERR_OUT_OF_RANGE,
                         TDC_CONFIG_SECTION_VIDEO,
                         TDC_SETTING_PRESENTATION_PACING, SIZE_MAX);
    }
    error = cfg_string_check(config->outputs.v4l2_device,
                             sizeof(config->outputs.v4l2_device),
                             config->outputs.v4l2_enabled, false);
    if (error != TDC_OK) {
        return cfg_issue(out_issue, error, TDC_CONFIG_SECTION_OUTPUTS,
                         TDC_SETTING_V4L2_DEVICE, SIZE_MAX);
    }
    if (config->outputs.v4l2_enabled
        && config->outputs.v4l2_device[0] != '/') {
        return cfg_issue(out_issue, TDC_ERR_INVALID_ARGUMENT,
                         TDC_CONFIG_SECTION_OUTPUTS,
                         TDC_SETTING_V4L2_DEVICE, SIZE_MAX);
    }

    error = tdc_config_validate_dependencies(&config->dependencies, out_issue);
    if (error != TDC_OK) {
        return error;
    }

    if (config->has_last_selected_device) {
        error = cfg_identity_check(&config->last_selected_device);
        if (error != TDC_OK) {
            return cfg_issue(out_issue, error, TDC_CONFIG_SECTION_SESSION,
                             TDC_SETTING_DEVICE, SIZE_MAX);
        }
    }
    if (config->device_count > TDC_MAX_SAVED_DEVICES) {
        return cfg_issue(out_issue, TDC_ERR_CAPACITY,
                         TDC_CONFIG_SECTION_DEVICE,
                         TDC_SETTING_DEVICE, SIZE_MAX);
    }
    for (i = 0; i < config->device_count; ++i) {
        error = cfg_saved_check(&config->devices[i], i, out_issue);
        if (error != TDC_OK) {
            return error;
        }
        for (j = 0; j < i; ++j) {
            if (cfg_same_identity(&config->devices[i].identity,
                                  &config->devices[j].identity)) {
                return cfg_issue(out_issue, TDC_ERR_AMBIGUOUS,
                                 TDC_CONFIG_SECTION_DEVICE,
                                 TDC_SETTING_DEVICE, i);
            }
        }
    }
    return TDC_OK;
}

TdcError tdc_config_find_device(const TdcConfig *config,
                                const TdcDeviceId *identity,
                                size_t *out_index)
{
    size_t i;
    size_t found = SIZE_MAX;
    TdcError error;

    if (config == NULL || identity == NULL || out_index == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    if (config->device_count > TDC_MAX_SAVED_DEVICES) {
        return TDC_ERR_CAPACITY;
    }
    error = cfg_identity_check(identity);
    if (error != TDC_OK) {
        return error;
    }
    for (i = 0; i < config->device_count; ++i) {
        if (cfg_same_identity(&config->devices[i].identity, identity)) {
            if (found != SIZE_MAX) {
                return TDC_ERR_AMBIGUOUS;
            }
            found = i;
        }
    }
    if (found == SIZE_MAX) {
        return TDC_ERR_NOT_FOUND;
    }
    *out_index = found;
    return TDC_OK;
}

TdcError tdc_config_set_device(TdcConfig *config,
                               const TdcSavedDevice *device)
{
    size_t index = 0;
    TdcError error;

    if (config == NULL || device == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    if (config->schema_version != TDC_CONFIG_SCHEMA_VERSION) {
        return config->schema_version > TDC_CONFIG_SCHEMA_VERSION
            ? TDC_ERR_CONFIG_FUTURE : TDC_ERR_CONFIG_MIGRATION;
    }
    error = cfg_saved_check(device, 0, NULL);
    if (error != TDC_OK) {
        return error;
    }
    error = tdc_config_find_device(config, &device->identity, &index);
    if (error == TDC_ERR_NOT_FOUND) {
        if (config->device_count >= TDC_MAX_SAVED_DEVICES) {
            return TDC_ERR_CAPACITY;
        }
        index = config->device_count;
        config->devices[index] = *device;
        ++config->device_count;
    } else if (error == TDC_OK) {
        config->devices[index] = *device;
    } else {
        return error;
    }
    return TDC_OK;
}

TdcError tdc_config_start_options(const TdcConfig *config,
                                  TdcStartOptions *out_options)
{
    TdcStartOptions result;
    TdcError error;

    if (config == NULL || out_options == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    error = tdc_config_validate(config, NULL);
    if (error != TDC_OK) {
        return error;
    }

    memset(&result, 0, sizeof(result));
    result.preferred_output.width = config->video.preferred_width;
    result.preferred_output.height = config->video.preferred_height;
    result.preferred_output.fps = config->video.preferred_fps;
    result.pacing = config->video.pacing;
    result.v4l2_enabled = config->outputs.v4l2_enabled;
    memcpy(result.v4l2_device, config->outputs.v4l2_device,
           strlen(config->outputs.v4l2_device) + 1);
    *out_options = result;
    return TDC_OK;
}

/* The field tables are the persistence allowlist. Runtime state, transport
 * records and pairing material have no representation in these tables.
 */
typedef enum CfgTable {
    CFG_ROOT = 0,
    CFG_GENERAL,
    CFG_PREVIEW,
    CFG_OUTPUT,
    CFG_DEPENDENCIES,
    CFG_DEVICE,
    CFG_CAMERA,
    CFG_SCREEN,
    CFG_APPEARANCE,
    CFG_VIDEO,
    CFG_OUTPUTS,
    CFG_SESSION,
    CFG_ADB,
    CFG_SCRCPY,
    CFG_TRANSFORM,
    CFG_UNKNOWN,
    CFG_TABLE_COUNT
} CfgTable;

typedef enum CfgType {
    CFG_BOOL = 0,
    CFG_UNSIGNED,
    CFG_DOUBLE,
    CFG_STRING,
    CFG_COLOR,
    CFG_SCALER,
    CFG_PACING,
    CFG_DEPENDENCY,
    CFG_SOURCE,
    CFG_ROTATION,
    CFG_FRAMING,
    CFG_PRESET,
    CFG_ORIENTATION,
    CFG_CODEC,
    CFG_AUDIO,
    CFG_CAMERA_KIND
} CfgType;

typedef struct CfgField {
    const char *key;
    CfgTable table;
    TdcConfigSection section;
    TdcSetting setting;
    CfgType type;
    size_t offset;
    size_t capacity;
} CfgField;

#define CFG_GLOBAL(key_, table_, section_, setting_, type_, member_) \
    { key_, table_, section_, setting_, type_, \
      offsetof(TdcConfig, member_), sizeof(((TdcConfig *)0)->member_) }

#define CFG_SAVED(key_, table_, section_, setting_, type_, member_) \
    { key_, table_, section_, setting_, type_, \
      offsetof(TdcSavedDevice, member_), \
      sizeof(((TdcSavedDevice *)0)->member_) }

static const CfgField cfg_global_fields[] = {
    CFG_GLOBAL("schema_version", CFG_ROOT, TDC_CONFIG_SECTION_ROOT,
               TDC_SETTING_NONE, CFG_UNSIGNED, schema_version),
    CFG_GLOBAL("color_scheme", CFG_GENERAL, TDC_CONFIG_SECTION_APPEARANCE,
               TDC_SETTING_APPEARANCE, CFG_COLOR, appearance.color_scheme),
    CFG_GLOBAL("auto_select", CFG_GENERAL, TDC_CONFIG_SECTION_SESSION,
               TDC_SETTING_AUTO_SELECT, CFG_BOOL, session.auto_select),
    CFG_GLOBAL("select_after_connect", CFG_GENERAL, TDC_CONFIG_SECTION_SESSION,
               TDC_SETTING_SELECT_AFTER_CONNECT, CFG_BOOL,
               session.select_after_connect),
    CFG_GLOBAL("bounded_reconnect", CFG_GENERAL, TDC_CONFIG_SECTION_SESSION,
               TDC_SETTING_BOUNDED_RECONNECT, CFG_BOOL,
               session.bounded_reconnect),
    CFG_GLOBAL("has_last_selected_device", CFG_GENERAL,
               TDC_CONFIG_SECTION_SESSION, TDC_SETTING_DEVICE,
               CFG_BOOL, has_last_selected_device),
    CFG_GLOBAL("last_selected_device", CFG_GENERAL,
               TDC_CONFIG_SECTION_SESSION, TDC_SETTING_DEVICE,
               CFG_STRING, last_selected_device.value),
    CFG_GLOBAL("preview_scaler", CFG_PREVIEW, TDC_CONFIG_SECTION_VIDEO,
               TDC_SETTING_PREVIEW_SCALER, CFG_SCALER, video.preview_scaler),
    CFG_GLOBAL("output_scaler", CFG_OUTPUT, TDC_CONFIG_SECTION_VIDEO,
               TDC_SETTING_OUTPUT_SCALER, CFG_SCALER, video.output_scaler),
    CFG_GLOBAL("preferred_width", CFG_OUTPUT, TDC_CONFIG_SECTION_VIDEO,
               TDC_SETTING_PREFERRED_OUTPUT_FORMAT, CFG_UNSIGNED,
               video.preferred_width),
    CFG_GLOBAL("preferred_height", CFG_OUTPUT, TDC_CONFIG_SECTION_VIDEO,
               TDC_SETTING_PREFERRED_OUTPUT_FORMAT, CFG_UNSIGNED,
               video.preferred_height),
    CFG_GLOBAL("preferred_fps", CFG_OUTPUT, TDC_CONFIG_SECTION_VIDEO,
               TDC_SETTING_PREFERRED_OUTPUT_FORMAT, CFG_UNSIGNED,
               video.preferred_fps),
    CFG_GLOBAL("pacing", CFG_OUTPUT, TDC_CONFIG_SECTION_VIDEO,
               TDC_SETTING_PRESENTATION_PACING, CFG_PACING, video.pacing),
    CFG_GLOBAL("v4l2_enabled", CFG_OUTPUT, TDC_CONFIG_SECTION_OUTPUTS,
               TDC_SETTING_V4L2_ENABLED, CFG_BOOL, outputs.v4l2_enabled),
    CFG_GLOBAL("v4l2_device", CFG_OUTPUT, TDC_CONFIG_SECTION_OUTPUTS,
               TDC_SETTING_V4L2_DEVICE, CFG_STRING, outputs.v4l2_device),
    CFG_GLOBAL("adb_mode", CFG_DEPENDENCIES,
               TDC_CONFIG_SECTION_DEPENDENCIES, TDC_SETTING_ADB_OVERRIDE,
               CFG_DEPENDENCY, dependencies.adb.mode),
    CFG_GLOBAL("adb_path", CFG_DEPENDENCIES,
               TDC_CONFIG_SECTION_DEPENDENCIES, TDC_SETTING_ADB_OVERRIDE,
               CFG_STRING, dependencies.adb.path),
    CFG_GLOBAL("scrcpy_mode", CFG_DEPENDENCIES,
               TDC_CONFIG_SECTION_DEPENDENCIES, TDC_SETTING_SCRCPY_OVERRIDE,
               CFG_DEPENDENCY, dependencies.scrcpy.mode),
    CFG_GLOBAL("scrcpy_path", CFG_DEPENDENCIES,
               TDC_CONFIG_SECTION_DEPENDENCIES, TDC_SETTING_SCRCPY_OVERRIDE,
               CFG_STRING, dependencies.scrcpy.path)
};

#define CFG_PROFILE_FIELDS(table_, section_, member_) \
    CFG_SAVED("preset", table_, section_, TDC_SETTING_PROFILE, \
              CFG_PRESET, member_.preset), \
    CFG_SAVED("width", table_, section_, TDC_SETTING_SIZE, \
              CFG_UNSIGNED, member_.size.width), \
    CFG_SAVED("height", table_, section_, TDC_SETTING_SIZE, \
              CFG_UNSIGNED, member_.size.height), \
    CFG_SAVED("fps", table_, section_, TDC_SETTING_FPS, \
              CFG_UNSIGNED, member_.fps), \
    CFG_SAVED("orientation", table_, section_, TDC_SETTING_ORIENTATION, \
              CFG_ORIENTATION, member_.orientation), \
    CFG_SAVED("codec", table_, section_, TDC_SETTING_CODEC, \
              CFG_CODEC, member_.codec), \
    CFG_SAVED("bitrate_bps", table_, section_, TDC_SETTING_BITRATE, \
              CFG_UNSIGNED, member_.bitrate_bps), \
    CFG_SAVED("encoder", table_, section_, TDC_SETTING_ENCODER, \
              CFG_STRING, member_.encoder), \
    CFG_SAVED("audio_source", table_, section_, TDC_SETTING_AUDIO_SOURCE, \
              CFG_AUDIO, member_.audio_source)

static const CfgField cfg_saved_fields[] = {
    CFG_SAVED("identity", CFG_DEVICE, TDC_CONFIG_SECTION_DEVICE,
              TDC_SETTING_DEVICE, CFG_STRING, identity.value),
    CFG_SAVED("last_kind", CFG_DEVICE, TDC_CONFIG_SECTION_DEVICE,
              TDC_SETTING_VIDEO_SOURCE, CFG_SOURCE, last_kind),
    CFG_SAVED("rotation", CFG_DEVICE, TDC_CONFIG_SECTION_DEVICE,
              TDC_SETTING_OUTPUT_ROTATION, CFG_ROTATION, transform.rotation),
    CFG_SAVED("framing", CFG_DEVICE, TDC_CONFIG_SECTION_DEVICE,
              TDC_SETTING_FRAMING, CFG_FRAMING, transform.framing),
    CFG_SAVED("mirror", CFG_DEVICE, TDC_CONFIG_SECTION_DEVICE,
              TDC_SETTING_MIRROR, CFG_BOOL, transform.mirror),
    CFG_PROFILE_FIELDS(CFG_CAMERA, TDC_CONFIG_SECTION_CAMERA, camera),
    CFG_SAVED("camera_kind", CFG_CAMERA, TDC_CONFIG_SECTION_CAMERA,
              TDC_SETTING_CAMERA, CFG_CAMERA_KIND,
              camera.source.camera.camera.kind),
    CFG_SAVED("camera_id", CFG_CAMERA, TDC_CONFIG_SECTION_CAMERA,
              TDC_SETTING_CAMERA, CFG_STRING,
              camera.source.camera.camera.camera_id),
    CFG_SAVED("physical_id", CFG_CAMERA, TDC_CONFIG_SECTION_CAMERA,
              TDC_SETTING_CAMERA, CFG_STRING,
              camera.source.camera.camera.physical_id),
    CFG_SAVED("hardware_zoom", CFG_CAMERA, TDC_CONFIG_SECTION_CAMERA,
              TDC_SETTING_HARDWARE_ZOOM, CFG_DOUBLE,
              camera.source.camera.hardware_zoom),
    CFG_PROFILE_FIELDS(CFG_SCREEN, TDC_CONFIG_SECTION_SCREEN, screen),
    CFG_SAVED("display_id", CFG_SCREEN, TDC_CONFIG_SECTION_SCREEN,
              TDC_SETTING_DISPLAY, CFG_UNSIGNED, screen.source.screen.display_id)
};

#undef CFG_PROFILE_FIELDS
#undef CFG_SAVED
#undef CFG_GLOBAL

#define CFG_COUNT(array_) (sizeof(array_) / sizeof((array_)[0]))

typedef struct CfgEnumEntry {
    CfgType type;
    unsigned int value;
    const char *name;
} CfgEnumEntry;

static const CfgEnumEntry cfg_enum_entries[] = {
    { CFG_COLOR, TDC_COLOR_SYSTEM, "system" },
    { CFG_COLOR, TDC_COLOR_LIGHT, "light" },
    { CFG_COLOR, TDC_COLOR_DARK, "dark" },
    { CFG_SCALER, TDC_SCALER_EWA_LANCZOS_SHARP, "ewa_lanczos_sharp" },
    { CFG_SCALER, TDC_SCALER_LANCZOS_3, "lanczos_3" },
    { CFG_SCALER, TDC_SCALER_BILINEAR, "bilinear" },
    { CFG_SCALER, TDC_SCALER_NEAREST, "nearest" },
    { CFG_PACING, TDC_PACING_SMOOTH, "smooth" },
    { CFG_PACING, TDC_PACING_BALANCED, "balanced" },
    { CFG_PACING, TDC_PACING_MINIMUM, "minimum" },
    { CFG_DEPENDENCY, TDC_DEPENDENCY_DEFAULT, "default" },
    { CFG_DEPENDENCY, TDC_DEPENDENCY_CUSTOM, "custom" },
    { CFG_SOURCE, TDC_SOURCE_CAMERA, "camera" },
    { CFG_SOURCE, TDC_SOURCE_SCREEN, "screen" },
    { CFG_ROTATION, TDC_ROTATION_0, "0" },
    { CFG_ROTATION, TDC_ROTATION_90, "90" },
    { CFG_ROTATION, TDC_ROTATION_180, "180" },
    { CFG_ROTATION, TDC_ROTATION_270, "270" },
    { CFG_FRAMING, TDC_FRAMING_FIT, "fit" },
    { CFG_FRAMING, TDC_FRAMING_FILL, "fill" },
    { CFG_PRESET, TDC_PROFILE_AUTO, "auto" },
    { CFG_PRESET, TDC_PROFILE_720P30, "720p30" },
    { CFG_PRESET, TDC_PROFILE_1080P30, "1080p30" },
    { CFG_PRESET, TDC_PROFILE_1080P60, "1080p60" },
    { CFG_PRESET, TDC_PROFILE_4K30, "4k30" },
    { CFG_PRESET, TDC_PROFILE_CUSTOM, "custom" },
    { CFG_ORIENTATION, TDC_ORIENTATION_AUTO, "auto" },
    { CFG_ORIENTATION, TDC_ORIENTATION_0, "0" },
    { CFG_ORIENTATION, TDC_ORIENTATION_90, "90" },
    { CFG_ORIENTATION, TDC_ORIENTATION_180, "180" },
    { CFG_ORIENTATION, TDC_ORIENTATION_270, "270" },
    { CFG_CODEC, TDC_VIDEO_CODEC_AUTO, "auto" },
    { CFG_CODEC, TDC_VIDEO_CODEC_H264, "h264" },
    { CFG_CODEC, TDC_VIDEO_CODEC_H265, "h265" },
    { CFG_CODEC, TDC_VIDEO_CODEC_AV1, "av1" },
    { CFG_AUDIO, TDC_AUDIO_OFF, "off" },
    { CFG_AUDIO, TDC_AUDIO_PHONE_MIC, "phone_mic" },
    { CFG_CAMERA_KIND, TDC_CAMERA_AUTO, "auto" },
    { CFG_CAMERA_KIND, TDC_CAMERA_LOGICAL, "logical" },
    { CFG_CAMERA_KIND, TDC_CAMERA_PHYSICAL, "physical" }
};

static unsigned int cfg_enum_get(CfgType type, const void *address)
{
    switch (type) {
    case CFG_COLOR:
        return (unsigned int)*(const TdcColorScheme *)address;
    case CFG_SCALER:
        return (unsigned int)*(const TdcScaler *)address;
    case CFG_PACING:
        return (unsigned int)*(const TdcPacing *)address;
    case CFG_DEPENDENCY:
        return (unsigned int)*(const TdcDependencyMode *)address;
    case CFG_SOURCE:
        return (unsigned int)*(const TdcVideoSource *)address;
    case CFG_ROTATION:
        return (unsigned int)*(const TdcRotation *)address;
    case CFG_FRAMING:
        return (unsigned int)*(const TdcFraming *)address;
    case CFG_PRESET:
        return (unsigned int)*(const TdcProfilePreset *)address;
    case CFG_ORIENTATION:
        return (unsigned int)*(const TdcOrientation *)address;
    case CFG_CODEC:
        return (unsigned int)*(const TdcVideoCodec *)address;
    case CFG_AUDIO:
        return (unsigned int)*(const TdcAudioSource *)address;
    case CFG_CAMERA_KIND:
        return (unsigned int)*(const TdcCameraKind *)address;
    default:
        return UINT_MAX;
    }
}

static TdcError cfg_enum_set(CfgType type, void *address, unsigned int value)
{
    switch (type) {
    case CFG_COLOR:
        *(TdcColorScheme *)address = (TdcColorScheme)value;
        break;
    case CFG_SCALER:
        *(TdcScaler *)address = (TdcScaler)value;
        break;
    case CFG_PACING:
        *(TdcPacing *)address = (TdcPacing)value;
        break;
    case CFG_DEPENDENCY:
        *(TdcDependencyMode *)address = (TdcDependencyMode)value;
        break;
    case CFG_SOURCE:
        *(TdcVideoSource *)address = (TdcVideoSource)value;
        break;
    case CFG_ROTATION:
        *(TdcRotation *)address = (TdcRotation)value;
        break;
    case CFG_FRAMING:
        *(TdcFraming *)address = (TdcFraming)value;
        break;
    case CFG_PRESET:
        *(TdcProfilePreset *)address = (TdcProfilePreset)value;
        break;
    case CFG_ORIENTATION:
        *(TdcOrientation *)address = (TdcOrientation)value;
        break;
    case CFG_CODEC:
        *(TdcVideoCodec *)address = (TdcVideoCodec)value;
        break;
    case CFG_AUDIO:
        *(TdcAudioSource *)address = (TdcAudioSource)value;
        break;
    case CFG_CAMERA_KIND:
        *(TdcCameraKind *)address = (TdcCameraKind)value;
        break;
    default:
        return TDC_ERR_INTERNAL;
    }
    return TDC_OK;
}

static const char *cfg_enum_name(CfgType type, unsigned int value)
{
    size_t i;

    for (i = 0; i < CFG_COUNT(cfg_enum_entries); ++i) {
        if (cfg_enum_entries[i].type == type
            && cfg_enum_entries[i].value == value) {
            return cfg_enum_entries[i].name;
        }
    }
    return NULL;
}

static bool cfg_digit(unsigned char c)
{
    return c >= '0' && c <= '9';
}

static int cfg_hex(unsigned char c)
{
    if (cfg_digit(c)) {
        return (int)(c - '0');
    }
    if (c >= 'a' && c <= 'f') {
        return (int)(c - 'a') + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return (int)(c - 'A') + 10;
    }
    return -1;
}

static bool cfg_space(char c)
{
    return c == ' ' || c == '\t';
}

static char *cfg_skip(char *text)
{
    while (cfg_space(*text)) {
        ++text;
    }
    return text;
}

static char *cfg_trim(char *text)
{
    size_t length;

    text = cfg_skip(text);
    length = strlen(text);
    while (length != 0 && cfg_space(text[length - 1])) {
        text[--length] = '\0';
    }
    return text;
}

static TdcError cfg_uint(const char *text, uint32_t *out)
{
    uint32_t value = 0;
    size_t i = 0;
    bool digit_seen = false;

    if (text[i] == '+') {
        ++i;
    }
    if (text[i] == '0' && text[i + 1] != '\0') {
        return TDC_ERR_MALFORMED;
    }
    for (; text[i] != '\0'; ++i) {
        unsigned char c = (unsigned char)text[i];
        uint32_t digit;

        if (c == '_') {
            if (!digit_seen || !cfg_digit((unsigned char)text[i + 1])) {
                return TDC_ERR_MALFORMED;
            }
            digit_seen = false;
            continue;
        }
        if (!cfg_digit(c)) {
            return TDC_ERR_MALFORMED;
        }
        digit = (uint32_t)(c - '0');
        if (value > (UINT32_MAX - digit) / 10u) {
            return TDC_ERR_OUT_OF_RANGE;
        }
        value = value * 10u + digit;
        digit_seen = true;
    }
    if (!digit_seen) {
        return TDC_ERR_MALFORMED;
    }
    *out = value;
    return TDC_OK;
}

/* Obtain the active C-library decimal separator without changing the
 * process locale. TOML always uses a period.
 */
static TdcError cfg_radix(char separator[32], size_t *length)
{
    char sample[32];
    int n = snprintf(sample, sizeof(sample), "%.1f", 1.0);

    if (n < 3 || (size_t)n >= sizeof(sample)
        || sample[0] != '1' || sample[(size_t)n - 1] != '0') {
        return TDC_ERR_INTERNAL;
    }
    *length = (size_t)n - 2;
    memcpy(separator, sample + 1, *length);
    separator[*length] = '\0';
    return TDC_OK;
}

static TdcError cfg_real(const char *text, double *out)
{
    char buffer[256];
    char separator[32];
    size_t separator_length = 0;
    size_t i = 0;
    size_t n = 0;
    bool fraction = false;
    bool exponent = false;
    bool digit_seen = false;
    char *end = NULL;
    double value;
    TdcError error = cfg_radix(separator, &separator_length);

    if (error != TDC_OK) {
        return error;
    }
    if (text[i] == '+' || text[i] == '-') {
        buffer[n++] = text[i++];
    }
    if (text[i] == '0'
        && (cfg_digit((unsigned char)text[i + 1])
            || text[i + 1] == '_')) {
        return TDC_ERR_MALFORMED;
    }

    for (; text[i] != '\0'; ++i) {
        unsigned char c = (unsigned char)text[i];

        if (n >= sizeof(buffer) - 1) {
            return TDC_ERR_CAPACITY;
        }
        if (cfg_digit(c)) {
            buffer[n++] = (char)c;
            digit_seen = true;
        } else if (c == '_') {
            if (!digit_seen || !cfg_digit((unsigned char)text[i + 1])) {
                return TDC_ERR_MALFORMED;
            }
            digit_seen = false;
        } else if (c == '.' && !fraction && !exponent && digit_seen) {
            if (separator_length >= sizeof(buffer) - n) {
                return TDC_ERR_CAPACITY;
            }
            memcpy(buffer + n, separator, separator_length);
            n += separator_length;
            fraction = true;
            digit_seen = false;
        } else if ((c == 'e' || c == 'E') && !exponent && digit_seen) {
            buffer[n++] = (char)c;
            exponent = true;
            digit_seen = false;
            if (text[i + 1] == '+' || text[i + 1] == '-') {
                if (n >= sizeof(buffer) - 1) {
                    return TDC_ERR_CAPACITY;
                }
                buffer[n++] = text[++i];
            }
        } else {
            return TDC_ERR_MALFORMED;
        }
    }
    if (!digit_seen) {
        return TDC_ERR_MALFORMED;
    }

    buffer[n] = '\0';
    errno = 0;
    value = strtod(buffer, &end);
    if (end == buffer || end == NULL || *end != '\0') {
        return TDC_ERR_MALFORMED;
    }
    if (!isfinite(value) || (errno == ERANGE && value == 0.0)) {
        return TDC_ERR_OUT_OF_RANGE;
    }
    *out = value;
    return TDC_OK;
}

static TdcError cfg_codepoint(uint32_t value, char **dest)
{
    unsigned char *out = (unsigned char *)*dest;

    if (value == 0 || value > 0x10ffffu
        || (value >= 0xd800u && value <= 0xdfffu)) {
        return TDC_ERR_INVALID_UTF8;
    }
    if (value < 0x80u) {
        *out++ = (unsigned char)value;
    } else if (value < 0x800u) {
        *out++ = (unsigned char)(0xc0u | (value >> 6));
        *out++ = (unsigned char)(0x80u | (value & 0x3fu));
    } else if (value < 0x10000u) {
        *out++ = (unsigned char)(0xe0u | (value >> 12));
        *out++ = (unsigned char)(0x80u | ((value >> 6) & 0x3fu));
        *out++ = (unsigned char)(0x80u | (value & 0x3fu));
    } else {
        *out++ = (unsigned char)(0xf0u | (value >> 18));
        *out++ = (unsigned char)(0x80u | ((value >> 12) & 0x3fu));
        *out++ = (unsigned char)(0x80u | ((value >> 6) & 0x3fu));
        *out++ = (unsigned char)(0x80u | (value & 0x3fu));
    }
    *dest = (char *)out;
    return TDC_OK;
}

/* Decode in place. Every escape consumes at least as many bytes as its
 * UTF-8 expansion, so the write cursor cannot overtake the read cursor.
 */
static TdcError cfg_quoted(char *text, char **value, char **after)
{
    char quote = *text;
    char *read;
    char *write;
    char *start;

    if (quote != '"' && quote != '\'') {
        return TDC_ERR_MALFORMED;
    }
    read = text + 1;
    start = read;
    write = read;

    while (*read != '\0' && *read != quote) {
        unsigned char c = (unsigned char)*read++;

        if ((c < 0x20u && c != '\t') || c == 0x7fu) {
            return TDC_ERR_MALFORMED;
        }
        if (quote == '\'' || c != '\\') {
            *write++ = (char)c;
            continue;
        }

        if (*read == '\0') {
            return TDC_ERR_TRUNCATED;
        }
        c = (unsigned char)*read++;
        switch (c) {
        case '"':
            *write++ = '"';
            break;
        case '\\':
            *write++ = '\\';
            break;
        case 'b':
            *write++ = '\b';
            break;
        case 't':
            *write++ = '\t';
            break;
        case 'n':
            *write++ = '\n';
            break;
        case 'f':
            *write++ = '\f';
            break;
        case 'r':
            *write++ = '\r';
            break;
        case 'u':
        case 'U': {
            size_t digits = c == 'u' ? 4u : 8u;
            uint32_t code = 0;
            size_t i;
            TdcError error;

            for (i = 0; i < digits; ++i) {
                int digit;

                if (*read == '\0') {
                    return TDC_ERR_TRUNCATED;
                }
                digit = cfg_hex((unsigned char)*read++);
                if (digit < 0) {
                    return TDC_ERR_MALFORMED;
                }
                code = (code << 4) | (uint32_t)digit;
            }
            error = cfg_codepoint(code, &write);
            if (error != TDC_OK) {
                return error;
            }
            break;
        }
        default:
            return TDC_ERR_MALFORMED;
        }
    }
    if (*read != quote) {
        return TDC_ERR_TRUNCATED;
    }
    *after = read + 1;
    *write = '\0';
    *value = start;
    return TDC_OK;
}

static TdcError cfg_scalar_string(char *text, char **value)
{
    char *after = NULL;
    TdcError error = cfg_quoted(text, value, &after);

    if (error != TDC_OK) {
        return error;
    }
    return *cfg_skip(after) == '\0' ? TDC_OK : TDC_ERR_MALFORMED;
}

static bool cfg_name_equal(const char *a, const char *b)
{
    while (*a != '\0' && *b != '\0') {
        unsigned char ac = (unsigned char)*a++;
        unsigned char bc = (unsigned char)*b++;

        if (ac >= 'A' && ac <= 'Z') {
            ac = (unsigned char)(ac + ('a' - 'A'));
        }
        if (bc >= 'A' && bc <= 'Z') {
            bc = (unsigned char)(bc + ('a' - 'A'));
        }
        if (ac == '-') {
            ac = '_';
        }
        if (bc == '-') {
            bc = '_';
        }
        if (ac != bc) {
            return false;
        }
    }
    return *a == '\0' && *b == '\0';
}

static TdcError cfg_parse_enum(CfgType type, char *text, void *address)
{
    char *name = text;
    uint32_t numeric = 0;
    bool quoted = *text == '"' || *text == '\'';
    bool is_numeric = false;
    size_t i;

    if (quoted) {
        TdcError error = cfg_scalar_string(text, &name);

        if (error != TDC_OK) {
            return error;
        }
    } else {
        is_numeric = cfg_uint(text, &numeric) == TDC_OK;
        if (!is_numeric) {
            return TDC_ERR_MALFORMED;
        }
    }

    if (quoted && type == CFG_SCALER && cfg_name_equal(name, "lanczos3")) {
        name = "lanczos_3";
    }
    if (quoted && type == CFG_AUDIO && cfg_name_equal(name, "phone")) {
        name = "phone_mic";
    }
    if (quoted && type == CFG_CODEC && cfg_name_equal(name, "hevc")) {
        name = "h265";
    }

    if (is_numeric && type == CFG_ORIENTATION
        && (numeric == 90u || numeric == 180u || numeric == 270u)) {
        numeric = numeric == 90u ? (uint32_t)TDC_ORIENTATION_90
            : numeric == 180u ? (uint32_t)TDC_ORIENTATION_180
            : (uint32_t)TDC_ORIENTATION_270;
    }
    for (i = 0; i < CFG_COUNT(cfg_enum_entries); ++i) {
        const CfgEnumEntry *entry = &cfg_enum_entries[i];

        if (entry->type == type
            && ((quoted && cfg_name_equal(name, entry->name))
                || (is_numeric && numeric == entry->value))) {
            return cfg_enum_set(type, address, entry->value);
        }
    }
    return TDC_ERR_OUT_OF_RANGE;
}

static TdcError cfg_parse_field(const CfgField *field,
                                void *base,
                                char *value)
{
    void *address = (unsigned char *)base + field->offset;

    switch (field->type) {
    case CFG_BOOL:
        if (strcmp(value, "true") == 0) {
            *(bool *)address = true;
        } else if (strcmp(value, "false") == 0) {
            *(bool *)address = false;
        } else {
            return TDC_ERR_MALFORMED;
        }
        return TDC_OK;
    case CFG_UNSIGNED:
        return cfg_uint(value, (uint32_t *)address);
    case CFG_DOUBLE:
        return cfg_real(value, (double *)address);
    case CFG_STRING: {
        char *decoded = NULL;
        size_t length;
        TdcError error = cfg_scalar_string(value, &decoded);

        if (error != TDC_OK) {
            return error;
        }
        length = strlen(decoded);
        if (length >= field->capacity) {
            return TDC_ERR_CAPACITY;
        }
        memset(address, 0, field->capacity);
        memcpy(address, decoded, length + 1);
        return TDC_OK;
    }
    default:
        return cfg_parse_enum(field->type, value, address);
    }
}

typedef struct CfgReader {
    TdcConfig config;
    TdcConfigReport report;
    CfgTable table;
    size_t device_index;
    size_t line;
    size_t column;
    bool global_seen[CFG_COUNT(cfg_global_fields)];
    bool saved_seen[TDC_MAX_SAVED_DEVICES][CFG_COUNT(cfg_saved_fields)];
    bool tables[CFG_TABLE_COUNT];
    bool device_tables[TDC_MAX_SAVED_DEVICES][4];
    bool schema_seen;
    bool last_flag_seen;
    bool last_value_seen;
    bool adb_mode_seen;
    bool scrcpy_mode_seen;
    bool adb_path_seen;
    bool scrcpy_path_seen;
    bool unknown_seen;
    TdcConfigIssue unknown_issue;
} CfgReader;

static TdcConfigSection cfg_section(CfgTable table)
{
    switch (table) {
    case CFG_GENERAL:
    case CFG_SESSION:
        return TDC_CONFIG_SECTION_SESSION;
    case CFG_APPEARANCE:
        return TDC_CONFIG_SECTION_APPEARANCE;
    case CFG_PREVIEW:
    case CFG_VIDEO:
        return TDC_CONFIG_SECTION_VIDEO;
    case CFG_OUTPUT:
    case CFG_OUTPUTS:
        return TDC_CONFIG_SECTION_OUTPUTS;
    case CFG_DEPENDENCIES:
    case CFG_ADB:
    case CFG_SCRCPY:
        return TDC_CONFIG_SECTION_DEPENDENCIES;
    case CFG_DEVICE:
    case CFG_TRANSFORM:
        return TDC_CONFIG_SECTION_DEVICE;
    case CFG_CAMERA:
        return TDC_CONFIG_SECTION_CAMERA;
    case CFG_SCREEN:
        return TDC_CONFIG_SECTION_SCREEN;
    default:
        return TDC_CONFIG_SECTION_ROOT;
    }
}

static TdcError cfg_reader_error(CfgReader *reader,
                                 TdcError error,
                                 TdcConfigSection section,
                                 TdcSetting setting)
{
    size_t index = SIZE_MAX;

    if (section == TDC_CONFIG_SECTION_DEVICE
        || section == TDC_CONFIG_SECTION_CAMERA
        || section == TDC_CONFIG_SECTION_SCREEN) {
        index = reader->device_index;
    }
    (void)cfg_issue(&reader->report.issue, error, section, setting, index);
    reader->report.issue.line = reader->line;
    reader->report.issue.column = reader->column;
    return error;
}

static void cfg_unknown(CfgReader *reader)
{
    size_t index = SIZE_MAX;

    if (reader->unknown_seen) {
        return;
    }
    if (reader->table == CFG_DEVICE || reader->table == CFG_CAMERA
        || reader->table == CFG_SCREEN || reader->table == CFG_TRANSFORM) {
        index = reader->device_index;
    }
    reader->unknown_seen = true;
    (void)cfg_issue(&reader->unknown_issue, TDC_ERR_UNSUPPORTED,
                    cfg_section(reader->table), TDC_SETTING_NONE, index);
    reader->unknown_issue.line = reader->line;
    reader->unknown_issue.column = reader->column;
}

static TdcError cfg_new_device(CfgReader *reader,
                               const TdcDeviceId *identity)
{
    size_t index = reader->config.device_count;

    if (index >= TDC_MAX_SAVED_DEVICES) {
        return TDC_ERR_CAPACITY;
    }
    if (identity != NULL) {
        size_t existing = 0;
        TdcError error = tdc_config_find_device(&reader->config,
                                               identity, &existing);

        if (error == TDC_OK) {
            return TDC_ERR_AMBIGUOUS;
        }
        if (error != TDC_ERR_NOT_FOUND) {
            return error;
        }
    }
    reader->device_index = index;
    tdc_config_saved_device_defaults(identity, &reader->config.devices[index]);
    ++reader->config.device_count;
    reader->device_tables[index][0] = true;
    if (identity != NULL) {
        reader->saved_seen[index][0] = true;
    }
    return TDC_OK;
}

static TdcError cfg_device_table(CfgReader *reader,
                                 CfgTable table,
                                 size_t index)
{
    size_t slot;

    if (index >= reader->config.device_count) {
        return TDC_ERR_MALFORMED;
    }
    if (table == CFG_CAMERA) {
        slot = 1;
    } else if (table == CFG_SCREEN) {
        slot = 2;
    } else if (table == CFG_TRANSFORM) {
        slot = 3;
    } else {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    if (reader->device_tables[index][slot]) {
        return TDC_ERR_MALFORMED;
    }
    reader->device_tables[index][slot] = true;
    reader->device_index = index;
    reader->table = table;
    return TDC_OK;
}

static CfgTable cfg_device_subtable(const char *name)
{
    if (strcmp(name, "camera") == 0) {
        return CFG_CAMERA;
    }
    if (strcmp(name, "screen") == 0) {
        return CFG_SCREEN;
    }
    if (strcmp(name, "transform") == 0) {
        return CFG_TRANSFORM;
    }
    return CFG_UNKNOWN;
}

static bool cfg_bare_key(const char *text)
{
    size_t i;
    bool component = false;

    if (*text == '\0') {
        return false;
    }
    for (i = 0; text[i] != '\0'; ++i) {
        unsigned char c = (unsigned char)text[i];

        if (c == '.') {
            if (!component) {
                return false;
            }
            component = false;
            continue;
        }
        if (!cfg_digit(c) && !(c >= 'a' && c <= 'z')
            && !(c >= 'A' && c <= 'Z') && c != '_' && c != '-') {
            return false;
        }
        component = true;
    }
    return component;
}

static TdcError cfg_named_device_table(CfgReader *reader, char *name)
{
    TdcDeviceId identity;
    char *decoded = NULL;
    char *after = NULL;
    size_t length;
    size_t index = SIZE_MAX;
    TdcError error;

    memset(&identity, 0, sizeof(identity));
    error = cfg_quoted(name, &decoded, &after);
    if (error != TDC_OK) {
        return error;
    }
    length = strlen(decoded);
    if (length >= sizeof(identity.value)) {
        return TDC_ERR_CAPACITY;
    }
    memcpy(identity.value, decoded, length + 1);
    error = cfg_identity_check(&identity);
    if (error != TDC_OK) {
        return error;
    }
    after = cfg_skip(after);
    if (*after == '\0') {
        reader->table = CFG_DEVICE;
        return cfg_new_device(reader, &identity);
    }
    if (*after != '.') {
        return TDC_ERR_MALFORMED;
    }
    after = cfg_trim(after + 1);
    if (!cfg_bare_key(after)) {
        return TDC_ERR_MALFORMED;
    }

    error = tdc_config_find_device(&reader->config, &identity, &index);
    if (error == TDC_ERR_NOT_FOUND) {
        error = cfg_new_device(reader, &identity);
        if (error == TDC_OK) {
            index = reader->device_index;
        }
    }
    if (error != TDC_OK) {
        return error;
    }
    reader->table = cfg_device_subtable(after);
    if (reader->table == CFG_UNKNOWN) {
        cfg_unknown(reader);
        return TDC_OK;
    }
    return cfg_device_table(reader, reader->table, index);
}

static TdcError cfg_header(CfgReader *reader, char *line)
{
    static const struct {
        const char *name;
        CfgTable table;
    } tables[] = {
        { "general", CFG_GENERAL },
        { "preview", CFG_PREVIEW },
        { "output", CFG_OUTPUT },
        { "dependencies", CFG_DEPENDENCIES },
        { "appearance", CFG_APPEARANCE },
        { "video", CFG_VIDEO },
        { "outputs", CFG_OUTPUTS },
        { "session", CFG_SESSION },
        { "dependencies.adb", CFG_ADB },
        { "dependencies.scrcpy", CFG_SCRCPY }
    };
    size_t length = strlen(line);
    bool array = length >= 2 && line[1] == '[';
    char *name;
    size_t i;

    if (length < (array ? 5u : 3u) || line[length - 1] != ']'
        || (array && line[length - 2] != ']')) {
        return TDC_ERR_TRUNCATED;
    }
    line[length - (array ? 2u : 1u)] = '\0';
    name = cfg_trim(line + (array ? 2u : 1u));
    if (*name == '\0') {
        return TDC_ERR_MALFORMED;
    }

    if (array) {
        if (strcmp(name, "devices") == 0) {
            reader->table = CFG_DEVICE;
            return cfg_new_device(reader, NULL);
        }
        if (!cfg_bare_key(name)) {
            return TDC_ERR_MALFORMED;
        }
        reader->table = CFG_UNKNOWN;
        cfg_unknown(reader);
        return TDC_OK;
    }

    if (strncmp(name, "devices.", 8) == 0) {
        char *sub = cfg_skip(name + 8);
        CfgTable table;

        if (*sub == '"' || *sub == '\'') {
            return cfg_named_device_table(reader, sub);
        }
        if (!cfg_bare_key(sub)) {
            return TDC_ERR_MALFORMED;
        }
        table = cfg_device_subtable(sub);
        if (table == CFG_UNKNOWN) {
            reader->table = CFG_UNKNOWN;
            cfg_unknown(reader);
            return TDC_OK;
        }
        return cfg_device_table(reader, table, reader->device_index);
    }

    if (!cfg_bare_key(name)) {
        return TDC_ERR_MALFORMED;
    }
    for (i = 0; i < CFG_COUNT(tables); ++i) {
        if (strcmp(name, tables[i].name) == 0) {
            CfgTable table = tables[i].table;

            if (reader->tables[table]) {
                return TDC_ERR_MALFORMED;
            }
            reader->tables[table] = true;
            reader->table = table;
            return TDC_OK;
        }
    }
    reader->table = CFG_UNKNOWN;
    cfg_unknown(reader);
    return TDC_OK;
}

static bool cfg_global_allowed(CfgTable table, const CfgField *field)
{
    if (table == field->table) {
        return true;
    }
    switch (table) {
    case CFG_ROOT:
        return field->table == CFG_GENERAL;
    case CFG_GENERAL:
        return field->table == CFG_ROOT;
    case CFG_APPEARANCE:
        return field->section == TDC_CONFIG_SECTION_APPEARANCE;
    case CFG_VIDEO:
        return field->section == TDC_CONFIG_SECTION_VIDEO;
    case CFG_OUTPUTS:
        return field->section == TDC_CONFIG_SECTION_OUTPUTS;
    case CFG_SESSION:
        return field->section == TDC_CONFIG_SECTION_SESSION;
    case CFG_ADB:
        return field->setting == TDC_SETTING_ADB_OVERRIDE;
    case CFG_SCRCPY:
        return field->setting == TDC_SETTING_SCRCPY_OVERRIDE;
    default:
        return false;
    }
}

static const char *cfg_global_alias(CfgTable table, const char *key)
{
    if (table == CFG_PREVIEW && strcmp(key, "scaler") == 0) {
        return "preview_scaler";
    }
    if (table == CFG_OUTPUT) {
        if (strcmp(key, "scaler") == 0) {
            return "output_scaler";
        }
        if (strcmp(key, "width") == 0) {
            return "preferred_width";
        }
        if (strcmp(key, "height") == 0) {
            return "preferred_height";
        }
        if (strcmp(key, "fps") == 0) {
            return "preferred_fps";
        }
        if (strcmp(key, "presentation_pacing") == 0) {
            return "pacing";
        }
    }
    if (table == CFG_DEPENDENCIES) {
        if (strcmp(key, "adb") == 0 || strcmp(key, "adb.path") == 0) {
            return "adb_path";
        }
        if (strcmp(key, "scrcpy") == 0
            || strcmp(key, "scrcpy.path") == 0) {
            return "scrcpy_path";
        }
        if (strcmp(key, "adb.mode") == 0) {
            return "adb_mode";
        }
        if (strcmp(key, "scrcpy.mode") == 0) {
            return "scrcpy_mode";
        }
    }
    if (table == CFG_ADB || table == CFG_SCRCPY) {
        if (strcmp(key, "mode") == 0) {
            return table == CFG_ADB ? "adb_mode" : "scrcpy_mode";
        }
        if (strcmp(key, "path") == 0) {
            return table == CFG_ADB ? "adb_path" : "scrcpy_path";
        }
    }
    if (strcmp(key, "last_device") == 0) {
        return "last_selected_device";
    }
    return key;
}

static const char *cfg_saved_alias(CfgTable *table, const char *key)
{
    if (*table == CFG_DEVICE) {
        if (strcmp(key, "id") == 0 || strcmp(key, "device_id") == 0) {
            return "identity";
        }
        if (strcmp(key, "video_source") == 0
            || strcmp(key, "last_source") == 0) {
            return "last_kind";
        }
        if (strncmp(key, "transform.", 10) == 0) {
            key += 10;
        } else if (strncmp(key, "camera.", 7) == 0) {
            *table = CFG_CAMERA;
            key += 7;
        } else if (strncmp(key, "screen.", 7) == 0) {
            *table = CFG_SCREEN;
            key += 7;
        } else if (strcmp(key, "camera_id") == 0
                   || strcmp(key, "camera_kind") == 0
                   || strcmp(key, "physical_id") == 0
                   || strcmp(key, "hardware_zoom") == 0) {
            *table = CFG_CAMERA;
        } else if (strcmp(key, "display_id") == 0) {
            *table = CFG_SCREEN;
        } else if (strncmp(key, "camera_", 7) == 0) {
            *table = CFG_CAMERA;
            key += 7;
        } else if (strncmp(key, "screen_", 7) == 0) {
            *table = CFG_SCREEN;
            key += 7;
        }
    } else if (*table == CFG_TRANSFORM) {
        if (strcmp(key, "rotation") == 0 || strcmp(key, "framing") == 0
            || strcmp(key, "mirror") == 0) {
            *table = CFG_DEVICE;
        }
    }

    if (*table == CFG_CAMERA || *table == CFG_SCREEN) {
        if (strcmp(key, "size.width") == 0 || strcmp(key, "size_width") == 0) {
            return "width";
        }
        if (strcmp(key, "size.height") == 0
            || strcmp(key, "size_height") == 0) {
            return "height";
        }
        if (strcmp(key, "bitrate") == 0) {
            return "bitrate_bps";
        }
        if (strcmp(key, "audio") == 0) {
            return "audio_source";
        }
    }
    if (*table == CFG_CAMERA && strcmp(key, "kind") == 0) {
        return "camera_kind";
    }
    return key;
}

/* Unknown values are checked for complete, balanced syntax. Their source
 * text cannot be retained by TdcConfig, so the report protects the source
 * document against an inadvertent lossy rewrite.
 */
static TdcError cfg_unknown_value(char *value)
{
    char stack[64];
    size_t depth = 0;
    char *p = value;

    if (*p == '\0') {
        return TDC_ERR_TRUNCATED;
    }
    if (*p == '"' || *p == '\'') {
        char *decoded = NULL;

        return cfg_scalar_string(p, &decoded);
    }
    if (*p != '[' && *p != '{') {
        bool digit = false;

        if (strcmp(p, "true") == 0 || strcmp(p, "false") == 0
            || strcmp(p, "inf") == 0 || strcmp(p, "+inf") == 0
            || strcmp(p, "-inf") == 0 || strcmp(p, "nan") == 0
            || strcmp(p, "+nan") == 0 || strcmp(p, "-nan") == 0) {
            return TDC_OK;
        }
        for (; *p != '\0'; ++p) {
            unsigned char c = (unsigned char)*p;

            if (cfg_digit(c)) {
                digit = true;
            } else if (strchr("+-_.:eETZtzxobABCDEFabcdef ", (int)c)
                       == NULL) {
                return TDC_ERR_MALFORMED;
            }
        }
        return digit ? TDC_OK : TDC_ERR_MALFORMED;
    }

    while (*p != '\0') {
        if (*p == '"' || *p == '\'') {
            char *decoded = NULL;
            char *after = NULL;
            TdcError error = cfg_quoted(p, &decoded, &after);

            if (error != TDC_OK) {
                return error;
            }
            p = after;
            continue;
        }
        if (*p == '[' || *p == '{') {
            if (depth >= sizeof(stack)) {
                return TDC_ERR_CAPACITY;
            }
            stack[depth++] = *p == '[' ? ']' : '}';
        } else if (*p == ']' || *p == '}') {
            if (depth == 0 || stack[depth - 1] != *p) {
                return TDC_ERR_MALFORMED;
            }
            --depth;
            if (depth == 0) {
                return *cfg_skip(p + 1) == '\0'
                    ? TDC_OK : TDC_ERR_MALFORMED;
            }
        }
        ++p;
    }
    return TDC_ERR_TRUNCATED;
}

static TdcError cfg_assignment(CfgReader *reader, char *key, char *value)
{
    CfgTable table = reader->table;
    const CfgField *field = NULL;
    const char *canonical;
    bool *seen = NULL;
    void *base = NULL;
    size_t i;
    TdcError error;

    if (table == CFG_DEVICE || table == CFG_CAMERA
        || table == CFG_SCREEN || table == CFG_TRANSFORM) {
        if (reader->device_index >= reader->config.device_count) {
            return TDC_ERR_MALFORMED;
        }
        canonical = cfg_saved_alias(&table, key);
        for (i = 0; i < CFG_COUNT(cfg_saved_fields); ++i) {
            if (cfg_saved_fields[i].table == table
                && strcmp(cfg_saved_fields[i].key, canonical) == 0) {
                field = &cfg_saved_fields[i];
                seen = &reader->saved_seen[reader->device_index][i];
                base = &reader->config.devices[reader->device_index];
                break;
            }
        }
    } else {
        canonical = cfg_global_alias(table, key);
        for (i = 0; i < CFG_COUNT(cfg_global_fields); ++i) {
            if (cfg_global_allowed(table, &cfg_global_fields[i])
                && strcmp(cfg_global_fields[i].key, canonical) == 0) {
                field = &cfg_global_fields[i];
                seen = &reader->global_seen[i];
                base = &reader->config;
                break;
            }
        }
    }

    if (field == NULL) {
        error = cfg_unknown_value(value);
        if (error == TDC_OK) {
            cfg_unknown(reader);
        }
        return error;
    }
    if (*seen) {
        return cfg_reader_error(reader, TDC_ERR_MALFORMED,
                                field->section, field->setting);
    }
    error = cfg_parse_field(field, base, value);
    if (error != TDC_OK) {
        return cfg_reader_error(reader, error, field->section, field->setting);
    }
    *seen = true;

    if (field->table == CFG_ROOT) {
        reader->schema_seen = true;
        reader->report.source_schema_version = reader->config.schema_version;
        if (reader->config.schema_version > TDC_CONFIG_SCHEMA_VERSION) {
            return cfg_reader_error(reader, TDC_ERR_CONFIG_FUTURE,
                                    TDC_CONFIG_SECTION_ROOT,
                                    TDC_SETTING_NONE);
        }
    } else if (field->table == CFG_GENERAL) {
        if (strcmp(field->key, "has_last_selected_device") == 0) {
            reader->last_flag_seen = true;
        } else if (strcmp(field->key, "last_selected_device") == 0) {
            reader->last_value_seen = true;
        }
    } else if (field->table == CFG_DEPENDENCIES) {
        if (strcmp(field->key, "adb_mode") == 0) {
            reader->adb_mode_seen = true;
        } else if (strcmp(field->key, "scrcpy_mode") == 0) {
            reader->scrcpy_mode_seen = true;
        } else if (strcmp(field->key, "adb_path") == 0) {
            reader->adb_path_seen = true;
        } else if (strcmp(field->key, "scrcpy_path") == 0) {
            reader->scrcpy_path_seen = true;
        }
    }
    return TDC_OK;
}

static TdcError cfg_line(CfgReader *reader, char *line)
{
    char *p;
    char *equals = NULL;
    char quote = '\0';
    char *key;
    char *value;

    for (p = line; *p != '\0'; ++p) {
        unsigned char c = (unsigned char)*p;

        if ((c < 0x20u && c != '\t') || c == 0x7fu) {
            reader->column = (size_t)(p - line) + 1;
            return TDC_ERR_MALFORMED;
        }
        if (quote != '\0') {
            if (*p == '\\' && quote == '"') {
                if (p[1] == '\0') {
                    return TDC_ERR_TRUNCATED;
                }
                ++p;
            } else if (*p == quote) {
                quote = '\0';
            }
            continue;
        }
        if (*p == '#' ) {
            *p = '\0';
            break;
        }
        if (*p == '"' || *p == '\'') {
            quote = *p;
        } else if (*p == '=' && equals == NULL) {
            equals = p;
        }
    }
    if (quote != '\0') {
        reader->column = (size_t)(p - line) + 1;
        return TDC_ERR_TRUNCATED;
    }

    key = cfg_trim(line);
    reader->column = (size_t)(key - line) + 1;
    if (*key == '\0') {
        return TDC_OK;
    }
    if (*key == '[') {
        return cfg_header(reader, key);
    }
    if (equals == NULL || equals < key) {
        return TDC_ERR_MALFORMED;
    }
    *equals = '\0';
    key = cfg_trim(key);
    if (*key == '"' || *key == '\'') {
        char *decoded = NULL;
        TdcError error = cfg_scalar_string(key, &decoded);

        if (error != TDC_OK) {
            return error;
        }
        key = decoded;
    } else if (!cfg_bare_key(key)) {
        return TDC_ERR_MALFORMED;
    }

    value = cfg_trim(equals + 1);
    reader->column = (size_t)(value - line) + 1;
    if (*value == '\0') {
        return TDC_ERR_TRUNCATED;
    }
    return cfg_assignment(reader, key, value);
}

static TdcError cfg_read_lines(CfgReader *reader, char *buffer, size_t length)
{
    size_t start = 0;

    if (length >= 3 && (unsigned char)buffer[0] == 0xefu
        && (unsigned char)buffer[1] == 0xbbu
        && (unsigned char)buffer[2] == 0xbfu) {
        start = 3;
    }
    while (start < length) {
        size_t end = start;
        size_t next;
        TdcError error;

        ++reader->line;
        reader->column = 1;
        while (end < length && buffer[end] != '\n'
               && buffer[end] != '\r') {
            ++end;
        }
        next = end;
        if (end < length) {
            if (buffer[end] == '\r') {
                if (end + 1 >= length || buffer[end + 1] != '\n') {
                    reader->column = end - start + 1;
                    return TDC_ERR_MALFORMED;
                }
                next = end + 2;
            } else {
                next = end + 1;
            }
            buffer[end] = '\0';
        }
        error = cfg_line(reader, buffer + start);
        if (error != TDC_OK) {
            return error;
        }
        start = next;
    }
    return TDC_OK;
}

static TdcError cfg_finish_read(CfgReader *reader,
                                bool migrating,
                                uint32_t source_schema_version)
{
    TdcConfig *config = &reader->config;
    TdcError error;
    size_t i;

    if (!reader->schema_seen) {
        return cfg_reader_error(reader, TDC_ERR_CONFIG_CORRUPT,
                                TDC_CONFIG_SECTION_ROOT, TDC_SETTING_NONE);
    }
    if (migrating
        && reader->report.source_schema_version != source_schema_version) {
        return cfg_reader_error(reader, TDC_ERR_CONFIG_MIGRATION,
                                TDC_CONFIG_SECTION_ROOT, TDC_SETTING_NONE);
    }
    if (config->schema_version > TDC_CONFIG_SCHEMA_VERSION) {
        return cfg_reader_error(reader, TDC_ERR_CONFIG_FUTURE,
                                TDC_CONFIG_SECTION_ROOT, TDC_SETTING_NONE);
    }
    if (config->schema_version != TDC_CONFIG_SCHEMA_VERSION
        && config->schema_version != 0u) {
        return cfg_reader_error(reader, TDC_ERR_CONFIG_MIGRATION,
                                TDC_CONFIG_SECTION_ROOT, TDC_SETTING_NONE);
    }
    if (reader->last_value_seen && !reader->last_flag_seen) {
        config->has_last_selected_device =
            config->last_selected_device.value[0] != '\0';
    }
    if (reader->last_flag_seen && config->has_last_selected_device
        && !reader->last_value_seen) {
        return cfg_reader_error(reader, TDC_ERR_CONFIG_CORRUPT,
                                TDC_CONFIG_SECTION_SESSION,
                                TDC_SETTING_DEVICE);
    }
    if (!config->has_last_selected_device) {
        memset(&config->last_selected_device, 0,
               sizeof(config->last_selected_device));
    }
    if (reader->adb_path_seen && !reader->adb_mode_seen
        && config->dependencies.adb.path[0] != '\0') {
        config->dependencies.adb.mode = TDC_DEPENDENCY_CUSTOM;
    }
    if (reader->scrcpy_path_seen && !reader->scrcpy_mode_seen
        && config->dependencies.scrcpy.path[0] != '\0') {
        config->dependencies.scrcpy.mode = TDC_DEPENDENCY_CUSTOM;
    }

    for (i = 0; i < config->device_count; ++i) {
        if (!reader->saved_seen[i][0]) {
            reader->device_index = i;
            return cfg_reader_error(reader, TDC_ERR_CONFIG_CORRUPT,
                                    TDC_CONFIG_SECTION_DEVICE,
                                    TDC_SETTING_DEVICE);
        }
    }

    /* Version zero used the same persistent fields with optional paths,
     * source-specific tables and earlier key spellings. Missing fields
     * have already received current defaults.
     */
    config->schema_version = TDC_CONFIG_SCHEMA_VERSION;
    error = tdc_config_validate(config, &reader->report.issue);
    if (error != TDC_OK) {
        reader->report.issue.line = reader->line;
        reader->report.issue.column = reader->column;
        return error;
    }
    reader->report.backup_required =
        reader->report.source_schema_version < TDC_CONFIG_SCHEMA_VERSION;
    reader->report.status = reader->report.backup_required
        ? TDC_CONFIG_MIGRATED : TDC_CONFIG_LOADED;
    reader->report.write_protected = reader->unknown_seen;
    if (reader->unknown_seen) {
        reader->report.issue = reader->unknown_issue;
    }
    return TDC_OK;
}

static TdcError cfg_decode(const char *text,
                           size_t length,
                           bool migrating,
                           uint32_t source_schema_version,
                           TdcConfig *out_config,
                           TdcConfigReport *out_report)
{
    CfgReader reader;
    char *buffer = NULL;
    TdcError error = TDC_OK;

    if (out_report != NULL) {
        memset(out_report, 0, sizeof(*out_report));
        out_report->status = TDC_CONFIG_CORRUPT;
        out_report->write_protected = true;
    }
    if (text == NULL || out_config == NULL || out_report == NULL) {
        if (out_report != NULL) {
            out_report->issue.error = TDC_ERR_INVALID_ARGUMENT;
        }
        return TDC_ERR_INVALID_ARGUMENT;
    }

    memset(&reader, 0, sizeof(reader));
    tdc_config_defaults(&reader.config);
    reader.table = CFG_ROOT;
    reader.device_index = SIZE_MAX;
    reader.column = 1;
    reader.report.status = TDC_CONFIG_CORRUPT;
    reader.report.write_protected = true;
    if (migrating) {
        reader.report.source_schema_version = source_schema_version;
    }

    if (migrating && source_schema_version > TDC_CONFIG_SCHEMA_VERSION) {
        error = TDC_ERR_CONFIG_FUTURE;
    } else if (length > TDC_CONFIG_TOML_MAX) {
        error = TDC_ERR_CAPACITY;
    } else if (length == 0 || memchr(text, '\0', length) != NULL) {
        error = TDC_ERR_CONFIG_CORRUPT;
    } else if (!cfg_utf8(text, length)) {
        error = TDC_ERR_INVALID_UTF8;
    } else {
        buffer = malloc(length + 1);
        if (buffer == NULL) {
            error = TDC_ERR_NO_MEMORY;
        } else {
            memcpy(buffer, text, length);
            buffer[length] = '\0';
            error = cfg_read_lines(&reader, buffer, length);
            if (error == TDC_OK) {
                error = cfg_finish_read(&reader, migrating,
                                        source_schema_version);
            }
        }
    }
    free(buffer);

    if (error != TDC_OK) {
        if (reader.report.issue.error == TDC_OK) {
            (void)cfg_reader_error(&reader, error, cfg_section(reader.table),
                                   TDC_SETTING_NONE);
        }
        reader.report.write_protected = true;
        reader.report.backup_required = false;
        if (error == TDC_ERR_CONFIG_FUTURE) {
            reader.report.status = TDC_CONFIG_FUTURE_VERSION;
        } else if (error == TDC_ERR_CONFIG_MIGRATION) {
            reader.report.status = TDC_CONFIG_UNSUPPORTED_VERSION;
        } else if (error == TDC_ERR_NO_MEMORY) {
            reader.report.status = TDC_CONFIG_READ_FAILED;
        } else {
            reader.report.status = TDC_CONFIG_CORRUPT;
        }
        *out_report = reader.report;
        if (error == TDC_ERR_CONFIG_FUTURE
            || error == TDC_ERR_CONFIG_MIGRATION
            || error == TDC_ERR_NO_MEMORY
            || error == TDC_ERR_CAPACITY
            || error == TDC_ERR_INVALID_UTF8) {
            return error;
        }
        return TDC_ERR_CONFIG_CORRUPT;
    }

    *out_config = reader.config;
    *out_report = reader.report;
    return TDC_OK;
}

TdcError tdc_config_decode_toml(const char text[],
                                size_t length,
                                TdcConfig *out_config,
                                TdcConfigReport *out_report)
{
    return cfg_decode(text, length, false, 0, out_config, out_report);
}

TdcError tdc_config_migrate(uint32_t source_schema_version,
                            const char text[],
                            size_t length,
                            TdcConfig *out_config,
                            TdcConfigReport *out_report)
{
    return cfg_decode(text, length, true, source_schema_version,
                      out_config, out_report);
}

bool tdc_config_can_save(const TdcConfigReport *report,
                         bool migration_backup_complete)
{
    if (report == NULL || report->write_protected
        || report->source_schema_version > TDC_CONFIG_SCHEMA_VERSION) {
        return false;
    }
    if ((report->backup_required || report->status == TDC_CONFIG_MIGRATED)
        && !migration_backup_complete) {
        return false;
    }

    switch (report->status) {
    case TDC_CONFIG_MISSING:
        return true;
    case TDC_CONFIG_LOADED:
        return report->source_schema_version == TDC_CONFIG_SCHEMA_VERSION;
    case TDC_CONFIG_MIGRATED:
        return report->source_schema_version < TDC_CONFIG_SCHEMA_VERSION;
    case TDC_CONFIG_NOT_LOADED:
    case TDC_CONFIG_CORRUPT:
    case TDC_CONFIG_FUTURE_VERSION:
    case TDC_CONFIG_UNSUPPORTED_VERSION:
    case TDC_CONFIG_READ_FAILED:
    default:
        return false;
    }
}

typedef struct CfgWriter {
    char *data;
    size_t capacity;
    size_t length;
    TdcError error;
} CfgWriter;

static void cfg_write_bytes(CfgWriter *writer, const char *bytes, size_t length)
{
    if (writer->error != TDC_OK) {
        return;
    }
    if (writer->length > TDC_CONFIG_TOML_MAX
        || length > TDC_CONFIG_TOML_MAX - writer->length) {
        writer->error = TDC_ERR_CAPACITY;
        return;
    }
    if (writer->data != NULL) {
        if (writer->length >= writer->capacity
            || length >= writer->capacity - writer->length) {
            writer->error = TDC_ERR_TRUNCATED;
            return;
        }
        memcpy(writer->data + writer->length, bytes, length);
    }
    writer->length += length;
}

static void cfg_write_text(CfgWriter *writer, const char *text)
{
    cfg_write_bytes(writer, text, strlen(text));
}

static void cfg_write_string(CfgWriter *writer, const char *text)
{
    static const char hex[] = "0123456789abcdef";
    const unsigned char *p = (const unsigned char *)text;

    cfg_write_text(writer, "\"");
    while (*p != '\0' && writer->error == TDC_OK) {
        unsigned char c = *p++;

        switch (c) {
        case '"':
            cfg_write_text(writer, "\\\"");
            break;
        case '\\':
            cfg_write_text(writer, "\\\\");
            break;
        case '\b':
            cfg_write_text(writer, "\\b");
            break;
        case '\t':
            cfg_write_text(writer, "\\t");
            break;
        case '\n':
            cfg_write_text(writer, "\\n");
            break;
        case '\f':
            cfg_write_text(writer, "\\f");
            break;
        case '\r':
            cfg_write_text(writer, "\\r");
            break;
        default:
            if (c < 0x20u || c == 0x7fu) {
                char escape[6] = {
                    '\\', 'u', '0', '0', hex[c >> 4], hex[c & 15u]
                };

                cfg_write_bytes(writer, escape, sizeof(escape));
            } else {
                char byte = (char)c;

                cfg_write_bytes(writer, &byte, 1);
            }
            break;
        }
    }
    cfg_write_text(writer, "\"");
}

static void cfg_write_uint(CfgWriter *writer, uint32_t value)
{
    char digits[10];
    size_t position = sizeof(digits);

    do {
        --position;
        digits[position] = (char)('0' + (value % 10u));
        value /= 10u;
    } while (value != 0);

    cfg_write_bytes(writer, digits + position, sizeof(digits) - position);
}

static void cfg_write_real(CfgWriter *writer, double value)
{
    char number[128];
    char separator[32];
    size_t separator_length = 0;
    const char *radix;
    int n;
    TdcError error;

    if (!isfinite(value)) {
        writer->error = TDC_ERR_OUT_OF_RANGE;
        return;
    }
    error = cfg_radix(separator, &separator_length);
    if (error != TDC_OK) {
        writer->error = error;
        return;
    }

    n = snprintf(number, sizeof(number), "%.*g", DBL_DECIMAL_DIG, value);
    if (n < 0 || (size_t)n >= sizeof(number)) {
        writer->error = TDC_ERR_INTERNAL;
        return;
    }
    radix = strstr(number, separator);
    if (radix != NULL) {
        cfg_write_bytes(writer, number, (size_t)(radix - number));
        cfg_write_text(writer, ".");
        cfg_write_text(writer, radix + separator_length);
    } else {
        cfg_write_text(writer, number);
        if (strchr(number, 'e') == NULL && strchr(number, 'E') == NULL) {
            cfg_write_text(writer, ".0");
        }
    }
}

static void cfg_write_field(CfgWriter *writer,
                            const CfgField *field,
                            const void *base)
{
    const void *address = (const unsigned char *)base + field->offset;

    cfg_write_text(writer, field->key);
    cfg_write_text(writer, " = ");

    switch (field->type) {
    case CFG_BOOL:
        cfg_write_text(writer, *(const bool *)address ? "true" : "false");
        break;
    case CFG_UNSIGNED:
        cfg_write_uint(writer, *(const uint32_t *)address);
        break;
    case CFG_DOUBLE:
        cfg_write_real(writer, *(const double *)address);
        break;
    case CFG_STRING:
        cfg_write_string(writer, (const char *)address);
        break;
    default: {
        unsigned int value = cfg_enum_get(field->type, address);
        const char *name = cfg_enum_name(field->type, value);

        if (name == NULL) {
            writer->error = TDC_ERR_OUT_OF_RANGE;
            return;
        }
        if (field->type == CFG_ROTATION) {
            cfg_write_text(writer, name);
        } else {
            cfg_write_string(writer, name);
        }
        break;
    }
    }
    cfg_write_text(writer, "\n");
}

static void cfg_write_document(CfgWriter *writer, const TdcConfig *config)
{
    static const struct {
        CfgTable table;
        const char *heading;
    } global_tables[] = {
        { CFG_ROOT, "" },
        { CFG_GENERAL, "\n[general]\n" },
        { CFG_PREVIEW, "\n[preview]\n" },
        { CFG_OUTPUT, "\n[output]\n" },
        { CFG_DEPENDENCIES, "\n[dependencies]\n" }
    };
    static const struct {
        CfgTable table;
        const char *heading;
    } saved_tables[] = {
        { CFG_DEVICE, "\n[[devices]]\n" },
        { CFG_CAMERA, "\n[devices.camera]\n" },
        { CFG_SCREEN, "\n[devices.screen]\n" }
    };
    size_t i;
    size_t j;
    size_t k;

    for (i = 0; i < CFG_COUNT(global_tables); ++i) {
        cfg_write_text(writer, global_tables[i].heading);
        for (j = 0; j < CFG_COUNT(cfg_global_fields); ++j) {
            const CfgField *field = &cfg_global_fields[j];

            if (field->table != global_tables[i].table) {
                continue;
            }
            if (!config->has_last_selected_device
                && strcmp(field->key, "last_selected_device") == 0) {
                continue;
            }
            cfg_write_field(writer, field, config);
            if (writer->error != TDC_OK) {
                return;
            }
        }
    }

    for (i = 0; i < config->device_count; ++i) {
        const TdcSavedDevice *device = &config->devices[i];

        for (j = 0; j < CFG_COUNT(saved_tables); ++j) {
            cfg_write_text(writer, saved_tables[j].heading);
            for (k = 0; k < CFG_COUNT(cfg_saved_fields); ++k) {
                const CfgField *field = &cfg_saved_fields[k];

                if (field->table == saved_tables[j].table) {
                    cfg_write_field(writer, field, device);
                    if (writer->error != TDC_OK) {
                        return;
                    }
                }
            }
        }
    }
}

TdcError tdc_config_encode_toml(const TdcConfig *config,
                                char output[],
                                size_t capacity,
                                size_t *out_length)
{
    CfgWriter writer;
    TdcError error;
    size_t required;
    char *temporary;

    if (config == NULL || output == NULL || out_length == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    error = tdc_config_validate(config, NULL);
    if (error != TDC_OK) {
        return error;
    }

    memset(&writer, 0, sizeof(writer));
    cfg_write_document(&writer, config);
    if (writer.error != TDC_OK) {
        return writer.error;
    }
    required = writer.length;
    if (capacity <= required) {
        return TDC_ERR_TRUNCATED;
    }

    temporary = malloc(required + 1);
    if (temporary == NULL) {
        return TDC_ERR_NO_MEMORY;
    }
    memset(&writer, 0, sizeof(writer));
    writer.data = temporary;
    writer.capacity = required + 1;
    cfg_write_document(&writer, config);
    if (writer.error != TDC_OK || writer.length != required) {
        error = writer.error != TDC_OK ? writer.error : TDC_ERR_INTERNAL;
        free(temporary);
        return error;
    }

    temporary[required] = '\0';
    memcpy(output, temporary, required + 1);
    free(temporary);
    *out_length = required;
    return TDC_OK;
}

#undef CFG_COUNT
