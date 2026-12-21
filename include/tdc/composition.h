#ifndef TDC_COMPOSITION_H
#define TDC_COMPOSITION_H

#include "tdc/types.h"
#include "tdc/revisions.h"

#define TDC_DIGITAL_ZOOM_DEFAULT 1.0
#define TDC_DIGITAL_ZOOM_MIN     1.0
#define TDC_PAN_MIN             (-1.0)
#define TDC_PAN_MAX              1.0
#define TDC_EWA_DOWNSCALE_MAX    3.5

typedef enum TdcRotation {
    TDC_ROTATION_0 = 0,
    TDC_ROTATION_90 = 90,
    TDC_ROTATION_180 = 180,
    TDC_ROTATION_270 = 270
} TdcRotation;

typedef enum TdcFraming {
    TDC_FRAMING_FIT = 0,
    TDC_FRAMING_FILL
} TdcFraming;

typedef enum TdcScaler {
    TDC_SCALER_EWA_LANCZOS_SHARP = 0,
    TDC_SCALER_LANCZOS_3,
    TDC_SCALER_BILINEAR,
    TDC_SCALER_NEAREST
} TdcScaler;

typedef enum TdcCompositionTarget {
    TDC_COMPOSITION_PREVIEW = 0,
    TDC_COMPOSITION_OUTPUT
} TdcCompositionTarget;

/* Persisted per-device transform settings. */
typedef struct TdcTransform {
    TdcRotation rotation;
    TdcFraming framing;
    bool mirror;
} TdcTransform;

/* Normalized pan uses the available travel on each axis.
 * Zero centers the crop. The endpoints select the corresponding edges.
 */
typedef struct TdcPan {
    double x;
    double y;
} TdcPan;

typedef struct TdcComposition {
    TdcRevision composition_rev;
    TdcTransform transform;
    double digital_zoom;
    TdcPan pan;
    TdcScaler preview_scaler;
    TdcScaler output_scaler;
} TdcComposition;

typedef struct TdcNormalizedPoint {
    double x;
    double y;
} TdcNormalizedPoint;

typedef struct TdcNormalizedRect {
    double x;
    double y;
    double width;
    double height;
} TdcNormalizedRect;

/* Coordinates use a top-left origin. Source coordinates refer to the
 * rotated and mirrored image. Destination coordinates refer to the full
 * output canvas. Both rectangles remain inside the unit square.
 */
typedef struct TdcCompositionRects {
    TdcNormalizedRect source;
    TdcNormalizedRect destination;
    TdcSize oriented_source_size;
    TdcRotation rotation;
    bool mirror;
} TdcCompositionRects;

typedef struct TdcScalerSelection {
    TdcScaler requested;
    TdcScaler effective;
    bool software_fallback;
    bool downscale_fallback;
} TdcScalerSelection;

void tdc_composition_defaults(TdcComposition *out_composition);

TdcError tdc_composition_validate(const TdcComposition *composition);

TdcError tdc_composition_validate_transform(
    const TdcTransform *transform);

TdcError tdc_composition_rects(const TdcComposition *composition,
                                TdcSize source_size,
                                TdcSize canvas_size,
                                TdcCompositionRects *out_rects);

TdcError tdc_composition_map_point(
    const TdcCompositionRects *rects,
    TdcNormalizedPoint canvas_point,
    TdcNormalizedPoint *out_source_point);

TdcError tdc_composition_zoom_at(
    const TdcComposition *current,
    TdcSize source_size,
    TdcSize canvas_size,
    TdcNormalizedPoint anchor,
    double new_zoom,
    TdcComposition *out_composition);

TdcError tdc_composition_pan_by(
    const TdcComposition *current,
    TdcSize source_size,
    TdcSize canvas_size,
    TdcPan normalized_canvas_delta,
    TdcComposition *out_composition);

void tdc_composition_reset_view(const TdcComposition *current,
                                 TdcComposition *out_composition);

/* Selection is independent for each target. Software composition and
 * downscales above the EWA limit use Lanczos 3 for an EWA request.
 */
TdcError tdc_composition_select_scaler(
    const TdcComposition *composition,
    TdcCompositionTarget target,
    double downscale_ratio,
    bool software_composition,
    TdcScalerSelection *out_selection);

#endif
