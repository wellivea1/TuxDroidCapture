#include "ui_internal.h"
#include "slate.h"
#include "timing_csv.h"

#include <cairo.h>
#include <glib-unix.h>
#include <limits.h>
#include <math.h>
#include <poll.h>
#include <string.h>

#define UI_ZOOM_MAX 8.0
#define UI_ZOOM_STEP 1.15
#define UI_TRACE_FRAMES 8u

typedef struct PreviewTrace {
    gint64 counter; /* GTK frame that drew it. 0 when unused */
    TdcPreviewTimingRow row;
} PreviewTrace;

struct TdcUiPreview {
    TdcUiApp *app;

    GtkWidget *root;
    GtkWidget *header;
    GtkLabel *header_title;
    GtkWidget *body;
    GtkDrawingArea *canvas;
    GtkPicture *picture;
    GtkWidget *placeholder;
    GtkLabel *title;
    GtkLabel *description;
    GtkWidget *failure_actions;
    GtkWidget *hud;
    GtkMenuButton *zoom_button;
    GtkButton *minus;
    GtkButton *plus;
    GtkButton *hide;
    GtkButton *reset;
    GtkAdjustment *zoom_adjustment;
    GtkGestureDrag *drag;
    char last_zoom_label[24];

    GdkSurface *surface;
    GdkTexture *texture;
    TdcPreviewFrame *pending_frame;
    guint fence_source;
    guint visibility_source;
    guint tick_id;

    TdcPreviewToken token;
    TdcSize frame_size;
    TdcComposition drag_start;
    TdcSize drag_source_size;
    TdcSize drag_canvas_size;
    TdcNormalizedPoint drag_anchor;

    double pointer_x;
    double pointer_y;
    double drag_width;
    double drag_height;
    double previous_dx;
    double previous_dy;

    bool pointer_inside;
    bool dragging;
    bool drag_pan;
    bool adjusting;
    bool active;
    bool failed;
    bool have_token;
    bool another_frame;
    bool frame_dirty;
    PreviewTrace traces[UI_TRACE_FRAMES];
    unsigned next_trace;
    bool last_hidden;
    bool have_hidden;
};

static void preview_pull(TdcUiPreview *preview);
static void preview_queue_visibility(TdcUiPreview *preview);

static bool valid_size(TdcSize size)
{
    return size.width != 0u && size.height != 0u;
}

static double clamp_zoom(double zoom)
{
    return CLAMP(zoom, TDC_DIGITAL_ZOOM_MIN, UI_ZOOM_MAX);
}

static TdcSize source_size_for(const TdcStateSnapshot *snap)
{
    TdcSize size = snap->health.source_size;

    if (!valid_size(size) && snap->profiles.effective.valid) {
        size = snap->profiles.effective.actual.size;
    }

    if (!valid_size(size)) {
        size = snap->profiles.draft.value.size;
    }

    if (!valid_size(size)) {
        size.width = TDC_CONFIG_DEFAULT_WIDTH;
        size.height = TDC_CONFIG_DEFAULT_HEIGHT;
    }

    return size;
}

static TdcSize output_size_for(const TdcStateSnapshot *snap)
{
    TdcSize size = { 0, 0 };

    if (snap->camera.has_negotiated_format
        && snap->camera.output == TDC_OUTPUT_CAMERA) {
        size = snap->camera.format.camera.size;
    }

    if (!valid_size(size) && snap->profiles.effective.valid) {
        size.width =
            snap->profiles.effective.start_options.preferred_output.width;
        size.height =
            snap->profiles.effective.start_options.preferred_output.height;
    }

    if (!valid_size(size) && snap->has_active_plan) {
        size.width = snap->active_plan.start_options.preferred_output.width;
        size.height = snap->active_plan.start_options.preferred_output.height;
    }

    if (!valid_size(size)) {
        size.width = snap->config.video.preferred_width;
        size.height = snap->config.video.preferred_height;
    }

    if (!valid_size(size)) {
        size.width = TDC_CONFIG_DEFAULT_WIDTH;
        size.height = TDC_CONFIG_DEFAULT_HEIGHT;
    }

    return size;
}

static void fitted_rect(TdcUiPreview *preview,
                        TdcSize aspect,
                        double *left,
                        double *top,
                        double *width,
                        double *height)
{
    double allocation_width =
        gtk_widget_get_width(GTK_WIDGET(preview->canvas));
    double allocation_height =
        gtk_widget_get_height(GTK_WIDGET(preview->canvas));

    *width = MAX(allocation_width, 1.0);
    *height = MAX(allocation_height, 1.0);

    if (valid_size(aspect)) {
        double ratio = (double)aspect.width / (double)aspect.height;

        if (*width / *height > ratio) {
            *width = *height * ratio;
        } else {
            *height = *width / ratio;
        }
    }

    *left = (allocation_width - *width) * 0.5;
    *top = (allocation_height - *height) * 0.5;
}

static TdcNormalizedPoint preview_anchor(TdcUiPreview *preview,
                                         TdcSize output,
                                         double x,
                                         double y)
{
    double left;
    double top;
    double width;
    double height;
    TdcNormalizedPoint result;

    fitted_rect(preview, output, &left, &top, &width, &height);

    result.x = CLAMP((x - left) / width, 0.0, 1.0);
    result.y = CLAMP((y - top) / height, 0.0, 1.0);

    return result;
}

static void draw_black(GtkDrawingArea *area,
                       cairo_t *cr,
                       int width,
                       int height,
                       gpointer user_data)
{
    (void)area;
    (void)width;
    (void)height;
    (void)user_data;

    cairo_set_source_rgb(cr, 0.0, 0.0, 0.0);
    cairo_paint(cr);
}

static void clear_pending(TdcUiPreview *preview)
{
    if (preview->fence_source != 0u) {
        g_source_remove(preview->fence_source);
        preview->fence_source = 0u;
    }

    if (preview->pending_frame != NULL) {
        tdc_preview_frame_unref(preview->pending_frame);
        preview->pending_frame = NULL;
    }

    preview->another_frame = false;
}

static void clear_texture(TdcUiPreview *preview)
{
    gtk_picture_set_paintable(preview->picture, NULL);
    g_clear_object(&preview->texture);

    preview->frame_size = (TdcSize){ 0, 0 };
}

static void stop_frame_tick(TdcUiPreview *preview)
{
    if (preview->tick_id != 0u && preview->root != NULL) {
        gtk_widget_remove_tick_callback(preview->root, preview->tick_id);
        preview->tick_id = 0u;
    }
    preview->frame_dirty = false;
}

static void preview_black(TdcUiPreview *preview)
{
    stop_frame_tick(preview);
    clear_pending(preview);
    clear_texture(preview);
    preview->have_token = false;
    preview->active = false;
}

static void set_placeholder(TdcUiPreview *preview,
                            const char *title,
                            const char *description,
                            bool failure)
{
    bool visible = title != NULL && title[0] != '\0';
    bool detail = description != NULL && description[0] != '\0';

    gtk_label_set_text(preview->title, visible ? title : "");
    gtk_label_set_text(preview->description,
                       detail ? description : "");

    gtk_widget_set_visible(GTK_WIDGET(preview->description), detail);
    gtk_widget_set_visible(preview->failure_actions, failure);
    gtk_widget_set_visible(preview->placeholder, visible);
}

static void update_placeholder(TdcUiPreview *preview,
                               const TdcStateSnapshot *snap,
                               const TdcPresentation *pres)
{
    if (snap->preview.hidden) {
        set_placeholder(preview, "Preview hidden",
                        snap->publication.session_live
                            ? "Virtual outputs continue independently."
                            : NULL,
                        false);
    } else if (snap->shutting_down || preview->app->closing) {
        set_placeholder(preview, "Closing…", NULL, false);
    } else if (snap->session == TDC_SESSION_RECONFIGURING
               || pres->capture == TDC_CAPTURE_STATUS_RECONFIGURING) {
        set_placeholder(preview, "Applying source changes…", NULL, false);
    } else if (snap->session == TDC_SESSION_STARTING
               || snap->session == TDC_SESSION_WAITING) {
        set_placeholder(preview, "Waiting for the first source frame…",
                        NULL, false);
    } else if (snap->session == TDC_SESSION_RECONNECTING) {
        set_placeholder(preview, "Reconnecting to the device…", NULL, false);
    } else if (snap->session == TDC_SESSION_STOPPING) {
        set_placeholder(preview, "Stopping capture…", NULL, false);
    } else if (snap->session == TDC_SESSION_FAILED) {
        set_placeholder(preview, "Capture failed",
                        snap->session_error != TDC_OK
                            ? tdc_ui_error_label(snap->session_error)
                            : "Capture failed.",
                        false);
    } else if (snap->session != TDC_SESSION_LIVE) {
        set_placeholder(preview, "Output preview",
                        snap->has_selection
                            ? "Start capture to see the output."
                            : "Choose a device and start capture.",
                        false);
    } else if (preview->failed) {
        set_placeholder(preview, "Preview unavailable",
                        snap->publication.video_eligible
                            ? "Virtual output is still running."
                            : NULL,
                        true);
    } else if (preview->texture == NULL) {
        set_placeholder(preview, "Waiting for a preview frame…",
                        NULL, false);
    } else {
        set_placeholder(preview, NULL, NULL, false);
    }
}

static bool window_minimized(TdcUiPreview *preview)
{
    if (preview->surface == NULL || !GDK_IS_TOPLEVEL(preview->surface)) {
        return false;
    }

    return (gdk_toplevel_get_state(GDK_TOPLEVEL(preview->surface))
            & GDK_TOPLEVEL_STATE_MINIMIZED) != 0;
}

static bool preview_allowed(TdcUiPreview *preview,
                            const TdcStateSnapshot *snap,
                            const TdcPresentation *pres)
{
    TdcUiApp *app = preview->app;

    return app != NULL
        && !app->closing
        && !snap->shutting_down
        && snap->session == TDC_SESSION_LIVE
        && !snap->preview.hidden
        && snap->preview.consumer_active
        && pres->preview_visible
        && gtk_widget_get_mapped(preview->root)
        && gtk_stack_get_visible_child(app->page_stack) == app->capture_page
        && !window_minimized(preview)
        && tdc_state_preview_eligible(snap, tdc_state_preview_token(snap));
}

static void release_texture_frame(gpointer user_data)
{
    tdc_preview_frame_unref(user_data);
}

static GdkTexture *cpu_texture(TdcPreviewFrame *frame,
                               const TdcPreviewFrameDesc *desc)
{
    const TdcPreviewCpuData *cpu = &desc->payload.cpu;
    size_t row_bytes;
    size_t required;
    size_t total;
    GBytes *bytes;
    GdkTexture *texture;

    if (!valid_size(desc->size)
        || desc->size.width > (uint32_t)INT_MAX
        || desc->size.height > (uint32_t)INT_MAX
        || cpu->pixels == NULL) {
        return NULL;
    }

    if (!g_size_checked_mul(&row_bytes, (gsize)desc->size.width, 4u)
        || (size_t)cpu->stride < row_bytes
        || !g_size_checked_mul(&required,
                               (gsize)(desc->size.height - 1u),
                               (gsize)cpu->stride)
        || !g_size_checked_add(&required, required, row_bytes)
        || required > cpu->bytes
        || !g_size_checked_mul(&total,
                               (gsize)desc->size.height,
                               row_bytes)) {
        return NULL;
    }

    /* Zero-copy fast path: wrap the immutable ref-counted TdcPreviewFrame
     * directly so the GTK4 main thread avoids a per-frame multi-MB malloc+memcpy. */
    if ((size_t)cpu->stride == row_bytes) {
        TdcPreviewFrame *lease = tdc_preview_frame_ref(frame);
        bytes = g_bytes_new_with_free_func(cpu->pixels, total,
                                           release_texture_frame, lease);
    } else {
        uint8_t *copy = g_try_malloc(total);
        if (copy == NULL) {
            return NULL;
        }
        for (uint32_t y = 0; y < desc->size.height; ++y) {
            memcpy(copy + (size_t)y * row_bytes,
                   cpu->pixels + (size_t)y * cpu->stride,
                   row_bytes);
        }
        bytes = g_bytes_new_take(copy, total);
    }

    texture = gdk_memory_texture_new((int)desc->size.width,
                                     (int)desc->size.height,
                                     GDK_MEMORY_B8G8R8A8,
                                     bytes,
                                     row_bytes);

    g_bytes_unref(bytes);
    return texture;
}

/*
 * GDK borrows DMA-BUF plane descriptors for the texture lifetime.
 * A separate frame reference protects the backing allocation until GDK
 * invokes its destroy callback. The mailbox acquisition is released
 * immediately after import.
 */
static GdkTexture *dmabuf_texture(TdcUiPreview *preview,
                                  TdcPreviewFrame *frame,
                                  const TdcPreviewFrameDesc *desc)
{
    const TdcPreviewDmabufData *dma = &desc->payload.dmabuf;
    GdkDmabufTextureBuilder *builder;
    GdkTexture *texture;
    TdcPreviewFrame *lease;
    GError *error = NULL;

    if (!valid_size(desc->size)
        || desc->size.width > (uint32_t)INT_MAX
        || desc->size.height > (uint32_t)INT_MAX
        || dma->plane_count == 0u
        || dma->plane_count > TDC_PREVIEW_MAX_PLANES
        || dma->drm_fourcc == 0u) {
        return NULL;
    }

    for (uint32_t i = 0; i < dma->plane_count; ++i) {
        if (dma->planes[i].fd < 0 || dma->planes[i].stride == 0u) {
            return NULL;
        }
    }

    builder = gdk_dmabuf_texture_builder_new();

    gdk_dmabuf_texture_builder_set_display(
        builder, gtk_widget_get_display(preview->root));
    gdk_dmabuf_texture_builder_set_width(builder, desc->size.width);
    gdk_dmabuf_texture_builder_set_height(builder, desc->size.height);
    gdk_dmabuf_texture_builder_set_fourcc(builder, dma->drm_fourcc);
    gdk_dmabuf_texture_builder_set_modifier(builder, dma->drm_modifier);
    gdk_dmabuf_texture_builder_set_n_planes(builder, dma->plane_count);
    gdk_dmabuf_texture_builder_set_premultiplied(builder, FALSE);

    for (uint32_t i = 0; i < dma->plane_count; ++i) {
        gdk_dmabuf_texture_builder_set_fd(builder, i, dma->planes[i].fd);
        gdk_dmabuf_texture_builder_set_offset(builder, i,
                                              dma->planes[i].offset);
        gdk_dmabuf_texture_builder_set_stride(builder, i,
                                              dma->planes[i].stride);
    }

    lease = tdc_preview_frame_ref(frame);

    texture = gdk_dmabuf_texture_builder_build(builder,
                                               release_texture_frame,
                                               lease,
                                               &error);

    if (texture == NULL) {
        tdc_preview_frame_unref(lease);
    }

    g_clear_error(&error);
    g_object_unref(builder);

    return texture;
}

/* The compositor confirms presentation a few refreshes later. */
static void trace_flush(TdcUiPreview *preview)
{
    GdkFrameClock *clock = gtk_widget_get_frame_clock(preview->root);

    if (clock == NULL || preview->app == NULL
        || preview->app->trace_preview == NULL) {
        return;
    }
    for (unsigned n = 0u; n < UI_TRACE_FRAMES; ++n) {
        PreviewTrace *t = &preview->traces[(preview->next_trace + n) % UI_TRACE_FRAMES];
        GdkFrameTimings *timings;

        if (t->counter == 0) {
            continue;
        }
        timings = gdk_frame_clock_get_timings(clock, t->counter);
        if (timings != NULL && !gdk_frame_timings_get_complete(timings)) {
            continue;
        }
        if (timings != NULL) {
            t->row.present_start_ms =
                (double)gdk_frame_timings_get_frame_time(timings) / 1000.0;
            t->row.present_end_ms =
                (double)gdk_frame_timings_get_presentation_time(timings) / 1000.0;
        }
        t->row.ok = t->row.present_end_ms > 0.0;
        t->counter = 0;
        preview->app->trace_preview(preview->app->backend, &t->row);
    }
}

static void trace_upload(TdcUiPreview *preview, TdcGeneration session,
                         uint64_t sequence, gint64 started)
{
    GdkFrameClock *clock = gtk_widget_get_frame_clock(preview->root);
    PreviewTrace *t = &preview->traces[preview->next_trace];

    if (clock == NULL || preview->app->trace_preview == NULL) {
        return;
    }
    preview->next_trace = (preview->next_trace + 1u) % UI_TRACE_FRAMES;
    *t = (PreviewTrace){
        .counter = gdk_frame_clock_get_frame_counter(clock),
        .row = {
            .session = session,
            .frame = sequence,
            .copy_start_ms = (double)started / 1000.0,
            .copy_end_ms = (double)g_get_monotonic_time() / 1000.0,
        },
    };
}

static void upload_frame(TdcUiPreview *preview, TdcPreviewFrame *frame)
{
    const TdcPreviewFrameDesc *desc = tdc_preview_frame_desc(frame);
    const TdcStateSnapshot *snap;
    TdcPresentation pres;
    GdkTexture *texture = NULL;
    TdcSize size = { 0, 0 };

    if (preview->app == NULL || desc == NULL) {
        tdc_preview_frame_unref(frame);
        return;
    }

    snap = tdc_controller_snapshot(preview->app->controller);
    pres = tdc_controller_presentation(preview->app->controller);

    if (!preview_allowed(preview, snap, &pres)
        || !tdc_preview_token_same_stream(desc->token,
                                          tdc_state_preview_token(snap))) {
        tdc_preview_frame_unref(frame);
        return;
    }

    size = desc->size;
    gint64 started = g_get_monotonic_time();
    TdcGeneration session = desc->token.session_gen;
    uint64_t frame_seq = desc->frame_sequence;
    TdcDiagPreviewPath preview_path = desc->path;

    switch (desc->kind) {
    case TDC_PREVIEW_KIND_CPU_BGRA:
        texture = cpu_texture(frame, desc);
        break;

    case TDC_PREVIEW_KIND_DMABUF:
        texture = dmabuf_texture(preview, frame, desc);
        break;

    case TDC_PREVIEW_KIND_GL_TEXTURE:
        /*
         * The frozen frame contract contains no shared GdkGLContext.
         * Importing a bare texture ID into an unrelated context is unsafe.
         */
        break;

    default:
        break;
    }

    tdc_preview_frame_unref(frame);

    if (texture == NULL) {
        clear_texture(preview);
        preview->failed = true;
        update_placeholder(preview, snap, &pres);
        return;
    }

    preview->failed = false;
    preview->frame_size = size;

    gtk_picture_set_paintable(preview->picture, GDK_PAINTABLE(texture));
    g_clear_object(&preview->texture);
    preview->texture = texture;
    trace_upload(preview, session, frame_seq, started);

    set_placeholder(preview, NULL, NULL, false);

    if (preview->app->controller != NULL
        && snap->operations[TDC_OP_PREVIEW].active
        && frame_seq <= snap->health.last_video_sequence) {
        uint64_t now_us = (uint64_t)g_get_monotonic_time();
        if (snap->preview.black_placeholder
            || !snap->preview.has_presented_frame
            || now_us >= snap->preview.last_presented_at_us + 250000ULL) {
            TdcEvent pev = { 0 };

            pev.kind = TDC_EVENT_PREVIEW_PRESENTED;
            pev.origin = TDC_ORIGIN_PREVIEW;
            pev.token = snap->operations[TDC_OP_PREVIEW].token;
            pev.sequence = snap->operations[TDC_OP_PREVIEW].last_sequence + 1u;
            pev.observed_at_us = now_us;
            pev.error = TDC_OK;
            pev.data.preview.frame_sequence = frame_seq;
            pev.data.preview.path = preview_path;
            pev.data.preview.presented_at_us = now_us;
            (void)tdc_controller_receive(preview->app->controller, &pev);
        }
    }
}

static gboolean on_fence_ready(gint fd,
                              GIOCondition condition,
                              gpointer user_data)
{
    TdcUiPreview *preview = user_data;
    TdcPreviewFrame *frame = preview->pending_frame;
    bool again = preview->another_frame;

    (void)fd;

    preview->fence_source = 0u;
    preview->pending_frame = NULL;
    preview->another_frame = false;

    if (frame == NULL) {
        return G_SOURCE_REMOVE;
    }

    if ((condition & G_IO_IN) != 0
        && (condition & (G_IO_ERR | G_IO_NVAL)) == 0) {
        upload_frame(preview, frame);
    } else {
        tdc_preview_frame_unref(frame);

        if (preview->app != NULL) {
            const TdcStateSnapshot *snap =
                tdc_controller_snapshot(preview->app->controller);
            TdcPresentation pres =
                tdc_controller_presentation(preview->app->controller);

            clear_texture(preview);
            preview->failed = true;
            update_placeholder(preview, snap, &pres);
        }
    }

    if (again && preview->app != NULL) {
        preview_pull(preview);
    }

    return G_SOURCE_REMOVE;
}

static void preview_pull(TdcUiPreview *preview)
{
    TdcUiApp *app = preview->app;
    const TdcStateSnapshot *snap;
    TdcPresentation pres;
    TdcPreviewMailbox *mailbox;
    TdcPreviewFrame *frame;
    const TdcPreviewFrameDesc *desc;

    if (app == NULL || app->closing || !preview->active) {
        return;
    }

    snap = tdc_controller_snapshot(app->controller);
    pres = tdc_controller_presentation(app->controller);

    if (!preview_allowed(preview, snap, &pres)) {
        preview_black(preview);
        update_placeholder(preview, snap, &pres);
        return;
    }

    if (preview->pending_frame != NULL) {
        preview->another_frame = true;
        return;
    }

    if (app->backend == NULL || app->backend->vtbl == NULL
        || app->backend->vtbl->preview_mailbox == NULL) {
        preview->failed = true;
        update_placeholder(preview, snap, &pres);
        return;
    }

    mailbox = app->backend->vtbl->preview_mailbox(app->backend);
    if (mailbox == NULL) {
        return;
    }

    frame = tdc_preview_mailbox_acquire(mailbox,
                                         tdc_state_preview_token(snap));

    if (frame == NULL) {
        return;
    }

    desc = tdc_preview_frame_desc(frame);

    if (desc == NULL
        || !tdc_preview_token_same_stream(desc->token,
                                          tdc_state_preview_token(snap))) {
        tdc_preview_frame_unref(frame);
        return;
    }

    if (desc->kind == TDC_PREVIEW_KIND_DMABUF
        && desc->payload.dmabuf.acquire_sync_fd >= 0) {
        /* Fast-path: if the Vulkan SYNC_FD is already signaled when the VSync
         * tick fires, upload immediately in this frame instead of slipping a
         * full 16.6 ms display cycle! */
        struct pollfd pfd = {
            .fd = desc->payload.dmabuf.acquire_sync_fd,
            .events = POLLIN,
            .revents = 0
        };
        int pr = poll(&pfd, 1, 0);
        if (pr > 0 && (pfd.revents & POLLIN) != 0
            && (pfd.revents & (POLLERR | POLLNVAL)) == 0) {
            upload_frame(preview, frame);
            return;
        }

        preview->pending_frame = frame;
        preview->fence_source = g_unix_fd_add_full(
            G_PRIORITY_HIGH,
            desc->payload.dmabuf.acquire_sync_fd,
            G_IO_IN | G_IO_ERR | G_IO_HUP | G_IO_NVAL,
            on_fence_ready,
            preview,
            NULL);

        if (preview->fence_source == 0u) {
            clear_pending(preview);
            preview->failed = true;
            update_placeholder(preview, snap, &pres);
        }

        return;
    }

    upload_frame(preview, frame);
}

static gboolean on_frame_clock_tick(GtkWidget *widget,
                                    GdkFrameClock *frame_clock,
                                    gpointer user_data)
{
    TdcUiPreview *preview = user_data;

    (void)widget;
    (void)frame_clock;

    if (preview == NULL || preview->app == NULL || preview->app->closing
        || !preview->active) {
        if (preview != NULL) {
            preview->tick_id = 0u;
            preview->frame_dirty = false;
        }
        return G_SOURCE_REMOVE;
    }

    trace_flush(preview);
    if (preview->frame_dirty) {
        preview->frame_dirty = false;
        preview_pull(preview);
    }

    if (!preview->frame_dirty) {
        preview->tick_id = 0u;
        return G_SOURCE_REMOVE;
    }

    return G_SOURCE_CONTINUE;
}

static bool visibility_equal(TdcPreviewVisibility a,
                             TdcPreviewVisibility b)
{
    return a.window_visible == b.window_visible
        && a.capture_page_visible == b.capture_page_visible
        && a.minimized == b.minimized
        && a.canvas_size.width == b.canvas_size.width
        && a.canvas_size.height == b.canvas_size.height;
}

static uint32_t physical_dimension(double logical, double scale)
{
    double value = logical * scale;

    if (!isfinite(value) || value <= 0.0) {
        return 0u;
    }

    if (value >= (double)UINT32_MAX) {
        return UINT32_MAX;
    }

    return (uint32_t)(value + 0.5);
}

static gboolean send_visibility(gpointer user_data)
{
    TdcUiPreview *preview = user_data;
    TdcUiApp *app = preview->app;
    const TdcStateSnapshot *snap;
    TdcPreviewVisibility visibility = { 0 };
    TdcCommand cmd = { .kind = TDC_CMD_SET_PREVIEW_VISIBILITY };
    double left;
    double top;
    double width;
    double height;
    double scale = 1.0;

    preview->visibility_source = 0u;

    if (app == NULL || app->closing || app->page_stack == NULL) {
        return G_SOURCE_REMOVE;
    }

    snap = tdc_controller_snapshot(app->controller);

    if (snap->shutting_down) {
        return G_SOURCE_REMOVE;
    }

    visibility.window_visible =
        gtk_widget_get_mapped(GTK_WIDGET(app->window))
        && gtk_widget_get_mapped(preview->root);

    visibility.capture_page_visible =
        gtk_stack_get_visible_child(app->page_stack) == app->capture_page
        && gtk_widget_get_visible(preview->root);

    visibility.minimized = window_minimized(preview);

    if (preview->surface != NULL) {
        scale = gdk_surface_get_scale(preview->surface);
        if (!isfinite(scale) || scale <= 0.0) {
            scale = 1.0;
        }
    }

    if (gtk_widget_get_width(GTK_WIDGET(preview->canvas)) > 0
        && gtk_widget_get_height(GTK_WIDGET(preview->canvas)) > 0) {
        fitted_rect(preview, output_size_for(snap),
                    &left, &top, &width, &height);

        visibility.canvas_size.width = physical_dimension(width, scale);
        visibility.canvas_size.height = physical_dimension(height, scale);
    } else {
        visibility.canvas_size = snap->preview.visibility.canvas_size;
        visibility.window_visible = false;
    }

    if (!visibility.window_visible
        || !visibility.capture_page_visible
        || visibility.minimized) {
        preview_black(preview);
    }

    if (!visibility_equal(visibility, snap->preview.visibility)) {
        cmd.data.preview_visibility = visibility;
        (void)tdc_ui_dispatch(app, &cmd);
    }

    return G_SOURCE_REMOVE;
}

static void preview_queue_visibility(TdcUiPreview *preview)
{
    if (preview->app == NULL || preview->app->closing
        || preview->visibility_source != 0u) {
        return;
    }

    preview->visibility_source =
        g_idle_add_full(G_PRIORITY_HIGH_IDLE, send_visibility,
                        preview, NULL);
}

static void on_surface_changed(GObject *object,
                               GParamSpec *spec,
                               gpointer user_data)
{
    TdcUiPreview *preview = user_data;

    (void)object;
    (void)spec;

    if (window_minimized(preview)) {
        preview_black(preview);
    }

    preview_queue_visibility(preview);
}

static void disconnect_surface(TdcUiPreview *preview)
{
    if (preview->surface != NULL) {
        g_signal_handlers_disconnect_by_data(preview->surface, preview);
        g_clear_object(&preview->surface);
    }
}

static void on_map(GtkWidget *widget, gpointer user_data)
{
    TdcUiPreview *preview = user_data;
    GtkNative *native;
    GdkSurface *surface;

    if (preview->app == NULL) {
        return;
    }

    disconnect_surface(preview);

    native = gtk_widget_get_native(widget);
    surface = native != NULL ? gtk_native_get_surface(native) : NULL;

    if (surface != NULL) {
        preview->surface = g_object_ref(surface);

        g_signal_connect(surface, "notify::scale",
                         G_CALLBACK(on_surface_changed), preview);

        if (GDK_IS_TOPLEVEL(surface)) {
            g_signal_connect(surface, "notify::state",
                             G_CALLBACK(on_surface_changed), preview);
        }
    }

    preview_queue_visibility(preview);
}

static void on_unmap(GtkWidget *widget, gpointer user_data)
{
    TdcUiPreview *preview = user_data;

    (void)widget;

    if (preview->app == NULL) {
        return;
    }

    preview->dragging = false;
    preview_black(preview);
    disconnect_surface(preview);
    preview_queue_visibility(preview);
}

static void on_visible_changed(GObject *object,
                               GParamSpec *spec,
                               gpointer user_data)
{
    TdcUiPreview *preview = user_data;

    (void)object;
    (void)spec;

    if (!gtk_widget_get_visible(preview->root)) {
        preview_black(preview);
    }

    preview_queue_visibility(preview);
}

static void on_resize(GtkDrawingArea *area,
                      int width,
                      int height,
                      gpointer user_data)
{
    (void)area;
    (void)width;
    (void)height;

    preview_queue_visibility(user_data);
}

static void patch_pan(TdcUiPreview *preview, TdcPan pan)
{
    TdcCommand cmd = { .kind = TDC_CMD_PATCH_SETTING };

    if (preview->app == NULL || preview->app->closing) {
        return;
    }

    cmd.data.patch.setting = TDC_SETTING_PAN;
    cmd.data.patch.value.pan = pan;

    (void)tdc_ui_dispatch(preview->app, &cmd);
}

static void apply_view(TdcUiPreview *preview,
                       const TdcComposition *target)
{
    TdcUiApp *app = preview->app;
    const TdcStateSnapshot *snap;
    TdcCommand cmd = { .kind = TDC_CMD_PATCH_SETTING };
    TdcPan pan = target->pan;
    double zoom = target->digital_zoom;

    if (app == NULL || app->closing || app->syncing) {
        return;
    }

    snap = tdc_controller_snapshot(app->controller);

    if (snap->composition.digital_zoom != zoom) {
        cmd.data.patch.setting = TDC_SETTING_DIGITAL_ZOOM;
        cmd.data.patch.value.digital_zoom = zoom;

        if (tdc_ui_dispatch(app, &cmd) != TDC_OK) {
            return;
        }
    }

    snap = tdc_controller_snapshot(app->controller);

    if (snap->composition.pan.x != pan.x
        || snap->composition.pan.y != pan.y) {
        patch_pan(preview, pan);
    }
}

static void zoom_at(TdcUiPreview *preview,
                    TdcNormalizedPoint anchor,
                    double zoom)
{
    const TdcStateSnapshot *snap;
    TdcComposition result;

    if (preview->app == NULL || preview->app->closing
        || preview->app->syncing || !isfinite(zoom)) {
        return;
    }

    snap = tdc_controller_snapshot(preview->app->controller);

    if (tdc_composition_zoom_at(&snap->composition,
                                source_size_for(snap),
                                output_size_for(snap),
                                anchor,
                                clamp_zoom(zoom),
                                &result) == TDC_OK) {
        apply_view(preview, &result);
    }
}

static void zoom_center(TdcUiPreview *preview, double factor)
{
    const TdcStateSnapshot *snap;

    if (preview->app == NULL) {
        return;
    }

    snap = tdc_controller_snapshot(preview->app->controller);

    zoom_at(preview, (TdcNormalizedPoint){ 0.5, 0.5 },
            snap->composition.digital_zoom * factor);
}

static void reset_view(TdcUiPreview *preview)
{
    TdcCommand cmd = { .kind = TDC_CMD_RESET_VIEW };

    if (preview->app != NULL && !preview->app->closing) {
        (void)tdc_ui_dispatch(preview->app, &cmd);
    }
}

static void pan_by(TdcUiPreview *preview, double x, double y)
{
    const TdcStateSnapshot *snap;
    TdcComposition result;

    if (preview->app == NULL || preview->app->closing
        || preview->app->syncing) {
        return;
    }

    snap = tdc_controller_snapshot(preview->app->controller);

    if (tdc_composition_pan_by(&snap->composition,
                               source_size_for(snap),
                               output_size_for(snap),
                               (TdcPan){ x, y },
                               &result) == TDC_OK
        && (result.pan.x != snap->composition.pan.x
            || result.pan.y != snap->composition.pan.y)) {
        patch_pan(preview, result.pan);
    }
}

static bool can_pan(const TdcStateSnapshot *snap)
{
    TdcCompositionRects rects;

    if (tdc_composition_rects(&snap->composition,
                              source_size_for(snap),
                              output_size_for(snap),
                              &rects) != TDC_OK) {
        return false;
    }

    return rects.source.width < 0.999999
        || rects.source.height < 0.999999;
}

static void update_cursor(TdcUiPreview *preview)
{
    const TdcStateSnapshot *snap;
    const char *name = "default";

    if (preview->app == NULL) {
        return;
    }

    snap = tdc_controller_snapshot(preview->app->controller);

    if (preview->dragging) {
        name = preview->drag_pan ? "grabbing" : "ns-resize";
    } else if (preview->active) {
        name = can_pan(snap) ? "grab" : "ns-resize";
    }

    gtk_widget_set_cursor_from_name(GTK_WIDGET(preview->canvas), name);
}

static void on_motion(GtkEventControllerMotion *controller,
                      double x,
                      double y,
                      gpointer user_data)
{
    TdcUiPreview *preview = user_data;

    (void)controller;

    preview->pointer_inside = true;
    preview->pointer_x = x;
    preview->pointer_y = y;
}

static void on_leave(GtkEventControllerMotion *controller,
                     gpointer user_data)
{
    TdcUiPreview *preview = user_data;

    (void)controller;

    preview->pointer_inside = false;
}

static gboolean on_scroll(GtkEventControllerScroll *controller,
                          double dx,
                          double dy,
                          gpointer user_data)
{
    TdcUiPreview *preview = user_data;
    const TdcStateSnapshot *snap;
    TdcNormalizedPoint anchor = { 0.5, 0.5 };
    double delta;

    (void)dx;

    if (preview->app == NULL || !preview->active
        || dy == 0.0 || !isfinite(dy)) {
        return FALSE;
    }

    snap = tdc_controller_snapshot(preview->app->controller);

    if (preview->pointer_inside) {
        anchor = preview_anchor(preview, output_size_for(snap),
                                preview->pointer_x, preview->pointer_y);
    }

    delta = gtk_event_controller_scroll_get_unit(controller)
            == GDK_SCROLL_UNIT_SURFACE
        ? dy / 40.0
        : dy;

    delta = CLAMP(delta, -32.0, 32.0);

    zoom_at(preview, anchor,
            snap->composition.digital_zoom * pow(UI_ZOOM_STEP, -delta));

    return TRUE;
}

static void on_drag_begin(GtkGestureDrag *gesture,
                          double x,
                          double y,
                          gpointer user_data)
{
    TdcUiPreview *preview = user_data;
    const TdcStateSnapshot *snap;
    double left;
    double top;

    if (preview->app == NULL || !preview->active) {
        gtk_gesture_set_state(GTK_GESTURE(gesture),
                              GTK_EVENT_SEQUENCE_DENIED);
        return;
    }

    snap = tdc_controller_snapshot(preview->app->controller);

    preview->drag_start = snap->composition;
    preview->drag_source_size = source_size_for(snap);
    preview->drag_canvas_size = output_size_for(snap);
    preview->drag_anchor = preview_anchor(preview,
                                           preview->drag_canvas_size,
                                           x, y);

    fitted_rect(preview, preview->drag_canvas_size,
                &left, &top,
                &preview->drag_width, &preview->drag_height);

    preview->dragging = true;
    preview->drag_pan = can_pan(snap);
    preview->previous_dx = 0.0;
    preview->previous_dy = 0.0;

    gtk_widget_grab_focus(GTK_WIDGET(preview->canvas));
    update_cursor(preview);
}

static void on_drag_update(GtkGestureDrag *gesture,
                           double dx,
                           double dy,
                           gpointer user_data)
{
    TdcUiPreview *preview = user_data;

    (void)gesture;

    if (preview->app == NULL || !preview->dragging) {
        return;
    }

    if (preview->drag_pan) {
        double delta_x = (dx - preview->previous_dx)
            / MAX(preview->drag_width, 1.0);
        double delta_y = (dy - preview->previous_dy)
            / MAX(preview->drag_height, 1.0);

        preview->previous_dx = dx;
        preview->previous_dy = dy;

        pan_by(preview, delta_x, delta_y);
    } else {
        TdcComposition result;
        double exponent = CLAMP(-dy / 52.0, -32.0, 32.0);
        double zoom = clamp_zoom(preview->drag_start.digital_zoom
                                 * pow(UI_ZOOM_STEP, exponent));

        if (tdc_composition_zoom_at(&preview->drag_start,
                                    preview->drag_source_size,
                                    preview->drag_canvas_size,
                                    preview->drag_anchor,
                                    zoom,
                                    &result) == TDC_OK) {
            apply_view(preview, &result);
        }
    }
}

static void on_drag_end(GtkGestureDrag *gesture,
                        double dx,
                        double dy,
                        gpointer user_data)
{
    TdcUiPreview *preview = user_data;

    (void)gesture;
    (void)dx;
    (void)dy;

    preview->dragging = false;
    update_cursor(preview);
}

static void on_drag_cancel(GtkGesture *gesture,
                           GdkEventSequence *sequence,
                           gpointer user_data)
{
    TdcUiPreview *preview = user_data;

    (void)gesture;
    (void)sequence;

    if (preview->dragging && preview->app != NULL) {
        preview->dragging = false;
        apply_view(preview, &preview->drag_start);
        update_cursor(preview);
    }
}

static void on_click(GtkGestureClick *gesture,
                     int presses,
                     double x,
                     double y,
                     gpointer user_data)
{
    TdcUiPreview *preview = user_data;

    (void)x;
    (void)y;

    if (preview->app == NULL) {
        return;
    }

    gtk_widget_grab_focus(GTK_WIDGET(preview->canvas));

    if (presses == 2) {
        preview->dragging = false;
        gtk_gesture_set_state(GTK_GESTURE(gesture),
                              GTK_EVENT_SEQUENCE_CLAIMED);
        reset_view(preview);
    }
}

static void on_minus(GtkButton *button, gpointer user_data)
{
    (void)button;
    zoom_center(user_data, 1.0 / UI_ZOOM_STEP);
}

static void on_plus(GtkButton *button, gpointer user_data)
{
    (void)button;
    zoom_center(user_data, UI_ZOOM_STEP);
}

static void on_reset(GtkButton *button, gpointer user_data)
{
    (void)button;
    reset_view(user_data);
}

static void on_adjustment(GtkAdjustment *adjustment, gpointer user_data)
{
    TdcUiPreview *preview = user_data;

    if (preview->adjusting || preview->app == NULL
        || preview->app->syncing) {
        return;
    }

    zoom_at(preview, (TdcNormalizedPoint){ 0.5, 0.5 },
            gtk_adjustment_get_value(adjustment));
}

static void on_hide(GtkButton *button, gpointer user_data)
{
    TdcUiPreview *preview = user_data;

    (void)button;

    if (preview->app != NULL) {
        tdc_ui_preview_widget_toggle(preview->app);
    }
}

static void on_retry(GtkButton *button, gpointer user_data)
{
    TdcUiPreview *preview = user_data;

    (void)button;

    if (preview->app == NULL) {
        return;
    }

    preview->failed = false;
    clear_pending(preview);
    clear_texture(preview);

    set_placeholder(preview, "Waiting for a preview frame…", NULL, false);
    preview_queue_visibility(preview);
    preview_pull(preview);
}

static void on_diagnostics(GtkButton *button, gpointer user_data)
{
    TdcUiPreview *preview = user_data;

    (void)button;

    if (preview->app != NULL) {
        tdc_ui_show_diagnostics(preview->app, TDC_STAGE_PREVIEW);
    }
}

static gboolean on_preview_key(GtkEventControllerKey *controller,
                               guint keyval,
                               guint keycode,
                               GdkModifierType state,
                               gpointer user_data)
{
    TdcUiPreview *preview = user_data;
    double step = (state & GDK_SHIFT_MASK) != 0 ? 0.12 : 0.03;

    (void)controller;
    (void)keycode;

    if (preview->app == NULL
        || (state & (GDK_CONTROL_MASK | GDK_ALT_MASK
                     | GDK_SUPER_MASK)) != 0) {
        return FALSE;
    }

    switch (keyval) {
    case GDK_KEY_plus:
    case GDK_KEY_equal:
    case GDK_KEY_KP_Add:
        zoom_center(preview, UI_ZOOM_STEP);
        return TRUE;

    case GDK_KEY_minus:
    case GDK_KEY_KP_Subtract:
        zoom_center(preview, 1.0 / UI_ZOOM_STEP);
        return TRUE;

    case GDK_KEY_0:
    case GDK_KEY_KP_0:
        reset_view(preview);
        return TRUE;

    case GDK_KEY_Left:
        pan_by(preview, -step, 0.0);
        return TRUE;

    case GDK_KEY_Right:
        pan_by(preview, step, 0.0);
        return TRUE;

    case GDK_KEY_Up:
        pan_by(preview, 0.0, -step);
        return TRUE;

    case GDK_KEY_Down:
        pan_by(preview, 0.0, step);
        return TRUE;

    case GDK_KEY_Return:
    case GDK_KEY_KP_Enter:
        gtk_menu_button_popup(preview->zoom_button);
        return TRUE;

    case GDK_KEY_Escape:
        return tdc_ui_preview_widget_cancel_drag(preview->app);

    default:
        return FALSE;
    }
}

static GtkWidget *preview_button(const char *caption,
                                 const char *accessible_name)
{
    GtkWidget *button = gtk_button_new_with_label(caption);

    tdc_ui_set_accessible_name(button, accessible_name);
    gtk_widget_set_tooltip_text(button, accessible_name);
    gtk_widget_add_css_class(button, "td-compact");

    return button;
}

static GtkWidget *build_zoom_popover(TdcUiPreview *preview)
{
    GtkWidget *popover = gtk_popover_new();
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    GtkWidget *heading = gtk_label_new("Output zoom");
    GtkWidget *scale;
    GtkWidget *spin;
    GtkWidget *hint;
    GtkWidget *reset;

    gtk_widget_add_css_class(popover, "td-zoom-popover");
    gtk_widget_add_css_class(heading, "td-section-title");
    gtk_label_set_xalign(GTK_LABEL(heading), 0.0f);

    gtk_box_append(GTK_BOX(box), heading);

    preview->zoom_adjustment =
        gtk_adjustment_new(1.0, 1.0, UI_ZOOM_MAX, 0.01, 0.15, 0.0);

    g_object_ref_sink(preview->zoom_adjustment);

    scale = gtk_scale_new(GTK_ORIENTATION_HORIZONTAL,
                          preview->zoom_adjustment);
    gtk_scale_set_draw_value(GTK_SCALE(scale), FALSE);
    tdc_ui_set_accessible_name(scale, "Output zoom");

    spin = gtk_spin_button_new(preview->zoom_adjustment, 0.01, 2);
    gtk_spin_button_set_numeric(GTK_SPIN_BUTTON(spin), TRUE);
    tdc_ui_set_accessible_name(spin, "Precise output zoom");

    reset = preview_button("Reset zoom and pan", "Reset zoom and pan");
    preview->reset = GTK_BUTTON(reset);

    hint = gtk_label_new("Scroll to zoom. Drag to pan.");
    gtk_widget_add_css_class(hint, "td-secondary");
    gtk_label_set_xalign(GTK_LABEL(hint), 0.0f);

    gtk_box_append(GTK_BOX(box), scale);
    gtk_box_append(GTK_BOX(box), spin);
    gtk_box_append(GTK_BOX(box), reset);
    gtk_box_append(GTK_BOX(box), hint);

    gtk_popover_set_child(GTK_POPOVER(popover), box);

    g_signal_connect(preview->zoom_adjustment, "value-changed",
                     G_CALLBACK(on_adjustment), preview);
    g_signal_connect(reset, "clicked", G_CALLBACK(on_reset), preview);

    return popover;
}

static GtkWidget *build_hud(TdcUiPreview *preview)
{
    GtkWidget *hud = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    GtkWidget *minus = preview_button("−", "Decrease output zoom");
    GtkWidget *plus = preview_button("+", "Increase output zoom");
    GtkWidget *hide = preview_button("Hide", "Hide preview");
    GtkWidget *zoom = gtk_menu_button_new();

    preview->minus = GTK_BUTTON(minus);
    preview->plus = GTK_BUTTON(plus);
    preview->hide = GTK_BUTTON(hide);
    preview->zoom_button = GTK_MENU_BUTTON(zoom);

    gtk_widget_add_css_class(hud, "td-preview-hud");
    gtk_widget_set_halign(hud, GTK_ALIGN_END);
    gtk_widget_set_valign(hud, GTK_ALIGN_CENTER);

    gtk_widget_add_css_class(zoom, "td-zoom-value");
    gtk_menu_button_set_label(preview->zoom_button, "100%");
    gtk_menu_button_set_popover(preview->zoom_button,
                                build_zoom_popover(preview));

    tdc_ui_set_accessible_name(zoom, "Output zoom, 1.00 times");

    gtk_box_append(GTK_BOX(hud), minus);
    gtk_box_append(GTK_BOX(hud), zoom);
    gtk_box_append(GTK_BOX(hud), plus);
    gtk_box_append(GTK_BOX(hud), hide);

    g_signal_connect(minus, "clicked", G_CALLBACK(on_minus), preview);
    g_signal_connect(plus, "clicked", G_CALLBACK(on_plus), preview);
    g_signal_connect(hide, "clicked", G_CALLBACK(on_hide), preview);

    return hud;
}

static void draw_brand_emblem(GtkDrawingArea *area,
                              cairo_t *cr,
                              int width,
                              int height,
                              gpointer user_data)
{
    double side;

    (void)area;
    (void)user_data;

    side = (double)(width < height ? width : height) - 2.0;
    if (side <= 0.0) {
        return;
    }

    tdc_slate_draw_brand_emblem(cr, (double)width * 0.5, (double)height * 0.5, side);
}

static GtkWidget *build_placeholder(TdcUiPreview *preview)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    GtkWidget *brand = gtk_drawing_area_new();
    GtkWidget *title = gtk_label_new("Output preview");
    GtkWidget *description =
        gtk_label_new("Choose a device and start capture.");
    GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *retry = preview_button("Retry preview", "Retry preview");
    GtkWidget *diagnostics =
        preview_button("View diagnostics", "View preview diagnostics");

    preview->title = GTK_LABEL(title);
    preview->description = GTK_LABEL(description);
    preview->failure_actions = actions;

    gtk_drawing_area_set_content_width(GTK_DRAWING_AREA(brand), 60);
    gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(brand), 60);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(brand),
                                   draw_brand_emblem, NULL, NULL);
    gtk_widget_add_css_class(brand, "td-preview-brand");
    gtk_widget_set_halign(brand, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(brand, GTK_ALIGN_CENTER);
    gtk_widget_set_can_target(brand, FALSE);
    gtk_accessible_update_state(GTK_ACCESSIBLE(brand),
                                GTK_ACCESSIBLE_STATE_HIDDEN,
                                TRUE,
                                -1);

    gtk_widget_add_css_class(box, "td-preview-placeholder");
    gtk_widget_add_css_class(title, "td-preview-title");

    gtk_widget_set_halign(box, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
    gtk_widget_set_halign(actions, GTK_ALIGN_CENTER);

    gtk_label_set_wrap(GTK_LABEL(title), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(title), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_justify(GTK_LABEL(title), GTK_JUSTIFY_CENTER);
    gtk_label_set_max_width_chars(GTK_LABEL(title), 36);

    gtk_label_set_wrap(GTK_LABEL(description), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(description), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_justify(GTK_LABEL(description), GTK_JUSTIFY_CENTER);
    gtk_label_set_max_width_chars(GTK_LABEL(description), 44);

    gtk_box_append(GTK_BOX(actions), retry);
    gtk_box_append(GTK_BOX(actions), diagnostics);

    gtk_box_append(GTK_BOX(box), brand);
    gtk_box_append(GTK_BOX(box), title);
    gtk_box_append(GTK_BOX(box), description);
    gtk_box_append(GTK_BOX(box), actions);

    gtk_widget_set_visible(actions, FALSE);

    g_signal_connect(retry, "clicked", G_CALLBACK(on_retry), preview);
    g_signal_connect(diagnostics, "clicked",
                     G_CALLBACK(on_diagnostics), preview);

    return box;
}

static void install_gestures(TdcUiPreview *preview)
{
    GtkWidget *canvas = GTK_WIDGET(preview->canvas);
    GtkEventController *motion = gtk_event_controller_motion_new();
    GtkEventController *scroll = gtk_event_controller_scroll_new(
        GTK_EVENT_CONTROLLER_SCROLL_VERTICAL);
    GtkEventController *keys = gtk_event_controller_key_new();
    GtkGesture *drag = gtk_gesture_drag_new();
    GtkGesture *click = gtk_gesture_click_new();

    preview->drag = GTK_GESTURE_DRAG(drag);

    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(drag),
                                  GDK_BUTTON_PRIMARY);
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click),
                                  GDK_BUTTON_PRIMARY);

    g_signal_connect(motion, "motion", G_CALLBACK(on_motion), preview);
    g_signal_connect(motion, "enter", G_CALLBACK(on_motion), preview);
    g_signal_connect(motion, "leave", G_CALLBACK(on_leave), preview);
    g_signal_connect(scroll, "scroll", G_CALLBACK(on_scroll), preview);
    g_signal_connect(keys, "key-pressed",
                     G_CALLBACK(on_preview_key), preview);

    g_signal_connect(drag, "drag-begin", G_CALLBACK(on_drag_begin), preview);
    g_signal_connect(drag, "drag-update",
                     G_CALLBACK(on_drag_update), preview);
    g_signal_connect(drag, "drag-end", G_CALLBACK(on_drag_end), preview);
    g_signal_connect(drag, "cancel", G_CALLBACK(on_drag_cancel), preview);

    g_signal_connect(click, "pressed", G_CALLBACK(on_click), preview);

    gtk_widget_add_controller(canvas, motion);
    gtk_widget_add_controller(canvas, scroll);
    gtk_widget_add_controller(canvas, keys);
    gtk_widget_add_controller(canvas, GTK_EVENT_CONTROLLER(drag));
    gtk_widget_add_controller(canvas, GTK_EVENT_CONTROLLER(click));

    gtk_gesture_group(drag, click);
}

static void preview_destroy(gpointer user_data)
{
    TdcUiPreview *preview = user_data;

    if (preview->visibility_source != 0u) {
        g_source_remove(preview->visibility_source);
    }

    stop_frame_tick(preview);
    clear_pending(preview);
    disconnect_surface(preview);

    if (preview->app != NULL) {
        preview->app->preview = NULL;
        preview->app->preview_widget = NULL;
    }

    g_clear_object(&preview->texture);
    g_clear_object(&preview->zoom_adjustment);
    g_free(preview);
}

GtkWidget *tdc_ui_preview_widget_create(TdcUiApp *app)
{
    TdcUiPreview *preview;
    GtkWidget *root;
    GtkWidget *header;
    GtkWidget *header_title;
    GtkWidget *body;
    GtkWidget *canvas;
    GtkWidget *picture;

    g_return_val_if_fail(app != NULL, NULL);

    if (app->preview != NULL) {
        return app->preview->root;
    }

    preview = g_new0(TdcUiPreview, 1);
    preview->app = app;

    root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    header_title = gtk_label_new("Output preview");
    body = gtk_overlay_new();
    canvas = gtk_drawing_area_new();
    picture = gtk_picture_new();

    preview->root = root;
    preview->header = header;
    preview->header_title = GTK_LABEL(header_title);
    preview->body = body;
    preview->canvas = GTK_DRAWING_AREA(canvas);
    preview->picture = GTK_PICTURE(picture);

    app->preview = preview;
    app->preview_widget = root;

    g_object_set_data_full(G_OBJECT(root), "td-preview",
                           preview, preview_destroy);

    gtk_widget_add_css_class(root, "td-preview");
    gtk_widget_add_css_class(header, "td-preview-header");
    gtk_widget_add_css_class(header_title, "td-section-title");
    gtk_widget_add_css_class(body, "td-preview-body");
    gtk_widget_add_css_class(canvas, "td-preview-canvas");

    gtk_widget_set_hexpand(root, TRUE);
    gtk_widget_set_vexpand(root, TRUE);

    gtk_widget_set_hexpand(header, TRUE);
    gtk_widget_set_vexpand(header, FALSE);
    gtk_label_set_xalign(preview->header_title, 0.0f);
    gtk_label_set_single_line_mode(preview->header_title, TRUE);
    gtk_label_set_ellipsize(preview->header_title, PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand(header_title, TRUE);
    gtk_widget_set_valign(header_title, GTK_ALIGN_CENTER);

    preview->hud = build_hud(preview);
    gtk_box_append(GTK_BOX(header), header_title);
    gtk_box_append(GTK_BOX(header), preview->hud);

    gtk_widget_set_hexpand(body, TRUE);
    gtk_widget_set_vexpand(body, TRUE);
    gtk_widget_set_size_request(body, 280, 180);

    gtk_widget_set_hexpand(canvas, TRUE);
    gtk_widget_set_vexpand(canvas, TRUE);
    gtk_widget_set_focusable(canvas, TRUE);

    tdc_ui_set_accessible_name(canvas, "Live output preview");

    gtk_accessible_update_property(
        GTK_ACCESSIBLE(canvas),
        GTK_ACCESSIBLE_PROPERTY_DESCRIPTION,
        "Use plus and minus to zoom, arrow keys to pan, "
        "zero to reset, and Enter for precise zoom.",
        -1);

    gtk_drawing_area_set_draw_func(preview->canvas,
                                   draw_black, NULL, NULL);

    gtk_picture_set_can_shrink(preview->picture, TRUE);
    gtk_picture_set_content_fit(preview->picture, GTK_CONTENT_FIT_CONTAIN);

    gtk_widget_set_can_target(picture, FALSE);
    gtk_widget_set_halign(picture, GTK_ALIGN_FILL);
    gtk_widget_set_valign(picture, GTK_ALIGN_FILL);
    gtk_widget_set_hexpand(picture, TRUE);
    gtk_widget_set_vexpand(picture, TRUE);

    gtk_overlay_set_child(GTK_OVERLAY(body), canvas);
    gtk_overlay_add_overlay(GTK_OVERLAY(body), picture);
    gtk_overlay_set_measure_overlay(GTK_OVERLAY(body), picture, FALSE);
    gtk_overlay_set_clip_overlay(GTK_OVERLAY(body), picture, TRUE);

    preview->placeholder = build_placeholder(preview);
    gtk_overlay_add_overlay(GTK_OVERLAY(body), preview->placeholder);
    gtk_overlay_set_measure_overlay(GTK_OVERLAY(body),
                                    preview->placeholder, FALSE);
    gtk_overlay_set_clip_overlay(GTK_OVERLAY(body),
                                 preview->placeholder, TRUE);

    gtk_box_append(GTK_BOX(root), header);
    gtk_box_append(GTK_BOX(root), body);

    install_gestures(preview);

    g_signal_connect(root, "map", G_CALLBACK(on_map), preview);
    g_signal_connect(root, "unmap", G_CALLBACK(on_unmap), preview);
    g_signal_connect(root, "notify::visible",
                     G_CALLBACK(on_visible_changed), preview);
    g_signal_connect(canvas, "resize", G_CALLBACK(on_resize), preview);

    return root;
}

void tdc_ui_preview_widget_sync(TdcUiApp *app,
                                 const TdcStateSnapshot *snap,
                                 const TdcPresentation *pres)
{
    TdcUiPreview *preview;
    TdcPreviewToken token;
    double zoom;
    char *caption;
    char *accessible;
    bool changed;
    bool replaced;
    bool allowed;
    bool hidden;
    bool enabled;

    if (app == NULL || app->preview == NULL || snap == NULL
        || pres == NULL) {
        return;
    }

    preview = app->preview;

    if (preview->app == NULL) {
        return;
    }

    token = tdc_state_preview_token(snap);

    changed = !preview->have_token
        || !tdc_preview_token_equal(token, preview->token);
    /* A zoom or pan step keeps the current picture until the next frame. */
    replaced = !preview->have_token
        || !tdc_preview_token_same_stream(token, preview->token);

    allowed = preview_allowed(preview, snap, pres);
    hidden = snap->preview.hidden;
    enabled = !snap->shutting_down && !app->closing;

    if (!allowed) {
        preview_black(preview);
        preview->failed = false;
        preview->dragging = false;
    } else {
        if (replaced) {
            clear_pending(preview);
            clear_texture(preview);
            preview->failed = false;
        }

        preview->token = token;
        preview->have_token = true;
        preview->active = true;
    }

    zoom = snap->composition.digital_zoom;

    if (!isfinite(zoom)) {
        zoom = TDC_DIGITAL_ZOOM_DEFAULT;
    }

    zoom = clamp_zoom(zoom);

    preview->adjusting = true;
    gtk_adjustment_set_value(preview->zoom_adjustment, zoom);
    preview->adjusting = false;

    caption = g_strdup_printf("%.0f%%", zoom * 100.0);
    accessible = g_strdup_printf("Output zoom, %.2f times", zoom);

    if (strcmp(preview->last_zoom_label, caption) != 0) {
        g_strlcpy(preview->last_zoom_label, caption,
                  sizeof preview->last_zoom_label);
        gtk_menu_button_set_label(preview->zoom_button, caption);
        tdc_ui_set_accessible_name(GTK_WIDGET(preview->zoom_button),
                                   accessible);
        gtk_widget_set_tooltip_text(GTK_WIDGET(preview->zoom_button),
                                    accessible);
    }

    g_free(caption);
    g_free(accessible);

    if (g_strcmp0(gtk_button_get_label(preview->hide),
                  hidden ? "Show" : "Hide") != 0) {
        gtk_button_set_label(preview->hide, hidden ? "Show" : "Hide");
    }

    tdc_ui_set_accessible_name(GTK_WIDGET(preview->hide),
                               hidden ? "Show preview" : "Hide preview");

    gtk_widget_set_tooltip_text(GTK_WIDGET(preview->hide),
                                hidden ? "Show preview" : "Hide preview");

    /* Reclaim preview canvas area when hidden (DEF-10 / UI-G08). */
    gtk_widget_set_visible(preview->body, !hidden);
    gtk_widget_set_vexpand(preview->root, !hidden);
    if (hidden) {
        const char *hidden_title = snap->publication.session_live
            ? "Preview hidden · Virtual outputs continue independently"
            : "Preview hidden";
        gtk_widget_add_css_class(preview->root, "td-preview-collapsed");
        if (g_strcmp0(gtk_label_get_text(preview->header_title),
                      hidden_title) != 0) {
            gtk_label_set_text(preview->header_title, hidden_title);
        }
    } else {
        gtk_widget_remove_css_class(preview->root, "td-preview-collapsed");
        if (g_strcmp0(gtk_label_get_text(preview->header_title),
                      "Output preview") != 0) {
            gtk_label_set_text(preview->header_title, "Output preview");
        }
    }
    tdc_ui_capture_set_preview_hidden(app, hidden);

    gtk_widget_set_visible(GTK_WIDGET(preview->minus), !hidden);
    gtk_widget_set_visible(GTK_WIDGET(preview->zoom_button), !hidden);
    gtk_widget_set_visible(GTK_WIDGET(preview->plus), !hidden);

    gtk_widget_set_sensitive(GTK_WIDGET(preview->hide), enabled);
    gtk_widget_set_sensitive(GTK_WIDGET(preview->zoom_button), enabled);
    gtk_widget_set_sensitive(GTK_WIDGET(preview->minus),
                             enabled && zoom > TDC_DIGITAL_ZOOM_MIN);
    gtk_widget_set_sensitive(GTK_WIDGET(preview->plus),
                             enabled && zoom < UI_ZOOM_MAX);
    gtk_widget_set_sensitive(GTK_WIDGET(preview->reset), enabled);

    bool hidden_changed = !preview->have_hidden || (preview->last_hidden != hidden);
    preview->last_hidden = hidden;
    preview->have_hidden = true;

    update_placeholder(preview, snap, pres);
    update_cursor(preview);

    if (allowed && (replaced || preview->texture == NULL)) {
        preview_pull(preview);
    }

    if (enabled && (!preview->have_token || changed || hidden_changed)) {
        preview_queue_visibility(preview);
    }
}

void tdc_ui_preview_widget_notify_ready(TdcUiApp *app)
{
    if (app == NULL || app->preview == NULL || app->closing) {
        return;
    }
    TdcUiPreview *preview = app->preview;
    if (!preview->active) {
        return;
    }

    /* Pull immediately for the very first frame (zero startup latency + instant
     * test verification) or if no GdkFrameClock is active; steady-state frames
     * align to the Wayland/X11 VSync clock to eliminate display beat judder. */
    if (preview->texture == NULL || preview->root == NULL
        || gtk_widget_get_frame_clock(preview->root) == NULL) {
        preview_pull(preview);
        return;
    }

    preview->frame_dirty = true;
    if (preview->tick_id == 0u) {
        preview->tick_id = gtk_widget_add_tick_callback(
            preview->root, on_frame_clock_tick, preview, NULL);
    }
}

void tdc_ui_preview_widget_update_visibility(TdcUiApp *app)
{
    if (app == NULL || app->preview == NULL || app->closing) {
        return;
    }

    if (app->page_stack != NULL
        && gtk_stack_get_visible_child(app->page_stack)
            != app->capture_page) {
        preview_black(app->preview);
    }

    preview_queue_visibility(app->preview);
}

void tdc_ui_preview_widget_toggle(TdcUiApp *app)
{
    const TdcStateSnapshot *snap;
    TdcCommand cmd = { .kind = TDC_CMD_PATCH_SETTING };

    if (app == NULL || app->closing || app->syncing) {
        return;
    }

    snap = tdc_controller_snapshot(app->controller);

    cmd.data.patch.setting = TDC_SETTING_HIDE_PREVIEW;
    cmd.data.patch.value.bool_value = !snap->preview.hidden;

    if (cmd.data.patch.value.bool_value && app->preview != NULL) {
        preview_black(app->preview);
    }

    (void)tdc_ui_dispatch(app, &cmd);
}

bool tdc_ui_preview_widget_cancel_drag(TdcUiApp *app)
{
    TdcUiPreview *preview;
    TdcComposition original;

    if (app == NULL || app->preview == NULL
        || !app->preview->dragging) {
        return false;
    }

    preview = app->preview;
    original = preview->drag_start;
    preview->dragging = false;

    gtk_event_controller_reset(GTK_EVENT_CONTROLLER(preview->drag));
    apply_view(preview, &original);
    update_cursor(preview);

    return true;
}

void tdc_ui_preview_widget_shutdown(TdcUiApp *app)
{
    TdcUiPreview *preview;

    if (app == NULL || app->preview == NULL) {
        return;
    }

    preview = app->preview;

    if (preview->visibility_source != 0u) {
        g_source_remove(preview->visibility_source);
        preview->visibility_source = 0u;
    }

    preview->dragging = false;
    preview_black(preview);
    disconnect_surface(preview);

    preview->app = NULL;
    app->preview = NULL;
    app->preview_widget = NULL;
}
