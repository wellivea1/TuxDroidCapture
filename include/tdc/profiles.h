#ifndef TDC_PROFILES_H
#define TDC_PROFILES_H

#include "tdc/types.h"
#include "tdc/revisions.h"
#include "tdc/device.h"

#define TDC_PROFILE_RESTART_DELAY_US UINT64_C(400000)
#define TDC_FIRST_FRAME_TIMEOUT_US   UINT64_C(15000000)

typedef enum TdcVideoCodec {
    TDC_VIDEO_CODEC_AUTO = 0,
    TDC_VIDEO_CODEC_H264,
    TDC_VIDEO_CODEC_H265,
    TDC_VIDEO_CODEC_AV1
} TdcVideoCodec;

typedef enum TdcProfilePreset {
    TDC_PROFILE_AUTO = 0,
    TDC_PROFILE_720P30,
    TDC_PROFILE_1080P30,
    TDC_PROFILE_1080P60,
    TDC_PROFILE_4K30,
    TDC_PROFILE_CUSTOM
} TdcProfilePreset;

typedef enum TdcOrientation {
    TDC_ORIENTATION_AUTO = 0,
    TDC_ORIENTATION_0,
    TDC_ORIENTATION_90,
    TDC_ORIENTATION_180,
    TDC_ORIENTATION_270
} TdcOrientation;

typedef enum TdcPacing {
    TDC_PACING_SMOOTH = 0,
    TDC_PACING_BALANCED,
    TDC_PACING_MINIMUM
} TdcPacing;

typedef enum TdcCameraFacing {
    TDC_CAMERA_FACING_UNKNOWN = 0,
    TDC_CAMERA_FACING_FRONT,
    TDC_CAMERA_FACING_BACK,
    TDC_CAMERA_FACING_EXTERNAL
} TdcCameraFacing;

typedef enum TdcCameraKind {
    TDC_CAMERA_AUTO = 0,
    TDC_CAMERA_LOGICAL,
    TDC_CAMERA_PHYSICAL
} TdcCameraKind;

/* A physical reference retains both the logical parent and member IDs. */
typedef struct TdcCameraRef {
    TdcCameraKind kind;
    char camera_id[TDC_CAMERA_ID_MAX];
    char physical_id[TDC_CAMERA_ID_MAX];
} TdcCameraRef;

typedef struct TdcCameraProfile {
    TdcCameraRef camera;
    double hardware_zoom;
} TdcCameraProfile;

typedef struct TdcScreenProfile {
    uint32_t display_id;
} TdcScreenProfile;

typedef union TdcCaptureSourceProfile {
    TdcCameraProfile camera;
    TdcScreenProfile screen;
} TdcCaptureSourceProfile;

/* Zero size, FPS or bitrate selects automatic negotiation. Both size
 * dimensions must be zero together. An empty encoder selects automatic.
 * The kind field selects the active source member.
 */
typedef struct TdcCaptureProfile {
    TdcVideoSource kind;
    TdcProfilePreset preset;
    TdcSize size;
    uint32_t fps;
    TdcOrientation orientation;
    TdcVideoCodec codec;
    uint32_t bitrate_bps;
    char encoder[TDC_ENCODER_NAME_MAX];
    TdcAudioSource audio_source;
    TdcCaptureSourceProfile source;
} TdcCaptureProfile;

typedef struct TdcCaptureSize {
    TdcSize size;
    uint32_t max_fps;
    bool max_fps_known;
} TdcCaptureSize;

typedef struct TdcCameraInfo {
    TdcCameraRef camera;
    TdcCameraFacing facing;
    bool physical_binding_supported;
    bool has_focal_length;
    double focal_length_mm;
    bool has_sensor_size;
    double sensor_width_mm;
    double sensor_height_mm;
    bool has_zoom_range;
    double min_zoom;
    double max_zoom;
    size_t size_count;
    TdcCaptureSize sizes[TDC_MAX_SIZES];
} TdcCameraInfo;

typedef struct TdcDisplayInfo {
    uint32_t display_id;
    char name[TDC_LABEL_MAX];
    TdcSize native_size;
    TdcOrientation orientation;
    bool refresh_rate_known;
    TdcRate refresh_rate;
} TdcDisplayInfo;

typedef struct TdcEncoderInfo {
    TdcVideoCodec codec;
    char name[TDC_ENCODER_NAME_MAX];
    bool hardware_known;
    bool hardware;
    bool maximum_size_known;
    TdcSize maximum_size;
} TdcEncoderInfo;

/* One bounded capability snapshot belongs to one transport incarnation. */
typedef struct TdcCapabilities {
    TdcProbeToken token;
    bool camera_supported;
    bool screen_supported;
    bool phone_mic_supported;
    bool physical_camera_extension;
    size_t camera_count;
    TdcCameraInfo cameras[TDC_MAX_CAMERAS];
    size_t display_count;
    TdcDisplayInfo displays[TDC_MAX_DISPLAYS];
    size_t encoder_count;
    TdcEncoderInfo encoders[TDC_MAX_ENCODERS];
} TdcCapabilities;

typedef struct TdcPreferredOutputFormat {
    uint32_t width;
    uint32_t height;
    uint32_t fps;
} TdcPreferredOutputFormat;

/* Latched by explicit Start and retained across internal restarts and
 * reconnects. Changing these preferences does not restart live capture.
 */
typedef struct TdcStartOptions {
    TdcPreferredOutputFormat preferred_output;
    TdcPacing pacing;
    bool v4l2_enabled;
    char v4l2_device[TDC_V4L2_DEVICE_MAX];
} TdcStartOptions;

typedef struct TdcProfileIssue {
    TdcError error;
    TdcSetting setting;
} TdcProfileIssue;

typedef struct TdcDraftProfile {
    TdcRevision draft_rev;
    TdcCaptureProfile value;
} TdcDraftProfile;

typedef struct TdcValidatedProfile {
    TdcRevision draft_rev;
    TdcRevision validated_rev;
    TdcProbeToken probe;
    TdcCaptureProfile requested;
} TdcValidatedProfile;

/* This value is frozen before submission. The backend copies it
 * synchronously and reads its private copy throughout the attempt.
 * Live composition, visibility and mute have separate publication paths.
 */
typedef struct TdcLaunchPlan {
    TdcSessionToken token;
    TdcRevision dependencies_rev;
    TdcDeviceId device_id;
    TdcTransportRef transport;
    TdcValidatedProfile profile;
    TdcStartOptions start_options;
} TdcLaunchPlan;

typedef enum TdcPendingPhase {
    TDC_PENDING_NONE = 0,
    TDC_PENDING_DEBOUNCE,
    TDC_PENDING_APPLYING
} TdcPendingPhase;

typedef struct TdcPendingProfile {
    TdcPendingPhase phase;
    TdcValidatedProfile requested;
    uint64_t apply_after_us;
    bool has_launch_plan;
    TdcLaunchPlan launch_plan;
} TdcPendingProfile;

/* Actual capture properties can differ from automatic requests. Physical
 * camera confirmation must come from the reported capture result member.
 */
typedef struct TdcEffectiveProfile {
    bool valid;
    TdcSessionToken token;
    TdcRevision applied_draft_rev;
    TdcRevision applied_validated_rev;
    TdcCaptureProfile actual;
    TdcStartOptions start_options;
    bool physical_member_confirmed;
    TdcCameraRef confirmed_camera;
} TdcEffectiveProfile;

typedef struct TdcProfileState {
    TdcDraftProfile draft;
    TdcProfileIssue validation_issue;
    bool has_validated;
    TdcValidatedProfile validated;
    TdcPendingProfile pending;
    TdcEffectiveProfile effective;
} TdcProfileState;

/* Pure capture profile operations. Structural validation requires no
 * connected device. Capability validation must match the probe token.
 */
void tdc_capture_profile_defaults(TdcVideoSource kind,
                                  TdcCaptureProfile *out_profile);

TdcError tdc_capture_profile_check(const TdcCaptureProfile *profile,
                                   TdcProfileIssue *out_issue);

TdcError tdc_capture_profile_validate(
    const TdcDraftProfile *draft,
    const TdcCapabilities *capabilities,
    TdcProbeToken expected_probe,
    TdcRevision validated_rev,
    TdcValidatedProfile *out_validated,
    TdcProfileIssue *out_issue);

bool tdc_capture_profile_equal(const TdcCaptureProfile *a,
                               const TdcCaptureProfile *b);

TdcError tdc_capture_profile_build_launch_plan(
    const TdcValidatedProfile *validated,
    const TdcDevice *device,
    const TdcStartOptions *start_options,
    TdcSessionToken token,
    TdcRevision dependencies_rev,
    TdcLaunchPlan *out_plan);

/* Applying a completion updates only matching pending and effective
 * records. A newer draft always retains its own revision and value.
 */
TdcError tdc_capture_profile_complete(
    const TdcProfileState *current,
    const TdcEffectiveProfile *completion,
    TdcProfileState *out_state);

/* Pure device profile operations. Physical references are exact matches.
 * No logical-camera substitution is permitted for a physical request.
 */
bool tdc_camera_ref_equal(const TdcCameraRef *a, const TdcCameraRef *b);

TdcError tdc_device_profile_find_camera(
    const TdcCapabilities *capabilities,
    const TdcCameraRef *camera,
    size_t *out_index);

TdcError tdc_device_profile_find_display(
    const TdcCapabilities *capabilities,
    uint32_t display_id,
    size_t *out_index);

TdcError tdc_device_profile_camera_label(
    const TdcCameraInfo *camera,
    char out_label[TDC_LABEL_MAX]);

TdcError tdc_device_profile_physical_selector(
    const TdcCameraRef *camera,
    char out_selector[TDC_SERIAL_MAX]);

TdcError tdc_device_profile_confirm_camera(
    const TdcCameraRef *requested,
    const TdcCameraRef *reported,
    bool physical_result_present);

TdcError tdc_device_profile_validate_encoder(
    const TdcCapabilities *capabilities,
    TdcVideoCodec codec,
    const char encoder[TDC_ENCODER_NAME_MAX]);

#endif
