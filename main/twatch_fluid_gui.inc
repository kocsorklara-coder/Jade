// Included by gui.c: every render and state mutation is serialized by gui_mutex.
// This widget is registered only for the permanent, button-free home screen.
#include "twatch_fluid_model.h"
#include "display_hw.h"

static gui_activity_t* twfluid_home;
static gui_view_node_t* twfluid_area;
static const char* twfluid_labels[TWATCH_FLUID_COUNT];
static twatch_fluid_model_t twfluid;
static bool twfluid_dirty, twfluid_open_pending;

void gui_twatch_fluid_register(gui_activity_t* act, gui_view_node_t* area)
{
    JADE_ASSERT(act && area && !act->selectables);
    JADE_SEMAPHORE_TAKE(gui_mutex);
    JADE_ASSERT(!twfluid_home);
    twfluid_home = act;
    twfluid_area = area;
    JADE_SEMAPHORE_GIVE(gui_mutex);
}
void gui_twatch_fluid_set_labels(const char* const labels[TWATCH_FLUID_COUNT])
{
    JADE_SEMAPHORE_TAKE(gui_mutex);
    for (int i = 0; i < TWATCH_FLUID_COUNT; ++i) { twfluid_labels[i] = labels[i]; }
    twfluid = (twatch_fluid_model_t){ 0 };
    twfluid_dirty = true;
    twfluid_open_pending = false;
    JADE_SEMAPHORE_GIVE(gui_mutex);
}
static void twfluid_activity_changed(void)
{
    twatch_fluid_cancel(&twfluid);
    // Never preserve an unfinished gesture across a screen change.
    twfluid.pos = twfluid.target;
    twatch_fluid_normalize(&twfluid);
    twfluid_open_pending = false;
    twfluid_dirty = true;
}
// Only the main dashboard consumes these indexes, never a confirmation screen.
int gui_twatch_fluid_take_open(void)
{
    int index = -1;
    JADE_SEMAPHORE_TAKE(gui_mutex);
    if (current_activity && current_activity == twfluid_home && twatch_fluid_settled(&twfluid)
        && twfluid_open_pending) {
        index = twatch_fluid_wrap(twatch_fluid_round(twfluid.pos));
    }
    twfluid_open_pending = false;
    JADE_SEMAPHORE_GIVE(gui_mutex);
    return index;
}
static int twfluid_pitch(const dispWin_t* a) { return (a->x2 - a->x1) * 46 / 100; }
static void twfluid_rect(const dispWin_t* a, int x, int y, int w, int h, color_t color)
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
static uint16_t twfluid_swap565(uint16_t c) { return (uint16_t)((c << 8) | (c >> 8)); }
static color_t twfluid_mix(color_t from, color_t to, unsigned alpha)
{
    const uint16_t a = twfluid_swap565(from), b = twfluid_swap565(to);
    const unsigned inv = 255 - alpha;
    const unsigned r = (((a >> 11) * inv + (b >> 11) * alpha + 127) / 255) << 11;
    const unsigned g = ((((a >> 5) & 63) * inv + ((b >> 5) & 63) * alpha + 127) / 255) << 5;
    const unsigned bl = ((a & 31) * inv + (b & 31) * alpha + 127) / 255;
    return twfluid_swap565((uint16_t)(r | g | bl));
}

// A borrowed framebuffer pointer is valid only on the GUI task, under its
// existing mutex and before display_flush(). The non-framebuffer path uses
// the existing clipped display API. No extra framebuffer, heap or DMA buffer.
static color_t* twfluid_framebuffer(void)
{
#ifdef CONFIG_DISPLAY_FULL_FRAME_BUFFER
    return display_hw_get_buffer();
#else
    return NULL;
#endif
}
static void twfluid_alpha_pixel(const dispWin_t* a, color_t* fb, int x, int y, color_t ink, unsigned alpha, color_t bg)
{
    if (!alpha || x < a->x1 || x >= a->x2 || y < a->y1 || y >= a->y2) { return; }
#ifdef CONFIG_DISPLAY_FULL_FRAME_BUFFER
    if (fb && x >= GUI_DISPLAY_WINDOW.x1 && x < GUI_DISPLAY_WINDOW.x2
        && y >= GUI_DISPLAY_WINDOW.y1 && y < GUI_DISPLAY_WINDOW.y2) {
        const size_t offset = (size_t)(y - GUI_DISPLAY_WINDOW.y1) * CONFIG_DISPLAY_WIDTH + x - GUI_DISPLAY_WINDOW.x1;
        // Both logical bounds and the physical framebuffer extent are checked.
        if (offset < (size_t)CONFIG_DISPLAY_WIDTH * CONFIG_DISPLAY_HEIGHT) {
            fb[offset] = alpha >= 255 ? ink : twfluid_mix(fb[offset], ink, alpha);
        }
        return;
    }
#else
    (void)fb;
#endif
    twfluid_rect(a, x, y, 1, 1, alpha >= 255 ? ink : twfluid_mix(bg, ink, alpha));
}

// Four subpixels in each dimension for clean, smoothly rounded panel edges.
static unsigned twfluid_corner_alpha(int x, int y, int radius)
{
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
    static const uint8_t coverage2[2][2] = {
        { 96, 239 },
        { 239, 255 },
    };
    if (radius == 13 && x >= 0 && x < 13 && y >= 0 && y < 13) {
        return coverage13[y][x];
    }
    if (radius == 2 && x >= 0 && x < 2 && y >= 0 && y < 2) {
        return coverage2[y][x];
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
static color_t twfluid_row_color(color_t top, color_t bottom, int row, int height)
{
    if (row <= 0 || height <= 1) { return top; }
    if (row >= height - 1) { return bottom; }
    return twfluid_mix(top, bottom, (unsigned)(row * 255 / (height - 1)));
}
// Two-by-two ordered dithering distributes fractional RGB565 channel levels
// over nearby pixels instead of making visible horizontal bands. It uses no
// storage and only runs on the existing buffered T-Watch display.
static color_t twfluid_dither_row(color_t top, color_t bottom, int row, int height, unsigned phase)
{
    const uint16_t a = twfluid_swap565(top), b = twfluid_swap565(bottom);
    const unsigned den = (unsigned)(height - 1);
    const unsigned t = (unsigned)row;
    if (!den) { return top; }
    const unsigned r = (((a >> 11) * (den - t) + (b >> 11) * t) * 8 + phase * den) / (8 * den);
    const unsigned g = ((((a >> 5) & 63) * (den - t) + ((b >> 5) & 63) * t) * 8 + phase * den) / (8 * den);
    const unsigned bl = (((a & 31) * (den - t) + (b & 31) * t) * 8 + phase * den) / (8 * den);
    return twfluid_swap565((uint16_t)((r << 11) | (g << 5) | bl));
}
static void twfluid_gradient_span(const dispWin_t* a, color_t* fb, int x, int y, int w, color_t c0, color_t c1)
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
    twfluid_rect(a, x, y, w, 1, c0);
}

static void twfluid_panel(const dispWin_t* a, color_t* fb, int x, int y, int w, int h, int r, color_t top, color_t bottom)
{
    if (w <= 2 * r || h <= 2 * r) { return; }
    for (int row = 0; row < h; ++row) {
        const int cy = y + row;
        if (cy < a->y1 || cy >= a->y2) { continue; }
        const color_t color = twfluid_row_color(top, bottom, row, h);
        const color_t c0 = fb ? twfluid_dither_row(top, bottom, row, h, cy & 1 ? 7 : 1) : color;
        const color_t c1 = fb ? twfluid_dither_row(top, bottom, row, h, cy & 1 ? 3 : 5) : color;
        const int corner = row < h / 2 ? row : h - 1 - row;
        if (corner >= r) {
            twfluid_gradient_span(a, fb, x, cy, w, c0, c1);
            continue;
        }
        twfluid_gradient_span(a, fb, x + r, cy, w - 2 * r, c0, c1);
        for (int i = 0; i < r; ++i) {
            const unsigned alpha = twfluid_corner_alpha(i, corner, r);
            const int xl = x+i, xr = x+w-1-i;
            twfluid_alpha_pixel(a, fb, xl, cy, xl & 1 ? c1 : c0, alpha, TFT_BLACK);
            twfluid_alpha_pixel(a, fb, xr, cy, xr & 1 ? c1 : c0, alpha, TFT_BLACK);
        }
    }
}

#include "twatch_fluid_art.h"
static unsigned twfluid_mask_sample(const twfluid_mask_t* m, unsigned x, unsigned y)
{
    const size_t i = (size_t)y * m->width + x;
    const uint8_t packed = m->coverage[i / 2];
    return i & 1 ? packed & 15 : packed >> 4;
}
// Resampling antialiased 64x64 original line art and rasterized text masks, not
// enlarging a low-resolution bitmap. Bilinear coverage stays smooth as cards scale.
static void twfluid_mask_draw(const dispWin_t* a, color_t* fb, const twfluid_mask_t* m, int x, int y, int w, int h,
    color_t ink, int panel_y, int panel_h, color_t top, color_t bottom)
{
    if (w <= 0 || h <= 0 || !m->width || !m->height) { return; }
    const unsigned stepx = w > 1 ? ((unsigned)(m->width - 1) << 8) / (unsigned)(w - 1) : 0;
    const unsigned stepy = h > 1 ? ((unsigned)(m->height - 1) << 8) / (unsigned)(h - 1) : 0;
    for (int row = 0; row < h; ++row) {
        if (y + row < a->y1 || y + row >= a->y2) { continue; }
        const unsigned fy = (unsigned)row * stepy, sy = fy >> 8, wy = fy & 255;
        const unsigned sy1 = sy + 1 < m->height ? sy + 1 : sy;
        const color_t bg = twfluid_row_color(top, bottom, y + row - panel_y, panel_h);
        for (int col = 0; col < w; ++col) {
            if (x + col < a->x1 || x + col >= a->x2) { continue; }
            const unsigned fx = (unsigned)col * stepx, sx = fx >> 8, wx = fx & 255;
            const unsigned sx1 = sx + 1 < m->width ? sx + 1 : sx;
            const unsigned n0 = twfluid_mask_sample(m, sx, sy) * (256 - wx) + twfluid_mask_sample(m, sx1, sy) * wx;
            const unsigned n1 = twfluid_mask_sample(m, sx, sy1) * (256 - wx) + twfluid_mask_sample(m, sx1, sy1) * wx;
            const unsigned alpha = ((n0 * (256 - wy) + n1 * wy) * 17 + 32768) >> 16;
            twfluid_alpha_pixel(a, fb, x + col, y + row, ink, alpha, bg);
        }
    }
}
static const twfluid_mask_t* twfluid_find_label(const char* label)
{
    for (size_t i = 0; i < sizeof(twfluid_label_masks) / sizeof(twfluid_label_masks[0]); ++i) {
        if (!strcmp(label, twfluid_label_masks[i].text)) { return &twfluid_label_masks[i].mask; }
    }
    return NULL;
}
static void twfluid_card(const dispWin_t* a, color_t* fb, int index, int center, int pitch, int distance)
{
    const int focus = distance >= TWATCH_FLUID_UNIT ? 0 : TWATCH_FLUID_UNIT - distance;
    const unsigned emphasis = (unsigned)focus * 255 / TWATCH_FLUID_UNIT;
    const int width = pitch - 28 + focus * 37 / TWATCH_FLUID_UNIT;
    const int available = a->y2 - a->y1 - 18;
    const int height = available * (84 + focus * 16 / TWATCH_FLUID_UNIT) / 100;
    const int x = center - width / 2, y = a->y1 + (available - height) / 2;
    if (x + width <= a->x1 || x >= a->x2 || height < 55 || width < 36) { return; }

    // Preserve the original Jade themes. The center card is a solid,
    // colorful Jade surface, not a dark tile with a colored outline.
    const color_t theme = gui_get_highlight_color();
    const color_t muted = twfluid_mix(GUI_BLOCKSTREAM_UNHIGHTLIGHTED_DEFAULT, theme, 46);
    const color_t base = twfluid_mix(muted, theme, emphasis);
    const color_t top = twfluid_mix(base, TFT_WHITE, 20);
    const color_t bottom = twfluid_mix(base, TFT_BLACK, 55);
    const color_t ink = twfluid_mix(TFT_LIGHTGREY, TFT_WHITE, 128 + emphasis / 2);
    twfluid_panel(a, fb, x, y, width, height, 13, top, bottom);

    const int icon_size = 36 + 16 * focus / TWATCH_FLUID_UNIT;
    const int icon_y = y + (height - icon_size - 29) / 2;
    twfluid_mask_draw(a, fb, &twfluid_icon_masks[index], center - icon_size / 2, icon_y, icon_size, icon_size,
        ink, y, height, top, bottom);
    const char* label = twfluid_labels[index];
    const twfluid_mask_t* text = label ? twfluid_find_label(label) : NULL;
    if (text) {
        int th = 19 + 7 * focus / TWATCH_FLUID_UNIT;
        int tw = text->width * th / text->height;
        if (tw > width - 16) { tw = width - 16; th = text->height * tw / text->width; }
        twfluid_mask_draw(a, fb, text, center - tw / 2, y + height - th - 9, tw, th,
            ink, y, height, top, bottom);
    }
}
static bool twfluid_update(void)
{
    if (current_activity != twfluid_home || !twfluid_area || !twfluid_labels[0] || twfluid_area->is_first_render) { return false; }
    const bool moved = twatch_fluid_tick(&twfluid);
    if (!twfluid_dirty && !moved) { return false; }
    twfluid_dirty = false;
    const dispWin_t* a = &twfluid_area->padded_constraints;
    const int pitch = twfluid_pitch(a), center = (a->x1 + a->x2)/2;
    if (pitch <= 0) { return false; }
    twfluid_rect(a, a->x1, a->y1, a->x2-a->x1, a->y2-a->y1, TFT_BLACK);
    color_t* fb = twfluid_framebuffer();
    const int nearest = twatch_fluid_round(twfluid.pos);
    static const int offsets[] = { -2, 2, -1, 1, 0 };
    for (size_t i = 0; i < sizeof(offsets)/sizeof(offsets[0]); ++i) {
        const int item = nearest + offsets[i];
        const int distance = item * TWATCH_FLUID_UNIT - twfluid.pos;
        twfluid_card(a, fb, twatch_fluid_wrap(item), center + distance * pitch / TWATCH_FLUID_UNIT, pitch, twatch_fluid_abs(distance));
    }
    for (int i = 0; i < TWATCH_FLUID_COUNT; ++i) {
        const bool active = i == twatch_fluid_wrap(nearest);
        const int w = active ? 16 : 6;
        const color_t dot = active ? twfluid_mix(gui_get_highlight_color(), TFT_WHITE, 100) : TFT_DARKGREY;
        twfluid_panel(a, fb, center + (2*i - (TWATCH_FLUID_COUNT-1))*11 - w/2, a->y2 - 9, w, 5, 2, dot, dot);
    }
    return true;
}
