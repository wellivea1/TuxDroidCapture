#ifndef TDC_COMMANDS_H
#define TDC_COMMANDS_H

#include "tdc/types.h"
#include "tdc/revisions.h"
#include "tdc/device.h"
#include "tdc/profiles.h"
#include "tdc/composition.h"
#include "tdc/config.h"

typedef enum TdcCommandKind {
    TDC_CMD_NONE = 0,
    TDC_CMD_REFRESH_DEVICES,
    TDC_CMD_REFRESH_DISCOVERY,
    TDC_CMD_CHECK_ADB,
    TDC_CMD_PROBE_DEVICE,
    TDC_CMD_PATCH_SETTING,
    TDC_CMD_START_CAPTURE,
    TDC_CMD_STOP_CAPTURE,
    TDC_CMD_CANCEL_OPERATION,
    TDC_CMD_CONNECT,
    TDC_CMD_DISCONNECT,
    TDC_CMD_PAIR_AND_CONNECT,
    TDC_CMD_CHOOSE_CONNECT_ENDPOINT,
    TDC_CMD_CANCEL_PAIRING,
    TDC_CMD_RESET_VIEW,
    TDC_CMD_SET_PREVIEW_VISIBILITY,
    TDC_CMD_APPLY_DEPENDENCIES,
    TDC_CMD_DISCARD_DEPENDENCY_EDITS,
    TDC_CMD_START_RECEIVER_TEST,
    TDC_CMD_CANCEL_RECEIVER_TEST,
    TDC_CMD_SET_TIMING_TRACE,
    TDC_CMD_EXPORT_DIAGNOSTICS,
    TDC_CMD_CLEAR_DIAGNOSTIC_LOG,
    TDC_CMD_RETRY_OUTPUT,
    TDC_CMD_RELOAD_CONFIG,
    TDC_CMD_SAVE_CONFIG,
    TDC_CMD_SHUTDOWN
} TdcCommandKind;

/* The setting tag selects exactly one value member. The bool_value
 * member carries mirror, mute, hide, V4L2 and session preferences.
 */
typedef union TdcSettingValue {
    TdcTransportSelection device;
    TdcVideoSource video_source;
    TdcCameraRef camera;
    uint32_t display_id;
    TdcProfilePreset profile;
    TdcSize size;
    uint32_t fps;
    TdcOrientation orientation;
    TdcVideoCodec codec;
    uint32_t bitrate_bps;
    char encoder[TDC_ENCODER_NAME_MAX];
    double hardware_zoom;
    TdcAudioSource audio_source;
    TdcRotation rotation;
    TdcFraming framing;
    bool bool_value;
    double digital_zoom;
    TdcPan pan;
    TdcScaler scaler;
    TdcColorScheme color_scheme;
    TdcPreferredOutputFormat preferred_output;
    TdcPacing pacing;
    char v4l2_device[TDC_V4L2_DEVICE_MAX];
    TdcDependencyOverride dependency;
} TdcSettingValue;

typedef struct TdcSettingPatch {
    TdcSetting setting;
    TdcSettingValue value;
} TdcSettingPatch;

typedef struct TdcConnectIntent {
    TdcEndpointTarget target;
    TdcNearbyId nearby_id;
} TdcConnectIntent;

/* Dispatch takes ownership from *secret exactly once, clearing the slot
 * synchronously. Rejection, cancellation and expiry also destroy the
 * credential. The slot itself is borrowed only during dispatch.
 *
 * QR requests initially use TDC_TARGET_NONE for pairing and match the
 * generated public service instance. A manual connect target is optional.
 */
typedef struct TdcPairIntent {
    TdcPairMethod method;
    TdcNearbyId nearby_id;
    TdcEndpointTarget pairing;
    TdcEndpointTarget connect;
    char qr_instance[TDC_QR_INSTANCE_MAX];
    TdcPairingSecret **secret;
} TdcPairIntent;

typedef struct TdcConnectChoice {
    TdcPairToken pair;
    TdcDiscoveredEndpoint endpoint;
} TdcConnectChoice;

/* Window and page visibility affect only the preview consumer.
 * The explicit hide preference is a separate live setting.
 */
typedef struct TdcPreviewVisibility {
    bool window_visible;
    bool capture_page_visible;
    bool minimized;
    TdcSize canvas_size;
} TdcPreviewVisibility;

typedef struct TdcReceiverTestIntent {
    TdcOutputKind output;
} TdcReceiverTestIntent;

typedef struct TdcTimingTraceIntent {
    bool enabled;
    char path[TDC_PATH_MAX];
} TdcTimingTraceIntent;

typedef struct TdcExportIntent {
    char path[TDC_PATH_MAX];
} TdcExportIntent;

typedef union TdcCommandData {
    TdcSettingPatch patch;
    TdcTransportSelection probe;
    TdcOperationToken cancel;
    TdcConnectIntent connect;
    TdcTransportSelection disconnect;
    TdcPairIntent pair;
    TdcConnectChoice connect_choice;
    TdcPairToken cancel_pair;
    TdcPreviewVisibility preview_visibility;
    TdcReceiverTestIntent receiver_test;
    TdcTestToken cancel_test;
    TdcTimingTraceIntent timing_trace;
    TdcExportIntent export_diagnostics;
    TdcOutputKind retry_output;
} TdcCommandData;

/* Commands are synchronous main-context intents. Commands with no
 * payload ignore data. Only START_CAPTURE creates an explicit start.
 * The transient pair command must never be retained or serialized.
 */
typedef struct TdcCommand {
    TdcCommandKind kind;
    uint64_t issued_at_us;
    TdcCommandData data;
} TdcCommand;

#endif
