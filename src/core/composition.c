#include "tdc/composition.h"

#include <math.h>
#include <string.h>

/* The frozen header supplies the minimum but omits the upper limit. */
#ifndef TDC_DIGITAL_ZOOM_MAX
#define TDC_DIGITAL_ZOOM_MAX 8.0
#endif

static double clamp_value(double value, double lower, double upper)
{
    if (value < lower) {
        return lower;
    }
    if (value > upper) {
        return upper;
    }
    return value;
}

static bool valid_rotation(TdcRotation rotation)
{
    switch (rotation) {
    case TDC_ROTATION_0:
    case TDC_ROTATION_90:
    case TDC_ROTATION_180:
    case TDC_ROTATION_270:
        return true;
    default:
        return false;
    }
}

static bool valid_scaler(TdcScaler scaler)
{
    return (unsigned)scaler <= (unsigned)TDC_SCALER_NEAREST;
}

static bool valid_unit_coordinate(double value)
{
    return isfinite(value) && value >= 0.0 && value <= 1.0;
}

static bool valid_rect(const TdcNormalizedRect *rect)
{
    return valid_unit_coordinate(rect->x)
        && valid_unit_coordinate(rect->y)
        && isfinite(rect->width)
        && isfinite(rect->height)
        && rect->width > 0.0
        && rect->height > 0.0
        && rect->width <= 1.0
        && rect->height <= 1.0
        && rect->x + rect->width <= 1.0
        && rect->y + rect->height <= 1.0;
}

static void compose_axis(double projected_extent,
                         double pan,
                         double *source_origin,
                         double *source_extent,
                         double *destination_origin,
                         double *destination_extent)
{
    if (projected_extent >= 1.0) {
        double extent = 1.0 / projected_extent;
        double travel = 1.0 - extent;

        *source_extent = extent;
        *source_origin = clamp_value(
            travel * ((pan + 1.0) * 0.5), 0.0, travel);
        *destination_origin = 0.0;
        *destination_extent = 1.0;
    } else {
        *source_origin = 0.0;
        *source_extent = 1.0;
        *destination_extent = projected_extent;
        *destination_origin = (1.0 - projected_extent) * 0.5;
    }
}

static double origin_to_pan(double origin, double extent)
{
    double travel = 1.0 - extent;

    if (travel <= 0.0) {
        return 0.0;
    }
    if (origin <= 0.0) {
        return TDC_PAN_MIN;
    }
    if (origin >= travel) {
        return TDC_PAN_MAX;
    }
    return clamp_value(2.0 * (origin / travel) - 1.0,
                       TDC_PAN_MIN, TDC_PAN_MAX);
}

static double anchored_pan(double source_point,
                           double canvas_point,
                           double source_extent,
                           double destination_origin,
                           double destination_extent)
{
    double relative;
    double origin;

    if (source_extent >= 1.0) {
        return 0.0;
    }

    relative = (canvas_point - destination_origin) / destination_extent;
    origin = source_point - relative * source_extent;
    return origin_to_pan(origin, source_extent);
}

static double shifted_pan(double source_origin,
                          double source_extent,
                          double destination_extent,
                          double delta)
{
    double travel = 1.0 - source_extent;
    double units_per_canvas;

    if (travel <= 0.0) {
        return 0.0;
    }

    units_per_canvas = source_extent / destination_extent;

    /* Positive deltas move the viewport toward the corresponding edge. */
    if (delta >= (travel - source_origin) / units_per_canvas) {
        return TDC_PAN_MAX;
    }
    if (delta <= -source_origin / units_per_canvas) {
        return TDC_PAN_MIN;
    }

    return origin_to_pan(source_origin + delta * units_per_canvas,
                         source_extent);
}

void tdc_composition_defaults(TdcComposition *out_composition)
{
    if (out_composition == NULL) {
        return;
    }

    memset(out_composition, 0, sizeof(*out_composition));
    out_composition->transform.rotation = TDC_ROTATION_0;
    out_composition->transform.framing = TDC_FRAMING_FIT;
    out_composition->digital_zoom = TDC_DIGITAL_ZOOM_DEFAULT;
    out_composition->preview_scaler = TDC_SCALER_EWA_LANCZOS_SHARP;
    out_composition->output_scaler = TDC_SCALER_EWA_LANCZOS_SHARP;
}

TdcError tdc_composition_validate_transform(
    const TdcTransform *transform)
{
    if (transform == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    if (!valid_rotation(transform->rotation)
        || (transform->framing != TDC_FRAMING_FIT
            && transform->framing != TDC_FRAMING_FILL)) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    return TDC_OK;
}

TdcError tdc_composition_validate(const TdcComposition *composition)
{
    TdcError error;

    if (composition == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    error = tdc_composition_validate_transform(&composition->transform);
    if (error != TDC_OK) {
        return error;
    }

    if (!isfinite(composition->digital_zoom)
        || composition->digital_zoom < TDC_DIGITAL_ZOOM_MIN
        || composition->digital_zoom > TDC_DIGITAL_ZOOM_MAX
        || !isfinite(composition->pan.x)
        || !isfinite(composition->pan.y)
        || composition->pan.x < TDC_PAN_MIN
        || composition->pan.x > TDC_PAN_MAX
        || composition->pan.y < TDC_PAN_MIN
        || composition->pan.y > TDC_PAN_MAX) {
        return TDC_ERR_OUT_OF_RANGE;
    }

    if (!valid_scaler(composition->preview_scaler)
        || !valid_scaler(composition->output_scaler)) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    return TDC_OK;
}

TdcError tdc_composition_rects(const TdcComposition *composition,
                                TdcSize source_size,
                                TdcSize canvas_size,
                                TdcCompositionRects *out_rects)
{
    TdcCompositionRects result;
    TdcSize oriented;
    TdcError error;
    uint64_t cross_width;
    uint64_t cross_height;
    double projected_width;
    double projected_height;
    bool constrain_width;

    if (out_rects == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    memset(out_rects, 0, sizeof(*out_rects));
    memset(&result, 0, sizeof(result));

    error = tdc_composition_validate(composition);
    if (error != TDC_OK) {
        return error;
    }

    if (source_size.width == 0u || source_size.height == 0u
        || canvas_size.width == 0u || canvas_size.height == 0u) {
        return TDC_ERR_OUT_OF_RANGE;
    }

    oriented = source_size;
    if (composition->transform.rotation == TDC_ROTATION_90
        || composition->transform.rotation == TDC_ROTATION_270) {
        oriented.width = source_size.height;
        oriented.height = source_size.width;
    }

    /* Products of two uint32_t dimensions fit exactly in uint64_t. */
    cross_width = (uint64_t)oriented.width * canvas_size.height;
    cross_height = (uint64_t)oriented.height * canvas_size.width;

    if (composition->transform.framing == TDC_FRAMING_FIT) {
        constrain_width = cross_width >= cross_height;
    } else {
        constrain_width = cross_width <= cross_height;
    }

    if (constrain_width) {
        projected_width = composition->digital_zoom;
        projected_height = composition->digital_zoom
                         * ((double)cross_height / (double)cross_width);
    } else {
        projected_height = composition->digital_zoom;
        projected_width = composition->digital_zoom
                        * ((double)cross_width / (double)cross_height);
    }

    result.oriented_source_size = oriented;
    result.rotation = composition->transform.rotation;
    result.mirror = composition->transform.mirror;

    /* Cropping occurs in the rotated, horizontally mirrored image. */
    compose_axis(projected_width, composition->pan.x,
                 &result.source.x, &result.source.width,
                 &result.destination.x, &result.destination.width);

    compose_axis(projected_height, composition->pan.y,
                 &result.source.y, &result.source.height,
                 &result.destination.y, &result.destination.height);

    *out_rects = result;
    return TDC_OK;
}

TdcError tdc_composition_map_point(
    const TdcCompositionRects *rects,
    TdcNormalizedPoint canvas_point,
    TdcNormalizedPoint *out_source_point)
{
    const TdcNormalizedRect *source;
    const TdcNormalizedRect *destination;
    double u;
    double v;

    if (out_source_point == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    memset(out_source_point, 0, sizeof(*out_source_point));

    if (rects == NULL || !valid_rotation(rects->rotation)
        || !valid_rect(&rects->source)
        || !valid_rect(&rects->destination)) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    source = &rects->source;
    destination = &rects->destination;

    if (!valid_unit_coordinate(canvas_point.x)
        || !valid_unit_coordinate(canvas_point.y)
        || canvas_point.x < destination->x
        || canvas_point.y < destination->y
        || canvas_point.x > destination->x + destination->width
        || canvas_point.y > destination->y + destination->height) {
        return TDC_ERR_OUT_OF_RANGE;
    }

    u = clamp_value((canvas_point.x - destination->x)
                    / destination->width, 0.0, 1.0);
    v = clamp_value((canvas_point.y - destination->y)
                    / destination->height, 0.0, 1.0);

    /* Source coordinates already include rotation and mirroring. */
    out_source_point->x =
        clamp_value(source->x + u * source->width, 0.0, 1.0);
    out_source_point->y =
        clamp_value(source->y + v * source->height, 0.0, 1.0);

    return TDC_OK;
}

TdcError tdc_composition_zoom_at(
    const TdcComposition *current,
    TdcSize source_size,
    TdcSize canvas_size,
    TdcNormalizedPoint anchor,
    double new_zoom,
    TdcComposition *out_composition)
{
    TdcComposition result;
    TdcCompositionRects before;
    TdcCompositionRects after;
    TdcNormalizedPoint source_point;
    TdcError error;

    if (current == NULL || out_composition == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    result = *current;
    if (!isfinite(new_zoom)) {
        return TDC_ERR_OUT_OF_RANGE;
    }

    error = tdc_composition_rects(current, source_size, canvas_size,
                                  &before);
    if (error != TDC_OK) {
        return error;
    }

    error = tdc_composition_map_point(&before, anchor, &source_point);
    if (error != TDC_OK) {
        return error;
    }

    result.digital_zoom = clamp_value(new_zoom,
                                      TDC_DIGITAL_ZOOM_MIN,
                                      TDC_DIGITAL_ZOOM_MAX);

    if (result.digital_zoom == current->digital_zoom) {
        *out_composition = result;
        return TDC_OK;
    }

    error = tdc_composition_rects(&result, source_size, canvas_size,
                                  &after);
    if (error != TDC_OK) {
        return error;
    }

    /* Solve for the crop origin before restricting it to legal travel. */
    result.pan.x = anchored_pan(source_point.x, anchor.x,
                                after.source.width,
                                after.destination.x,
                                after.destination.width);
    result.pan.y = anchored_pan(source_point.y, anchor.y,
                                after.source.height,
                                after.destination.y,
                                after.destination.height);

    *out_composition = result;
    return TDC_OK;
}

TdcError tdc_composition_pan_by(
    const TdcComposition *current,
    TdcSize source_size,
    TdcSize canvas_size,
    TdcPan normalized_canvas_delta,
    TdcComposition *out_composition)
{
    TdcComposition result;
    TdcCompositionRects rects;
    TdcError error;

    if (current == NULL || out_composition == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    if (!isfinite(normalized_canvas_delta.x)
        || !isfinite(normalized_canvas_delta.y)) {
        return TDC_ERR_OUT_OF_RANGE;
    }

    error = tdc_composition_rects(current, source_size, canvas_size,
                                  &rects);
    if (error != TDC_OK) {
        return error;
    }

    result = *current;

    result.pan.x = shifted_pan(rects.source.x, rects.source.width,
                               rects.destination.width,
                               normalized_canvas_delta.x);
    result.pan.y = shifted_pan(rects.source.y, rects.source.height,
                               rects.destination.height,
                               normalized_canvas_delta.y);

    *out_composition = result;
    return TDC_OK;
}

void tdc_composition_reset_view(const TdcComposition *current,
                                 TdcComposition *out_composition)
{
    TdcComposition result;

    if (out_composition == NULL) {
        return;
    }

    if (current == NULL) {
        tdc_composition_defaults(out_composition);
        return;
    }

    result = *current;
    result.digital_zoom = TDC_DIGITAL_ZOOM_DEFAULT;
    result.pan.x = 0.0;
    result.pan.y = 0.0;
    *out_composition = result;
}

TdcError tdc_composition_select_scaler(
    const TdcComposition *composition,
    TdcCompositionTarget target,
    double downscale_ratio,
    bool software_composition,
    TdcScalerSelection *out_selection)
{
    TdcScalerSelection result;
    TdcError error;

    if (out_selection == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    memset(out_selection, 0, sizeof(*out_selection));
    memset(&result, 0, sizeof(result));

    error = tdc_composition_validate(composition);
    if (error != TDC_OK) {
        return error;
    }

    if (!isfinite(downscale_ratio) || downscale_ratio <= 0.0) {
        return TDC_ERR_OUT_OF_RANGE;
    }

    switch (target) {
    case TDC_COMPOSITION_PREVIEW:
        result.requested = composition->preview_scaler;
        break;
    case TDC_COMPOSITION_OUTPUT:
        result.requested = composition->output_scaler;
        break;
    default:
        return TDC_ERR_INVALID_ARGUMENT;
    }

    result.effective = result.requested;

    if (result.requested == TDC_SCALER_EWA_LANCZOS_SHARP) {
        result.software_fallback = software_composition;
        result.downscale_fallback =
            downscale_ratio > TDC_EWA_DOWNSCALE_MAX;

        if (result.software_fallback || result.downscale_fallback) {
            result.effective = TDC_SCALER_LANCZOS_3;
        }
    }

    *out_selection = result;
    return TDC_OK;
}
