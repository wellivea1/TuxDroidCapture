#ifndef TDC_CONFIG_H
#define TDC_CONFIG_H

#include "tdc/types.h"
#include "tdc/profiles.h"
#include "tdc/composition.h"

#define TDC_CONFIG_SCHEMA_VERSION 1u
#define TDC_CONFIG_TOML_MAX  524288u

#define TDC_CONFIG_DEFAULT_WIDTH   1280u
#define TDC_CONFIG_DEFAULT_HEIGHT   720u
#define TDC_CONFIG_DEFAULT_FPS       30u

#define TDC_CONFIG_WIDTH_MIN         16u
#define TDC_CONFIG_WIDTH_MAX      16384u
#define TDC_CONFIG_HEIGHT_MIN        16u
#define TDC_CONFIG_HEIGHT_MAX     16384u
#define TDC_CONFIG_FPS_MIN            1u
#define TDC_CONFIG_FPS_MAX          240u

typedef enum TdcColorScheme {
    TDC_COLOR_SYSTEM = 0,
    TDC_COLOR_LIGHT,
    TDC_COLOR_DARK
} TdcColorScheme;

typedef enum TdcDependencyMode {
    TDC_DEPENDENCY_DEFAULT = 0,
    TDC_DEPENDENCY_CUSTOM
} TdcDependencyMode;

typedef struct TdcDependencyOverride {
    TdcDependencyMode mode;
    char path[TDC_PATH_MAX];
} TdcDependencyOverride;

typedef struct TdcDependenciesConfig {
    TdcDependencyOverride adb;
    TdcDependencyOverride scrcpy;
} TdcDependenciesConfig;

typedef struct TdcAppearanceConfig {
    TdcColorScheme color_scheme;
} TdcAppearanceConfig;

typedef struct TdcVideoConfig {
    TdcScaler preview_scaler;
    TdcScaler output_scaler;
    uint32_t preferred_width;
    uint32_t preferred_height;
    uint32_t preferred_fps;
    TdcPacing pacing;
} TdcVideoConfig;

typedef struct TdcOutputsConfig {
    bool v4l2_enabled;
    char v4l2_device[TDC_V4L2_DEVICE_MAX];
} TdcOutputsConfig;

typedef struct TdcSessionConfig {
    bool auto_select;
    bool select_after_connect;
    bool bounded_reconnect;
} TdcSessionConfig;

/* Saved identities are verified device identities. Transport IDs and
 * discovery endpoints are runtime data and must never be persisted.
 */
typedef struct TdcSavedDevice {
    TdcDeviceId identity;
    TdcVideoSource last_kind;
    TdcCaptureProfile camera;
    TdcCaptureProfile screen;
    TdcTransform transform;
} TdcSavedDevice;

/* Only persistent preferences belong here. Mute, hidden preview,
 * digital zoom, pan, pairing credentials and active sessions are absent.
 */
typedef struct TdcConfig {
    uint32_t schema_version;
    TdcAppearanceConfig appearance;
    TdcVideoConfig video;
    TdcOutputsConfig outputs;
    TdcDependenciesConfig dependencies;
    TdcSessionConfig session;
    bool has_last_selected_device;
    TdcDeviceId last_selected_device;
    size_t device_count;
    TdcSavedDevice devices[TDC_MAX_SAVED_DEVICES];
} TdcConfig;

typedef enum TdcConfigLoadStatus {
    TDC_CONFIG_NOT_LOADED = 0,
    TDC_CONFIG_MISSING,
    TDC_CONFIG_LOADED,
    TDC_CONFIG_MIGRATED,
    TDC_CONFIG_CORRUPT,
    TDC_CONFIG_FUTURE_VERSION,
    TDC_CONFIG_UNSUPPORTED_VERSION,
    TDC_CONFIG_READ_FAILED
} TdcConfigLoadStatus;

typedef enum TdcConfigSection {
    TDC_CONFIG_SECTION_ROOT = 0,
    TDC_CONFIG_SECTION_APPEARANCE,
    TDC_CONFIG_SECTION_VIDEO,
    TDC_CONFIG_SECTION_OUTPUTS,
    TDC_CONFIG_SECTION_DEPENDENCIES,
    TDC_CONFIG_SECTION_SESSION,
    TDC_CONFIG_SECTION_DEVICE,
    TDC_CONFIG_SECTION_CAMERA,
    TDC_CONFIG_SECTION_SCREEN
} TdcConfigSection;

typedef struct TdcConfigIssue {
    TdcError error;
    TdcConfigSection section;
    TdcSetting setting;
    size_t line;
    size_t column;
    bool has_device_index;
    size_t device_index;
} TdcConfigIssue;

typedef struct TdcConfigReport {
    TdcConfigLoadStatus status;
    uint32_t source_schema_version;
    bool backup_required;
    bool write_protected;
    TdcConfigIssue issue;
} TdcConfigReport;

/* Pure schema functions perform no filesystem access. Missing files use
 * defaults. Corrupt, unreadable and future schemas remain write-protected.
 * A migrated document needs a versioned backup before replacement.
 */
void tdc_config_defaults(TdcConfig *out_config);

void tdc_config_saved_device_defaults(const TdcDeviceId *identity,
                                       TdcSavedDevice *out_device);

TdcError tdc_config_validate(const TdcConfig *config,
                             TdcConfigIssue *out_issue);

TdcError tdc_config_validate_dependencies(
    const TdcDependenciesConfig *dependencies,
    TdcConfigIssue *out_issue);

TdcError tdc_config_find_device(const TdcConfig *config,
                                const TdcDeviceId *identity,
                                size_t *out_index);

TdcError tdc_config_set_device(TdcConfig *config,
                               const TdcSavedDevice *device);

TdcError tdc_config_start_options(const TdcConfig *config,
                                  TdcStartOptions *out_options);

/* Text lengths exclude NUL. Encoded output is NUL-terminated on success.
 * Decode and migration reject incomplete input and duplicate identities.
 * Outputs are committed only after successful validation.
 */
TdcError tdc_config_decode_toml(const char text[],
                                size_t length,
                                TdcConfig *out_config,
                                TdcConfigReport *out_report);

TdcError tdc_config_encode_toml(const TdcConfig *config,
                                char output[],
                                size_t capacity,
                                size_t *out_length);

TdcError tdc_config_migrate(uint32_t source_schema_version,
                            const char text[],
                            size_t length,
                            TdcConfig *out_config,
                            TdcConfigReport *out_report);

bool tdc_config_can_save(const TdcConfigReport *report,
                         bool migration_backup_complete);

#endif
