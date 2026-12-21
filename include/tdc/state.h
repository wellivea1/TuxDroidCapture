#ifndef TDC_STATE_H
#define TDC_STATE_H

#include "tdc/types.h"
#include "tdc/revisions.h"
#include "tdc/device.h"
#include "tdc/profiles.h"
#include "tdc/composition.h"
#include "tdc/diagnostics.h"
#include "tdc/config.h"
#include "tdc/commands.h"
#include "tdc/events.h"

struct TdcBackend;
typedef struct TdcController TdcController;

typedef struct TdcActiveOperation {
    bool active;
    bool cancelable;
    TdcOperationToken token;
    uint64_t started_at_us;
    uint64_t last_sequence;
} TdcActiveOperation;

typedef struct TdcOperationView {
    bool visible;
    bool cancelable;
    TdcOperationToken token;
    uint64_t started_at_us;
    TdcError error;
} TdcOperationView;

typedef struct TdcReconnectState {
    bool active;
    uint32_t attempt;
    uint32_t attempt_limit;
    uint64_t next_attempt_us;
    uint64_t deadline_us;
    TdcDeviceId verified_identity;
    TdcTransportKind transport_kind;
} TdcReconnectState;

typedef struct TdcSessionHealth {
    uint64_t started_at_us;
    uint64_t first_frame_deadline_us;
    uint64_t last_heartbeat_us;
    uint64_t last_video_content_us;
    uint64_t last_pcm_us;
    uint64_t last_video_sequence;
    uint64_t camera_freshness_deadline_us;
    uint64_t pcm_freshness_deadline_us;
    bool has_video_frame;
    bool has_pcm;
    bool awaiting_keyframe;
    bool exporter_responsive;
    bool process_alive;
    TdcSize source_size;
} TdcSessionHealth;

typedef struct TdcPreviewState {
    bool hidden;
    TdcPreviewVisibility visibility;
    bool consumer_active;
    bool black_placeholder;
    bool has_presented_frame;
    TdcPreviewToken last_presented;
    uint64_t last_presented_at_us;
} TdcPreviewState;

typedef struct TdcMicMeter {
    bool has_pcm;
    double pre_mute_peak_dbfs;
    uint64_t sampled_at_us;
} TdcMicMeter;

/* These are the main-context view of publication eligibility. The backend
 * owns the corresponding immediate, thread-safe publication gates.
 */
typedef struct TdcPublicationState {
    bool session_live;
    bool video_eligible;
    bool audio_enabled;
    bool pcm_fresh;
    bool muted;
} TdcPublicationState;

typedef struct TdcDependencyState {
    TdcDependenciesConfig draft;
    bool draft_changed;
    bool applying;
    bool adb_verified;
    bool managed_client_verified;
    bool server_verified;
    TdcError error;
} TdcDependencyState;

typedef struct TdcConfigState {
    TdcConfigReport report;
    TdcRevision last_saved_rev;
    bool dirty;
    bool save_in_progress;
    bool migration_backup_complete;
    TdcError save_error;
} TdcConfigState;

/* Immutable to consumers. The controller owns the snapshot storage.
 * All timestamps use monotonic microseconds unless explicitly named PTS.
 * Counts never exceed their corresponding fixed array capacities.
 *
 * Registration and activity are tracked independently for both nodes.
 * Receiver evidence belongs to the tested node and session generation.
 * A static screen can remain Live while video content age increases.
 */
typedef struct TdcStateSnapshot {
    TdcDomainRevisions revisions;

    TdcAdbGuard adb;
    TdcDeviceList devices;
    TdcDiscovery discovery;
    TdcNearbyList nearby;
    TdcPairProgress pairing;

    bool has_selection;
    TdcTransportSelection selected;
    TdcVideoSource video_source;

    bool has_capabilities;
    TdcCapabilities capabilities;
    TdcProfileState profiles;

    TdcSessionState session;
    TdcSessionHealth health;
    TdcReconnectState reconnect;
    bool has_active_plan;
    TdcLaunchPlan active_plan;
    bool explicit_start_active;

    TdcComposition composition;
    TdcPreviewState preview;
    TdcPublicationState publication;
    TdcMicMeter mic_meter;

    TdcPwNodeReport camera;
    TdcPwNodeReport microphone;
    TdcV4l2Report v4l2;
    TdcVideoContentState video_content;
    TdcMicContentState mic_content;
    TdcReceiverTestState receiver_test;
    TdcOutputKind tested_output;
    TdcTestToken test_token;

    TdcConfig config;
    TdcConfigState config_state;
    TdcDependencyState dependencies;
    TdcDiagnostics diagnostics;

    TdcActiveOperation operations[TDC_OP_COUNT];
    TdcOperationView foreground_operation;

    TdcError session_error;
    TdcError last_error;
    bool shutting_down;
} TdcStateSnapshot;

/* This is the sole UI-facing mapping of domain state to status vocabulary.
 * UI layers localize the enum values and never infer external application
 * compatibility from registration or local receiver evidence.
 */
typedef struct TdcPresentation {
    TdcRevision state_rev;

    TdcAdbStatus adb;
    TdcStatusTone adb_tone;
    TdcCaptureStatus capture;
    TdcStatusTone capture_tone;
    TdcCameraStatus camera;
    TdcStatusTone camera_tone;
    TdcMicStatus mic;
    TdcStatusTone mic_tone;

    TdcPrimaryAction primary_action;
    bool primary_enabled;
    bool can_start;
    bool can_stop;
    bool can_select_device;
    bool can_change_video_source;
    bool can_edit_profile;
    bool can_connect;
    bool can_pair;
    bool can_apply_dependencies;
    bool can_test_camera;
    bool can_test_microphone;
    bool can_mute;

    bool preview_visible;
    bool preview_black;
    bool profile_invalid;
    bool restart_pending;
    bool next_start_changes;
    bool config_write_protected;
    bool endpoint_choice_required;

    TdcSetting invalid_setting;
    TdcError primary_reason;
    TdcOperationView operation;
} TdcPresentation;

/* Pure state queries and presentation mapping. */
TdcPresentation tdc_presentation_from_snapshot(
    const TdcStateSnapshot *snapshot);

TdcProbeToken tdc_state_probe_token(const TdcStateSnapshot *snapshot);

TdcPairToken tdc_state_pair_token(const TdcStateSnapshot *snapshot);

TdcSessionToken tdc_state_session_token(
    const TdcStateSnapshot *snapshot);

TdcPreviewToken tdc_state_preview_token(
    const TdcStateSnapshot *snapshot);

TdcOutputToken tdc_state_output_token(
    const TdcStateSnapshot *snapshot);

TdcTestToken tdc_state_test_token(const TdcStateSnapshot *snapshot);

bool tdc_state_accepts_operation(const TdcStateSnapshot *snapshot,
                                  TdcOperationToken token);

bool tdc_state_accepts_event(const TdcStateSnapshot *snapshot,
                              const TdcEvent *event);

bool tdc_state_preview_eligible(const TdcStateSnapshot *snapshot,
                                TdcPreviewToken token);

bool tdc_state_output_eligible(const TdcStateSnapshot *snapshot,
                               TdcOutputToken token);

bool tdc_state_audio_eligible(const TdcStateSnapshot *snapshot);

TdcError tdc_state_selected_device(const TdcStateSnapshot *snapshot,
                                    size_t *out_index);

/* Controller entry points are main-context-only. The backend is borrowed
 * and must remain alive through controller destruction. Creation starts
 * with stopped capture, visible preview and unmuted audio. Device discovery
 * and restored preferences can never initiate capture.
 *
 * Dispatch consumes any pairing move handle before returning. The backend
 * must synchronously copy submitted request values.
 *
 * Explicit Stop advances session_gen and preview_vis_gen synchronously,
 * revokes publication eligibility, clears the preview mailbox to black
 * and engages the slate and silence gates before asynchronous teardown.
 * Mute survives internal restarts and reconnects. An explicit new capture
 * starts unmuted.
 *
 * Receive rejects stale completions before domain mutation. Workers must
 * marshal immutable events to the main context before calling it.
 *
 * Snapshot pointers are borrowed and remain valid until the next mutating
 * controller call or destruction. Presentation is returned by value.
 */
TdcController *tdc_controller_create(struct TdcBackend *backend);

void tdc_controller_destroy(TdcController *controller);

TdcError tdc_controller_dispatch(TdcController *controller,
                                  const TdcCommand *command);

TdcError tdc_controller_receive(TdcController *controller,
                                 const TdcEvent *event);

const TdcStateSnapshot *tdc_controller_snapshot(
    const TdcController *controller);

TdcPresentation tdc_controller_presentation(
    const TdcController *controller);

#endif
