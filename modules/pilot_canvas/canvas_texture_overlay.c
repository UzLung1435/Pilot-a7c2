/* Pixel-accurate Live View RGBA4444 texture overlay for external modules
 * (e.g. Multiple Exposure ghost / highlight / shadow / edge overlay).
 *
 * Verified offline against ILCE-6700 2.00 appFw.so (0x019A0220..0x019A0388,
 * 0x01971E20..0x01971E74) and a6700_libObj.so (Unicorn):
 *   1. CreateImageParam(w_aligned16, h, 7) -> uncompressed 16-bit RGBA4444
 *   2. ResourceManager::createImage(&param, &img) -> allocates GRM bitmap + ResID
 *   3. GRM_bitmapWriteLockBits(GraphicsImage::sys_getInternalObject(img.sys_getImageData()), -1, &dst)
 *   4. Copy little-endian u16 0xRGBA pixels -> GRM_bitmapWriteUnlockBits(bmp)
 *   5. ImageElementBase::setImage(sprite, img.getResID(), 0x80)
 *      + Sprite::setRectPos/Size/Color(0, ..., {255,255,255,alpha}) */

#include "pilot_canvas_internal.h"
#include "canvas_scope_trace.h"

#define TEX_OVERLAY_MAX_W 640u
#define TEX_OVERLAY_MAX_H 480u

#define OWNED_LAYER_COUNT 2u

typedef struct {
    PilotPanel *panel;
    PilotCanvasLayer handle;
    int active;
    u16 *staging;
    size_t staging_capacity;
    pthread_mutex_t draw_lock;
    u16 *scratch;
    size_t scratch_capacity;
    u16 width, height;
    int x, y, dst_width, dst_height;
    u8 alpha;
    u64 generation;
    int dirty_full;
    u16 dirty_y0, dirty_y1;

    /* Native ImageData is created and updated on the UI thread. */
    u8 image[256];
    int image_created;
    u16 image_width, image_height;
    u32 image_id;
    u64 uploaded_generation;
    int first_submit;
} CanvasTextureLayer;

static pthread_mutex_t g_tex_lock = PTHREAD_MUTEX_INITIALIZER;
static PilotCanvasLayer g_next_handle;
static CanvasTextureLayer g_legacy_layer;
static CanvasTextureLayer g_owned_layers[OWNED_LAYER_COUNT];
static CanvasTextureLayer g_scope_layer;

static int tex_symbols_ready(void)
{
    return g_sym_ready &&
           g_sym.param_ctor && g_sym.create_image &&
           g_sym.image_ctor && g_sym.image_dtor &&
           g_sym.image_raw && g_sym.image_get_resid &&
           g_sym.gfx_get_internal &&
           g_sym.bmp_write_lock && g_sym.bmp_write_unlock &&
           g_sym.elem_set_image &&
           g_sym.sprite_set_count && g_sym.sprite_rect_pos &&
           g_sym.sprite_rect_size && g_sym.sprite_rect_color;
}

static void tex_destroy_image_ui(CanvasTextureLayer *layer)
{
    if (layer->image_created && g_sym.image_dtor) {
        g_sym.image_dtor(layer->image);
        memset(layer->image, 0, sizeof(layer->image));
    }
    layer->image_created = 0;
    layer->image_width = 0;
    layer->image_height = 0;
    layer->image_id = 0xFFFFFFFFu;
    layer->uploaded_generation = 0;
}

static int tex_ensure_image_ui(CanvasTextureLayer *layer, u16 req_w, u16 req_h)
{
    /* Match Sony's 16-pixel width alignment (appFw.so 0x019A02B8) */
    u16 aligned_w = (u16)((req_w + 15u) & ~15u);
    if (aligned_w == 0u)
        aligned_w = 16u;

    if (layer->image_created && layer->image_width == aligned_w && layer->image_height == req_h)
        return 1;

    tex_destroy_image_ui(layer);

    u8 param[128];
    memset(param, 0, sizeof(param));
    memset(layer->image, 0, sizeof(layer->image));
    g_sym.image_ctor(layer->image);
    (void)g_sym.param_ctor(param, aligned_w, req_h, 7); /* format 7 = RGBA4444 */
    (void)g_sym.create_image(param, layer->image);

    u32 res_id = g_sym.image_get_resid(layer->image);
    if (res_id == 0xFFFFFFFFu) {
        g_sym.image_dtor(layer->image);
        mlogf("CANVAS_TEX createImage(fmt=7 %ux%u) failed res_id=-1",
              (unsigned)aligned_w, (unsigned)req_h);
        return 0;
    }

    layer->image_created = 1;
    layer->image_width = aligned_w;
    layer->image_height = req_h;
    layer->image_id = res_id;
    layer->dirty_full = 1;
    layer->dirty_y0 = 0u;
    layer->dirty_y1 = req_h;
    mlogf("CANVAS_TEX created fmt=7 %ux%u res_id=0x%x",
          (unsigned)aligned_w, (unsigned)req_h, (unsigned)res_id);
    return 1;
}

static void tex_on_render(PilotPanel *panel, PilotCanvas *c)
{
    CanvasTextureLayer *layer = canvas_panel_user_data(panel);
    if (!c || !c->sprite || !g_sym.sprite_set_count)
        return;

    pthread_mutex_lock(&g_tex_lock);
    int active = layer->active;
    u16 src_w  = layer->width;
    u16 src_h  = layer->height;
    int dst_x  = layer->x;
    int dst_y  = layer->y;
    int dst_w  = layer->dst_width;
    int dst_h  = layer->dst_height;
    u8  alpha  = layer->alpha;
    u64 gen    = layer->generation;

    if (!active || !layer->staging || src_w == 0u || src_h == 0u || !tex_symbols_ready()) {
        pthread_mutex_unlock(&g_tex_lock);
        c->rect_count = 0u;
        g_sym.sprite_set_count(c->sprite, 0u);
        return;
    }

    if (!tex_ensure_image_ui(layer, src_w, src_h)) {
        pthread_mutex_unlock(&g_tex_lock);
        c->rect_count = 0u;
        g_sym.sprite_set_count(c->sprite, 0u);
        return;
    }

    if (layer->uploaded_generation != gen) {
        const uint64_t start_us = layer == &g_scope_layer ? canvas_scope_trace_begin() : 0;
        const uint64_t cpu_us = start_us ? canvas_scope_trace_thread_us() : 0;
        void *gfx = g_sym.image_raw(layer->image);
        void *bmp = gfx ? g_sym.gfx_get_internal(gfx) : NULL;
        void *dst = NULL;
        int lock_rc = bmp ? g_sym.bmp_write_lock(bmp, -1, &dst) : -99;
        u16 row_px = layer->image_width;
        if (lock_rc != 0 || !dst) {
            if (lock_rc == 0)
                (void)g_sym.bmp_write_unlock(bmp);
            mlogf("CANVAS_TEX upload failed rc=%d %ux%u", lock_rc, (unsigned)src_w, (unsigned)src_h);
            pthread_mutex_unlock(&g_tex_lock);
            c->rect_count = 0u;
            g_sym.sprite_set_count(c->sprite, 0u);
            return;
        }
        if (g_sym.bmp_get_row_px) {
            u16 queried = 0;
            if (g_sym.bmp_get_row_px(bmp, &queried) == 0 && queried >= src_w)
                row_px = queried;
        }
        size_t dst_stride = (size_t)row_px * sizeof(u16);
        size_t src_stride = (size_t)src_w * sizeof(u16);
        int upload_all = layer->dirty_full || layer->uploaded_generation == 0u ||
                         layer->dirty_y1 <= layer->dirty_y0 || layer->dirty_y1 > src_h;
        u16 copy_y0 = upload_all ? 0u : layer->dirty_y0;
        u16 copy_y1 = upload_all ? src_h : layer->dirty_y1;
        u8 *dp = dst;
        const u8 *sp = (const u8 *)layer->staging;
        for (u16 y = copy_y0; y < copy_y1; ++y) {
            memcpy(dp + (size_t)y * dst_stride, sp + (size_t)y * src_stride, src_stride);
            if (dst_stride > src_stride)
                memset(dp + (size_t)y * dst_stride + src_stride, 0, dst_stride - src_stride);
        }
        (void)g_sym.bmp_write_unlock(bmp);
        layer->uploaded_generation = gen;
        layer->dirty_full = 0;
        layer->dirty_y0 = 0u;
        layer->dirty_y1 = 0u;
        canvas_scope_trace_end("scope_tex_upload", start_us, cpu_us, (int)src_w * (copy_y1 - copy_y0) * 2);
    }
    u32 res_id = layer->image_id;
    PilotCanvasLayer first = layer->first_submit ? layer->handle : 0;
    layer->first_submit = 0;
    pthread_mutex_unlock(&g_tex_lock);

    const uint64_t submit_start = layer == &g_scope_layer ? canvas_scope_trace_begin() : 0;
    const uint64_t submit_cpu = submit_start ? canvas_scope_trace_thread_us() : 0;
    g_sym.sprite_set_count(c->sprite, 0u);
    int set_rc = g_sym.elem_set_image(c->sprite, res_id, 0x80u);
    float pos[2] = { (float)dst_x, (float)dst_y };
    u8 dirty_alpha = (u8)((alpha & 0xFEu) | (gen & 1u));
    u8 color[4] = { 255u, 255u, 255u, dirty_alpha };
    g_sym.sprite_rect_pos(c->sprite, 0u, pos);
    g_sym.sprite_rect_size(c->sprite, 0u, (float)dst_w, (float)dst_h);
    g_sym.sprite_rect_color(c->sprite, 0u, color);
    c->rect_count = 1u;
    g_sym.sprite_set_count(c->sprite, 1u);
    canvas_scope_trace_end("scope_tex_submit", submit_start, submit_cpu, set_rc == 0 ? 1 : set_rc);
    if (first)
        mlogf("CANVAS_LAYER_FIRST handle=%u gen=%llu size=%ux%u set_rc=%d",
              (unsigned)first, (unsigned long long)gen, src_w, src_h, set_rc);
}

void canvas_scope_texture_init(PilotPanel *anchor)
{
    if (!anchor)
        return;
    const PilotPanelDesc desc = {
        .id = "scope_texture", .w = 336, .h = 170, .position_anchor = anchor,
        .user_data = &g_scope_layer,
        .on_render = tex_on_render, .sprite_rect_capacity = 1u,
    };
    g_scope_layer.panel = canvas_panel_register(&desc);
    if (!g_scope_layer.panel)
        mlog("SCOPE_TEXTURE panel registration failed");
}

static void tex_register(CanvasTextureLayer *layer, const char *id, int owned)
{
    PilotPanelDesc desc = {
        .id = id, .w = CANVAS_SCREEN_W, .h = CANVAS_SCREEN_H, .rear_lcd_overlay = 1,
        /* Bind the one-rect sprite during the first host attach. A dirty-frame
         * flush cannot create it; image and pixel storage stay on demand. */
        .user_data = layer, .on_render = tex_on_render,
        .sprite_rect_capacity = owned ? 1u : 0u,
    };
    PilotPanel *panel = canvas_panel_register(&desc);
    pthread_mutex_lock(&g_tex_lock);
    layer->panel = panel;
    pthread_mutex_unlock(&g_tex_lock);
    if (!panel)
        mlogf("CANVAS_TEX register failed id=%s", id);
}

void canvas_texture_overlay_init(void)
{
    static const char *const ids[OWNED_LAYER_COUNT] = {"tex_overlay_1", "tex_overlay_2"};
    tex_register(&g_legacy_layer, "tex_overlay", 0);
    for (size_t i = 0; i < OWNED_LAYER_COUNT; ++i) {
        CanvasTextureLayer *layer = &g_owned_layers[i];
        if (pthread_mutex_init(&layer->draw_lock, NULL) == 0)
            tex_register(layer, ids[i], 1);
        else
            mlogf("CANVAS_TEX draw lock failed id=%s", ids[i]);
    }
}

int canvas_texture_overlay_is_active(void)
{
    pthread_mutex_lock(&g_tex_lock);
    int active = g_legacy_layer.active;
    for (size_t i = 0; i < OWNED_LAYER_COUNT && !active; ++i)
        active = g_owned_layers[i].active;
    pthread_mutex_unlock(&g_tex_lock);
    return active;
}

static PilotStatus shared_create(PilotCanvasLayer *out)
{
    if (!out)
        return PILOT_STATUS_INVALID_ARGUMENT;
    *out = 0;
    PilotStatus status = PILOT_STATUS_NOT_FOUND;
    pthread_mutex_lock(&g_tex_lock);
    for (size_t i = 0; i < OWNED_LAYER_COUNT; ++i) {
        CanvasTextureLayer *layer = &g_owned_layers[i];
        if (!layer->panel)
            continue;
        if (layer->handle) {
            status = PILOT_STATUS_CONFLICT;
            continue;
        }
        layer->handle = ++g_next_handle;
        layer->first_submit = 1;
        *out = layer->handle;
        status = PILOT_STATUS_OK;
        break;
    }
    pthread_mutex_unlock(&g_tex_lock);
    return status;
}

static CanvasTextureLayer *find_layer(PilotCanvasLayer handle)
{
    if (!handle)
        return NULL;
    pthread_mutex_lock(&g_tex_lock);
    CanvasTextureLayer *layer = NULL;
    for (size_t i = 0; i < OWNED_LAYER_COUNT; ++i) {
        if (g_owned_layers[i].handle == handle) {
            layer = &g_owned_layers[i];
            break;
        }
    }
    pthread_mutex_unlock(&g_tex_lock);
    return layer;
}

static int valid_frame(const PilotCanvasLayerFrame *frame)
{
    return frame && frame->width && frame->height &&
           frame->width <= TEX_OVERLAY_MAX_W && frame->height <= TEX_OVERLAY_MAX_H;
}

static void set_frame_locked(CanvasTextureLayer *layer, const PilotCanvasLayerFrame *frame,
                             int dst_width, int dst_height)
{
    layer->width = frame->width;
    layer->height = frame->height;
    layer->x = frame->x;
    layer->y = frame->y;
    layer->dst_width = dst_width;
    layer->dst_height = dst_height;
    layer->alpha = frame->alpha;
    layer->active = 1;
    ++layer->generation;
}

static int reserve_pixels(u16 **buffer, size_t *capacity, size_t bytes)
{
    if (bytes <= *capacity)
        return 1;
    u16 *new_buffer = realloc(*buffer, bytes);
    if (!new_buffer)
        return 0;
    *buffer = new_buffer;
    *capacity = bytes;
    return 1;
}

static PilotStatus tex_blit(CanvasTextureLayer *layer, PilotCanvasLayer handle,
                            const PilotCanvasLayerFrame *frame, const u16 *pixels,
                            size_t stride, int dst_width, int dst_height)
{
    if (!valid_frame(frame) || !pixels || stride < frame->width ||
        stride > SIZE_MAX / sizeof(*pixels) / frame->height || dst_width <= 0 || dst_height <= 0)
        return PILOT_STATUS_INVALID_ARGUMENT;

    size_t bytes = (size_t)frame->width * frame->height * sizeof(*pixels);
    pthread_mutex_lock(&g_tex_lock);
    if (layer->handle != handle) {
        pthread_mutex_unlock(&g_tex_lock);
        return PILOT_STATUS_NOT_FOUND;
    }
    if (!reserve_pixels(&layer->staging, &layer->staging_capacity, bytes)) {
        pthread_mutex_unlock(&g_tex_lock);
        return PILOT_STATUS_SYSTEM;
    }
    if (stride == frame->width) {
        memcpy(layer->staging, pixels, bytes);
    } else {
        for (u16 row = 0; row < frame->height; ++row)
            memcpy(layer->staging + (size_t)row * frame->width, pixels + (size_t)row * stride,
                   (size_t)frame->width * sizeof(*pixels));
    }
    layer->dirty_full = 1;
    layer->dirty_y0 = 0u;
    layer->dirty_y1 = frame->height;
    set_frame_locked(layer, frame, dst_width, dst_height);
    PilotPanel *panel = layer->panel;
    pthread_mutex_unlock(&g_tex_lock);
    canvas_panel_invalidate(panel, 0);
    return PILOT_STATUS_OK;
}

static PilotStatus shared_blit_rect(PilotCanvasLayer handle,
                                    const PilotCanvasLayerFrame *frame,
                                    const u16 *pixels, size_t stride,
                                    int dirty_x, int dirty_y,
                                    int dirty_w, int dirty_h)
{
    if (!valid_frame(frame) || !pixels || stride < frame->width ||
        stride > SIZE_MAX / sizeof(*pixels) / frame->height) {
        return PILOT_STATUS_INVALID_ARGUMENT;
    }

    int dx0 = dirty_x < 0 ? 0 : dirty_x;
    int dy0 = dirty_y < 0 ? 0 : dirty_y;
    int dx1 = dirty_x + dirty_w;
    int dy1 = dirty_y + dirty_h;
    if (dirty_w <= 0 || dirty_h <= 0)
        return PILOT_STATUS_OK;
    if (dx1 > (int)frame->width) dx1 = (int)frame->width;
    if (dy1 > (int)frame->height) dy1 = (int)frame->height;
    if (dx0 >= dx1 || dy0 >= dy1)
        return PILOT_STATUS_OK;

    CanvasTextureLayer *layer = find_layer(handle);
    if (!layer)
        return PILOT_STATUS_NOT_FOUND;

    size_t bytes = (size_t)frame->width * frame->height * sizeof(*pixels);
    pthread_mutex_lock(&g_tex_lock);
    if (layer->handle != handle) {
        pthread_mutex_unlock(&g_tex_lock);
        return PILOT_STATUS_NOT_FOUND;
    }
    int need_full = !layer->active || !layer->staging ||
                    layer->width != frame->width || layer->height != frame->height ||
                    layer->staging_capacity < bytes;
    if (!reserve_pixels(&layer->staging, &layer->staging_capacity, bytes)) {
        pthread_mutex_unlock(&g_tex_lock);
        return PILOT_STATUS_SYSTEM;
    }
    if (need_full) {
        if (stride == frame->width) {
            memcpy(layer->staging, pixels, bytes);
        } else {
            for (u16 row = 0; row < frame->height; ++row)
                memcpy(layer->staging + (size_t)row * frame->width,
                       pixels + (size_t)row * stride,
                       (size_t)frame->width * sizeof(*pixels));
        }
        layer->dirty_full = 1;
        layer->dirty_y0 = 0u;
        layer->dirty_y1 = frame->height;
    } else {
        size_t span_bytes = (size_t)(dx1 - dx0) * sizeof(*pixels);
        for (int row = dy0; row < dy1; ++row) {
            memcpy(layer->staging + (size_t)row * frame->width + (size_t)dx0,
                   pixels + (size_t)row * stride + (size_t)dx0,
                   span_bytes);
        }
        if (layer->uploaded_generation == layer->generation) {
            layer->dirty_y0 = (u16)dy0;
            layer->dirty_y1 = (u16)dy1;
        } else {
            if ((u16)dy0 < layer->dirty_y0) layer->dirty_y0 = (u16)dy0;
            if ((u16)dy1 > layer->dirty_y1) layer->dirty_y1 = (u16)dy1;
        }
    }
    set_frame_locked(layer, frame, frame->width, frame->height);
    PilotPanel *panel = layer->panel;
    pthread_mutex_unlock(&g_tex_lock);
    canvas_panel_invalidate(panel, 0);
    return PILOT_STATUS_OK;
}

static PilotStatus shared_blit(PilotCanvasLayer handle, const PilotCanvasLayerFrame *frame,
                               const u16 *pixels, size_t stride)
{
    if (!valid_frame(frame))
        return PILOT_STATUS_INVALID_ARGUMENT;
    CanvasTextureLayer *layer = find_layer(handle);
    if (!layer)
        return PILOT_STATUS_NOT_FOUND;
    return tex_blit(layer, handle, frame, pixels, stride, frame->width, frame->height);
}

PilotStatus canvas_scope_texture_publish(u16 w, u16 h, const u16 *pixels)
{
    if (!g_scope_layer.panel || !tex_symbols_ready())
        return PILOT_STATUS_NOT_FOUND;
    const PilotCanvasLayerFrame frame = {.width = w, .height = h, .alpha = 255u};
    return tex_blit(&g_scope_layer, 0, &frame, pixels, w, w, h);
}

void canvas_scope_texture_hide(void)
{
    pthread_mutex_lock(&g_tex_lock);
    PilotPanel *panel = g_scope_layer.active ? g_scope_layer.panel : NULL;
    g_scope_layer.active = 0;
    pthread_mutex_unlock(&g_tex_lock);
    if (panel)
        canvas_panel_invalidate(panel, 0);
}

/* Lock order: a slot's draw lock, then g_tex_lock. The native renderer takes
 * only g_tex_lock, so it can consume a previous frame while the caller paints. */
static CanvasTextureLayer *lock_layer(PilotCanvasLayer handle)
{
    CanvasTextureLayer *layer = find_layer(handle);
    if (!layer)
        return NULL;
    pthread_mutex_lock(&layer->draw_lock);
    pthread_mutex_lock(&g_tex_lock);
    if (layer->handle != handle) {
        pthread_mutex_unlock(&g_tex_lock);
        pthread_mutex_unlock(&layer->draw_lock);
        return NULL;
    }
    return layer;
}

static PilotStatus shared_draw(PilotCanvasLayer handle, const PilotCanvasLayerFrame *frame,
                               PilotCanvasLayerDrawFn paint, void *user)
{
    if (!valid_frame(frame) || !paint)
        return PILOT_STATUS_INVALID_ARGUMENT;
    PilotCanvasLayerFrame placement = *frame;
    CanvasTextureLayer *layer = lock_layer(handle);
    if (!layer)
        return PILOT_STATUS_NOT_FOUND;
    pthread_mutex_unlock(&g_tex_lock);

    size_t bytes = (size_t)placement.width * placement.height * sizeof(u16);
    if (!reserve_pixels(&layer->scratch, &layer->scratch_capacity, bytes)) {
        pthread_mutex_unlock(&layer->draw_lock);
        return PILOT_STATUS_SYSTEM;
    }
    memset(layer->scratch, 0, bytes);
    paint(layer->scratch, placement.width, placement.height, user);

    pthread_mutex_lock(&g_tex_lock);
    u16 *previous = layer->staging;
    size_t previous_capacity = layer->staging_capacity;
    layer->staging = layer->scratch;
    layer->staging_capacity = layer->scratch_capacity;
    layer->scratch = previous;
    layer->scratch_capacity = previous_capacity;
    layer->dirty_full = 1;
    layer->dirty_y0 = 0u;
    layer->dirty_y1 = placement.height;
    set_frame_locked(layer, &placement, placement.width, placement.height);
    PilotPanel *panel = layer->panel;
    pthread_mutex_unlock(&g_tex_lock);
    pthread_mutex_unlock(&layer->draw_lock);
    canvas_panel_invalidate(panel, 0);
    return PILOT_STATUS_OK;
}

static PilotStatus shared_hide(PilotCanvasLayer handle, int destroy)
{
    CanvasTextureLayer *layer = lock_layer(handle);
    if (!layer)
        return PILOT_STATUS_NOT_FOUND;
    layer->active = 0;
    layer->dirty_full = 1;
    layer->dirty_y0 = 0u;
    layer->dirty_y1 = 0u;
    if (destroy) {
        layer->handle = 0;
        free(layer->staging);
        free(layer->scratch);
        layer->staging = layer->scratch = NULL;
        layer->staging_capacity = layer->scratch_capacity = 0;
    }
    PilotPanel *panel = layer->panel;
    pthread_mutex_unlock(&g_tex_lock);
    pthread_mutex_unlock(&layer->draw_lock);
    canvas_panel_invalidate(panel, 0);
    return PILOT_STATUS_OK;
}

static PilotStatus shared_clear(PilotCanvasLayer handle) { return shared_hide(handle, 0); }
static PilotStatus shared_destroy(PilotCanvasLayer handle) { return shared_hide(handle, 1); }

__attribute__((visibility("default")))
const PilotSharedCanvas *pilot_shared_canvas_v1(void)
{
    static const PilotSharedCanvas canvas = {
        .create = shared_create, .draw = shared_draw, .blit = shared_blit,
        .clear = shared_clear, .destroy = shared_destroy,
    };
    return &canvas;
}

__attribute__((visibility("default")))
const PilotSharedCanvasExt *pilot_shared_canvas_ext_v1(void)
{
    static const PilotSharedCanvasExt ext = {
        .struct_size = sizeof(PilotSharedCanvasExt),
        .blit_rect = shared_blit_rect,
    };
    return &ext;
}
__attribute__((visibility("default")))
PilotStatus pilot_canvas_overlay_set_rgba4444_v1(
    const uint16_t *rgba4444, uint16_t src_w, uint16_t src_h,
    int dst_x, int dst_y, int dst_w, int dst_h, uint8_t alpha)
{
    const PilotCanvasLayerFrame frame = {.x = dst_x, .y = dst_y, .width = src_w, .height = src_h, .alpha = alpha};
    return tex_blit(&g_legacy_layer, 0, &frame, rgba4444, src_w, dst_w, dst_h);
}

__attribute__((visibility("default")))
PilotStatus pilot_canvas_overlay_clear_v1(void)
{
    pthread_mutex_lock(&g_tex_lock);
    g_legacy_layer.active = 0;
    PilotPanel *panel = g_legacy_layer.panel;
    pthread_mutex_unlock(&g_tex_lock);
    canvas_panel_invalidate(panel, 0);
    return PILOT_STATUS_OK;
}
