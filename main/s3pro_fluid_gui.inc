// Included by gui.c: every render and state mutation is serialized by gui_mutex.
// This widget is registered only for the permanent, button-free home screen.
#include "s3pro_fluid_model.h"

static gui_activity_t* fluid_home;
static gui_view_node_t* fluid_area;
static const char* fluid_labels[S3PRO_FLUID_COUNT];
static s3pro_fluid_model_t fluid;
static bool fluid_active, fluid_dirty, fluid_open_pending;

void gui_s3pro_fluid_register(gui_activity_t* act, gui_view_node_t* area)
{
    JADE_ASSERT(act && area && !act->selectables);
    JADE_SEMAPHORE_TAKE(gui_mutex);
    JADE_ASSERT(!fluid_home);
    fluid_home = act;
    fluid_area = area;
    JADE_SEMAPHORE_GIVE(gui_mutex);
}
void gui_s3pro_fluid_set_labels(const char* const labels[5])
{
    JADE_SEMAPHORE_TAKE(gui_mutex);
    for (int i = 0; i < S3PRO_FLUID_COUNT; ++i) { fluid_labels[i] = labels[i]; }
    fluid = (s3pro_fluid_model_t){ 0 };
    fluid_dirty = true;
    fluid_open_pending = false;
    JADE_SEMAPHORE_GIVE(gui_mutex);
}
static void fluid_activity_changed(void)
{
    const bool active = current_activity && current_activity == fluid_home;
    s3pro_fluid_cancel(&fluid);
    // Never preserve an unfinished gesture across a screen change.
    fluid.pos = fluid.target;
    s3pro_fluid_normalize(&fluid);
    fluid_open_pending = false;
    fluid_dirty = true;
    __atomic_store_n(&fluid_active, active, __ATOMIC_RELEASE);
}
void gui_s3pro_fluid_move(int dir)
{
    JADE_SEMAPHORE_TAKE(gui_mutex);
    if (current_activity && current_activity == fluid_home && !fluid_open_pending) {
        s3pro_fluid_step(&fluid, dir < 0 ? -1 : 1);
        fluid_dirty = true;
    }
    JADE_SEMAPHORE_GIVE(gui_mutex);
}
// Only the main dashboard consumes these indexes, never a confirmation screen.
int gui_s3pro_fluid_open(bool touch)
{
    int index = -1;
    JADE_SEMAPHORE_TAKE(gui_mutex);
    if (current_activity && current_activity == fluid_home && s3pro_fluid_settled(&fluid)
        && (touch ? fluid_open_pending : !fluid_open_pending)) {
        index = s3pro_fluid_wrap(s3pro_fluid_round(fluid.pos));
    }
    if (touch) { fluid_open_pending = false; }
    JADE_SEMAPHORE_GIVE(gui_mutex);
    return index;
}
static int fluid_pitch(const dispWin_t* a) { return (a->x2 - a->x1) * 38 / 100; }
static void fluid_rect(const dispWin_t* a, int x, int y, int w, int h, color_t color)
{
    int right = x + w, bottom = y + h;
    if (x < a->x1) { x = a->x1; }
    if (y < a->y1) { y = a->y1; }
    if (right > a->x2) { right = a->x2; }
    if (bottom > a->y2) { bottom = a->y2; }
    if (right > x && bottom > y) { display_fill_rect(x, y, right - x, bottom - y, color); }
}
// RGB565 values in Jade's display buffer are byte-swapped. Blend channels in
// native RGB565, then swap back; blending packed 16-bit integers is incorrect.
static uint16_t fluid_swap565(uint16_t c) { return (uint16_t)((c << 8) | (c >> 8)); }
static color_t fluid_mix(color_t from, color_t to, unsigned alpha)
{
    const uint16_t a = fluid_swap565(from), b = fluid_swap565(to);
    const unsigned inv = 255 - alpha;
    const unsigned r = (((a >> 11) * inv + (b >> 11) * alpha + 127) / 255) << 11;
    const unsigned g = ((((a >> 5) & 63) * inv + ((b >> 5) & 63) * alpha + 127) / 255) << 5;
    const unsigned bl = ((a & 31) * inv + (b & 31) * alpha + 127) / 255;
    return fluid_swap565((uint16_t)(r | g | bl));
}

// A borrowed framebuffer pointer is valid only on the GUI task, under its
// existing mutex and before display_flush(). The non-framebuffer path uses
// the existing clipped display API. No extra framebuffer, heap or DMA buffer.
static color_t* fluid_framebuffer(void)
{
#ifdef CONFIG_DISPLAY_FULL_FRAME_BUFFER
    return display_hw_get_buffer();
#else
    return NULL;
#endif
}
static void fluid_alpha_pixel(const dispWin_t* a, color_t* fb, int x, int y, color_t ink, unsigned alpha, color_t bg)
{
    if (!alpha || x < a->x1 || x >= a->x2 || y < a->y1 || y >= a->y2) { return; }
#ifdef CONFIG_DISPLAY_FULL_FRAME_BUFFER
    if (fb && x >= GUI_DISPLAY_WINDOW.x1 && x < GUI_DISPLAY_WINDOW.x2
        && y >= GUI_DISPLAY_WINDOW.y1 && y < GUI_DISPLAY_WINDOW.y2) {
        const size_t offset = (size_t)(y - GUI_DISPLAY_WINDOW.y1) * CONFIG_DISPLAY_WIDTH + x - GUI_DISPLAY_WINDOW.x1;
        // Both logical bounds and the physical framebuffer extent are checked.
        if (offset < (size_t)CONFIG_DISPLAY_WIDTH * CONFIG_DISPLAY_HEIGHT) {
            fb[offset] = alpha >= 255 ? ink : fluid_mix(fb[offset], ink, alpha);
        }
        return;
    }
#else
    (void)fb;
#endif
    fluid_rect(a, x, y, 1, 1, alpha >= 255 ? ink : fluid_mix(bg, ink, alpha));
}

// Four subpixels in each dimension for clean, smoothly rounded panel edges.
static unsigned fluid_corner_alpha(int x, int y, int radius)
{
    // The home cards always use radius 13. Exact precomputed 4x4 coverage.
    static const uint8_t coverage13[13][13] = {
    { 0, 0, 0, 0, 0, 0, 0, 0, 48, 128, 191, 239, 255 },
    { 0, 0, 0, 0, 0, 0, 64, 191, 255, 255, 255, 255, 255 },
    { 0, 0, 0, 0, 16, 143, 255, 255, 255, 255, 255, 255, 255 },
    { 0, 0, 0, 16, 207, 255, 255, 255, 255, 255, 255, 255, 255 },
    { 0, 0, 16, 207, 255, 255, 255, 255, 255, 255, 255, 255, 255 },
    { 0, 0, 143, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 },
    { 0, 64, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 },
    { 0, 191, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 },
    { 48, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 },
    { 128, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 },
    { 191, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 },
    { 239, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 },
    { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 },
    };
    if (radius == 13 && (unsigned)x < 13 && (unsigned)y < 13) {
        return coverage13[y][x];
    }
    const int r = radius * 8;
    unsigned covered = 0;
    for (int sy = 1; sy < 8; sy += 2) {
        for (int sx = 1; sx < 8; sx += 2) {
            const int dx = r - x * 8 - sx, dy = r - y * 8 - sy;
            if (dx * dx + dy * dy <= r * r) { ++covered; }
        }
    }
    return (covered * 255 + 8) / 16;
}
static color_t fluid_row_color(color_t top, color_t bottom, int row, int height)
{
    if (row <= 0 || height <= 1) { return top; }
    if (row >= height - 1) { return bottom; }
    return fluid_mix(top, bottom, (unsigned)(row * 255 / (height - 1)));
}
// Two-by-two ordered dithering distributes fractional RGB565 channel levels
// over nearby pixels instead of making visible horizontal bands. It uses no
// storage and only runs on the existing buffered S3 Pro display.
static color_t fluid_dither_row(color_t top, color_t bottom, int row, int height, unsigned phase)
{
    const uint16_t a = fluid_swap565(top), b = fluid_swap565(bottom);
    const unsigned den = (unsigned)(height - 1);
    const unsigned t = (unsigned)row;
    if (!den) { return top; }
    const unsigned r = (((a >> 11) * (den - t) + (b >> 11) * t) * 8 + phase * den) / (8 * den);
    const unsigned g = ((((a >> 5) & 63) * (den - t) + ((b >> 5) & 63) * t) * 8 + phase * den) / (8 * den);
    const unsigned bl = (((a & 31) * (den - t) + (b & 31) * t) * 8 + phase * den) / (8 * den);
    return fluid_swap565((uint16_t)((r << 11) | (g << 5) | bl));
}
static void fluid_gradient_span(const dispWin_t* a, color_t* fb, int x, int y, int w, color_t c0, color_t c1)
{
#ifdef CONFIG_DISPLAY_FULL_FRAME_BUFFER
    if (fb && c0 != c1 && y >= a->y1 && y < a->y2 && y >= GUI_DISPLAY_WINDOW.y1 && y < GUI_DISPLAY_WINDOW.y2) {
        int left = x < a->x1 ? a->x1 : x;
        int right = x+w > a->x2 ? a->x2 : x+w;
        if (left < GUI_DISPLAY_WINDOW.x1) { left = GUI_DISPLAY_WINDOW.x1; }
        if (right > GUI_DISPLAY_WINDOW.x2) { right = GUI_DISPLAY_WINDOW.x2; }
        if (right <= left) { return; }
        const size_t start = (size_t)(y-GUI_DISPLAY_WINDOW.y1)*CONFIG_DISPLAY_WIDTH + left-GUI_DISPLAY_WINDOW.x1;
        if (start + (size_t)(right-left) <= (size_t)CONFIG_DISPLAY_WIDTH*CONFIG_DISPLAY_HEIGHT) {
            color_t* out = fb + start;
            for (int col = left; col < right; ++col) { *out++ = col & 1 ? c1 : c0; }
        }
        return;
    }
#else
    (void)fb;
    (void)c1;
#endif
    fluid_rect(a, x, y, w, 1, c0);
}

static void fluid_panel(const dispWin_t* a, color_t* fb, int x, int y, int w, int h, int r, color_t top, color_t bottom)
{
    if (w <= 2 * r || h <= 2 * r) { return; }
    for (int row = 0; row < h; ++row) {
        const int cy = y + row;
        if (cy < a->y1 || cy >= a->y2) { continue; }
        const color_t color = fluid_row_color(top, bottom, row, h);
        const color_t c0 = fb ? fluid_dither_row(top, bottom, row, h, cy & 1 ? 7 : 1) : color;
        const color_t c1 = fb ? fluid_dither_row(top, bottom, row, h, cy & 1 ? 3 : 5) : color;
        const int corner = row < h / 2 ? row : h - 1 - row;
        if (corner >= r) {
            fluid_gradient_span(a, fb, x, cy, w, c0, c1);
            continue;
        }
        fluid_gradient_span(a, fb, x + r, cy, w - 2 * r, c0, c1);
        for (int i = 0; i < r; ++i) {
            const unsigned alpha = fluid_corner_alpha(i, corner, r);
            const int xl = x+i, xr = x+w-1-i;
            fluid_alpha_pixel(a, fb, xl, cy, xl & 1 ? c1 : c0, alpha, TFT_BLACK);
            fluid_alpha_pixel(a, fb, xr, cy, xr & 1 ? c1 : c0, alpha, TFT_BLACK);
        }
    }
}

#include "s3pro_fluid_art.h"
static unsigned fluid_mask_sample(const fluid_mask_t* m, unsigned x, unsigned y)
{
    const size_t i = (size_t)y * m->width + x;
    const uint8_t packed = m->coverage[i / 2];
    return i & 1 ? packed & 15 : packed >> 4;
}
// Resampling antialiased 64x64 original line art and rasterized text masks, not
// enlarging a low-resolution bitmap. Bilinear coverage stays smooth as cards scale.
static void fluid_mask_draw(const dispWin_t* a, color_t* fb, const fluid_mask_t* m, int x, int y, int w, int h,
    color_t ink, int panel_y, int panel_h, color_t top, color_t bottom)
{
    if (w <= 0 || h <= 0 || !m->width || !m->height) { return; }
    const unsigned stepx = w > 1 ? ((unsigned)(m->width - 1) << 8) / (unsigned)(w - 1) : 0;
    const unsigned stepy = h > 1 ? ((unsigned)(m->height - 1) << 8) / (unsigned)(h - 1) : 0;
    for (int row = 0; row < h; ++row) {
        if (y + row < a->y1 || y + row >= a->y2) { continue; }
        const unsigned fy = (unsigned)row * stepy, sy = fy >> 8, wy = fy & 255;
        const unsigned sy1 = sy + 1 < m->height ? sy + 1 : sy;
        const color_t bg = fluid_row_color(top, bottom, y + row - panel_y, panel_h);
        for (int col = 0; col < w; ++col) {
            if (x + col < a->x1 || x + col >= a->x2) { continue; }
            const unsigned fx = (unsigned)col * stepx, sx = fx >> 8, wx = fx & 255;
            const unsigned sx1 = sx + 1 < m->width ? sx + 1 : sx;
            const unsigned n0 = fluid_mask_sample(m, sx, sy) * (256 - wx) + fluid_mask_sample(m, sx1, sy) * wx;
            const unsigned n1 = fluid_mask_sample(m, sx, sy1) * (256 - wx) + fluid_mask_sample(m, sx1, sy1) * wx;
            const unsigned alpha = ((n0 * (256 - wy) + n1 * wy) * 17 + 32768) >> 16;
            fluid_alpha_pixel(a, fb, x + col, y + row, ink, alpha, bg);
        }
    }
}
static const fluid_mask_t* fluid_find_label(const char* label)
{
    for (size_t i = 0; i < sizeof(fluid_label_masks) / sizeof(fluid_label_masks[0]); ++i) {
        if (!strcmp(label, fluid_label_masks[i].text)) { return &fluid_label_masks[i].mask; }
    }
    return NULL;
}
static void fluid_card(const dispWin_t* a, color_t* fb, int index, int center, int pitch, int distance)
{
    const int focus = distance >= S3PRO_FLUID_UNIT ? 0 : S3PRO_FLUID_UNIT - distance;
    const unsigned emphasis = (unsigned)focus * 255 / S3PRO_FLUID_UNIT;
    const int width = pitch - 26 + focus * 25 / S3PRO_FLUID_UNIT;
    const int available = a->y2 - a->y1 - 17;
    const int height = available * (84 + focus * 16 / S3PRO_FLUID_UNIT) / 100;
    const int x = center - width / 2, y = a->y1 + (available - height) / 2;
    if (x + width <= a->x1 || x >= a->x2 || height < 55 || width < 36) { return; }

    // Preserve all five original Jade themes. The center card is a solid,
    // colorful Jade surface, not a dark tile with a colored outline.
    const color_t theme = gui_get_highlight_color();
    const color_t muted = fluid_mix(GUI_BLOCKSTREAM_UNHIGHTLIGHTED_DEFAULT, theme, 46);
    const color_t base = fluid_mix(muted, theme, emphasis);
    const color_t top = fluid_mix(base, TFT_WHITE, 20);
    const color_t bottom = fluid_mix(base, TFT_BLACK, 55);
    const color_t ink = fluid_mix(TFT_LIGHTGREY, TFT_WHITE, 128 + emphasis / 2);
    fluid_panel(a, fb, x, y, width, height, 13, top, bottom);

    const int icon_size = 39 + 15 * focus / S3PRO_FLUID_UNIT;
    const int icon_y = y + (height - icon_size - 29) / 2;
    fluid_mask_draw(a, fb, &fluid_icon_masks[index], center - icon_size / 2, icon_y, icon_size, icon_size,
        ink, y, height, top, bottom);
    const char* label = fluid_labels[index];
    const fluid_mask_t* text = fluid_find_label(label);
    if (text) {
        int th = 19 + 7 * focus / S3PRO_FLUID_UNIT;
        int tw = text->width * th / text->height;
        if (tw > width - 16) { tw = width - 16; th = text->height * tw / text->width; }
        fluid_mask_draw(a, fb, text, center - tw / 2, y + height - th - 9, tw, th,
            ink, y, height, top, bottom);
    } else {
        // A future/unknown label remains readable without regenerating art.
        display_set_font(DEJAVU18_FONT);
        const int tw = display_get_string_width(label);
        if (tw < width - 12 && center - tw/2 >= a->x1 && center + (tw+1)/2 < a->x2) {
            dispWin_t box = *a;
            box.x1 = center - tw/2; box.x2 = center + (tw+1)/2 + 1;
            box.y1 = y + height - 30; box.y2 = y + height - 5;
            _fg = ink;
            display_print_in_area(label, 0, 0, &box, false);
        }
    }
}
static bool fluid_update(void)
{
    if (current_activity != fluid_home || !fluid_area || !fluid_labels[0] || fluid_area->is_first_render) { return false; }
    const bool moved = s3pro_fluid_tick(&fluid);
    if (!fluid_dirty && !moved) { return false; }
    fluid_dirty = false;
    const dispWin_t* a = &fluid_area->padded_constraints;
    const int pitch = fluid_pitch(a), center = (a->x1 + a->x2)/2;
    if (pitch <= 0) { return false; }
    fluid_rect(a, a->x1, a->y1, a->x2-a->x1, a->y2-a->y1, TFT_BLACK);
    color_t* fb = fluid_framebuffer();
    const int nearest = s3pro_fluid_round(fluid.pos);
    for (int offset = -2; offset <= 2; ++offset) {
        const int item = nearest + offset;
        const int distance = item * S3PRO_FLUID_UNIT - fluid.pos;
        fluid_card(a, fb, s3pro_fluid_wrap(item), center + distance * pitch / S3PRO_FLUID_UNIT, pitch, s3pro_fluid_abs(distance));
    }
    for (int i = 0; i < S3PRO_FLUID_COUNT; ++i) {
        const bool active = i == s3pro_fluid_wrap(nearest);
        const int w = active ? 16 : 6;
        const color_t dot = active ? fluid_mix(gui_get_highlight_color(), TFT_WHITE, 100) : TFT_DARKGREY;
        fluid_panel(a, fb, center + (i-2)*22 - w/2, a->y2 - 9, w, 5, 2, dot, dot);
    }
    return true;
}
