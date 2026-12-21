#ifndef TDC_OUTPUTS_H
#define TDC_OUTPUTS_H

#include "tdc/types.h"
#include "tdc/revisions.h"
#include "tdc/profiles.h"
#include "tdc/events.h"

/*
 * Linux virtual output subsystem contract (owned by Agent A):
 *   - Primary: PipeWire Video/Source (tuxdroid.camera) & Audio/Source (tuxdroid.microphone)
 *   - Optional: v4l2loopback compatibility video sink (/dev/videoN)
 *
 * Control operations run on the PipeWire control thread; RT callbacks never
 * allocate, lock, log synchronously, or touch GTK.
 */

#define TDC_PW_CAMERA_NODE_NAME  "tuxdroid.camera"
#define TDC_PW_CAMERA_DESC       "TuxDroid Camera"
#define TDC_PW_MIC_NODE_NAME     "tuxdroid.microphone"
#define TDC_PW_MIC_DESC          "TuxDroid Microphone"

#define TDC_MAX_V4L2_DEVICES     16u
#define TDC_MODPROBE_CMD_MAX     256u

typedef struct TdcV4l2DeviceInfo {
    char     path[TDC_V4L2_DEVICE_MAX];
    char     card_label[TDC_LABEL_MAX];
    uint32_t video_nr;
    bool     writable;
    bool     busy;
} TdcV4l2DeviceInfo;

typedef struct TdcV4l2Inventory {
    bool              module_available;
    bool              module_loaded;
    uint32_t          suggested_video_nr;
    char              suggested_modprobe[TDC_MODPROBE_CMD_MAX];
    size_t            count;
    TdcV4l2DeviceInfo devices[TDC_MAX_V4L2_DEVICES];
} TdcV4l2Inventory;

typedef struct TdcOutputManager TdcOutputManager;

typedef void (*TdcOutputEventFn)(const TdcEvent *event, void *user_data);

typedef struct TdcOutputConfig {
    TdcPreferredOutputFormat preferred_video;
    bool                     use_audio_source_virtual_class;
    bool                     enable_dmabuf_video;
    bool                     v4l2_enabled;
    char                     v4l2_device[TDC_V4L2_DEVICE_MAX];
} TdcOutputConfig;

TdcOutputManager *tdc_outputs_create(const TdcOutputConfig *cfg,
                                     TdcOutputEventFn on_event,
                                     void *user_data);

void tdc_outputs_destroy(TdcOutputManager *mgr);

/* Synchronous publication eligibility gates (safe to call from main context on Stop/Mute). */
void tdc_outputs_set_video_gate(TdcOutputManager *mgr,
                                TdcGeneration session_gen,
                                TdcGeneration video_epoch,
                                TdcVideoContentState content_state);

void tdc_outputs_set_audio_gate(TdcOutputManager *mgr,
                                bool session_live,
                                bool audio_enabled);

void tdc_outputs_set_muted(TdcOutputManager *mgr, bool muted);

/* Probes available /dev/video* v4l2loopback devices without opening physical webcams. */
TdcError tdc_v4l2_probe_inventory(TdcV4l2Inventory *out_inventory);

#endif /* TDC_OUTPUTS_H */
