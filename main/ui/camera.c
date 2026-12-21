#ifndef AMALGAMATED_BUILD
#include "../button_events.h"
#include "../jade_assert.h"
#include "../ui.h"

#if defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA)
#include "../power.h"

// Original 24x24 camera-flash icons, packed in Jade's LSB-first bitmap format.
// Static storage is borrowed by the GUI, never freed or modified.
static uint32_t s3pro_flash_off_pixels[] = {
    0x06000000, 0xf00e01e0, 0x00f81c00, 0x7000fc38, 0x7ee0007c, 0x007dc000,
    0x40003b80, 0xeec00037, 0x07dde00f, 0xf803bbf0, 0xec000177, 0x01dc0000,
    0x0003be00, 0x0e00071e, 0x1c06000e, 0x00380200, 0x00007001, 0x00000060
};
static const Icon s3pro_flash_off_icon = { .width = 24, .height = 24, .data = s3pro_flash_off_pixels };

static uint32_t s3pro_flash_on_pixels[] = {
    0x00000000, 0xf00001e0, 0x00f80000, 0x0000fc00, 0x7e00007c, 0x007f0000,
    0xc0003f80, 0xffc0003f, 0x07ffe00f, 0xf803fff0, 0xfc0001ff, 0x007c0000,
    0x00003e00, 0x0e00001e, 0x00060000, 0x00000200, 0x00000001, 0x00000000
};
static const Icon s3pro_flash_on_icon = { .width = 24, .height = 24, .data = s3pro_flash_on_pixels };

static uint32_t s3pro_flash_error_pixels[] = {
    0x00000000, 0x18000000, 0x00180000, 0x00003c00, 0x7e00007e, 0x00e70000,
    0x8000ff00, 0x998001db, 0x0399c001, 0xe00718e0, 0x18700718, 0x0e00700e,
    0x181c0038, 0x181c1818, 0x70000e38, 0xff7ffffe, 0x0000ffff, 0x00000000
};
static const Icon s3pro_flash_error_icon = { .width = 24, .height = 24, .data = s3pro_flash_error_pixels };

void s3pro_update_camera_light_icon(gui_view_node_t* node, s3pro_light_status_t status)
{
    const Icon* icon = status == S3PRO_LIGHT_ON ? &s3pro_flash_on_icon
        : status == S3PRO_LIGHT_ERROR ? &s3pro_flash_error_icon : &s3pro_flash_off_icon;
    // Repaint the button background to remove pixels from the previous icon.
    gui_update_icon(node, *icon, true);
}
#endif

gui_activity_t* make_camera_activity(gui_view_node_t** image_node, gui_view_node_t** label_node,
    const bool show_click_btn, const qr_guide_type_t qr_guide_type, progress_bar_t* progress_bar,
    const bool show_help_btn, gui_view_node_t** light_label_node, gui_view_node_t** scan_status_node)
{
    // progress bar is optional
    JADE_INIT_OUT_PPTR(image_node);
    JADE_INIT_OUT_PPTR(label_node);
    JADE_INIT_OUT_PPTR(light_label_node);
    JADE_INIT_OUT_PPTR(scan_status_node);

    // NOTE: atm show_click_btn and help_url are mutually exclusive
    JADE_ASSERT(!show_click_btn || !show_help_btn);

    gui_activity_t* const act = gui_make_activity();

    // Whole screen image
    gui_make_picture(image_node, NULL);
    gui_set_align(*image_node, GUI_ALIGN_CENTER, GUI_ALIGN_MIDDLE);
    gui_set_parent(*image_node, act->root_node);
    gui_view_node_t* parent = *image_node;

    // QR frame guide if applicable
    if (qr_guide_type == QR_GUIDE_SHOW) {
        gui_make_qrguide(&parent, TFT_WHITE);
        gui_set_parent(parent, *image_node);
    }

    gui_view_node_t* vsplit;
    gui_make_vsplit(&vsplit, GUI_SPLIT_RELATIVE, 3, 20, 60, 20);
    gui_set_parent(vsplit, parent);

    // Header row buttons - back and either help or 'click'
    btn_data_t hdrbtns[]
        = { { .txt = "=", .font = JADE_SYMBOLS_16x16_FONT, .ev_id = BTN_CAMERA_EXIT, .borders = GUI_BORDER_ALL },
              { .txt = "?", .font = GUI_TITLE_FONT, .ev_id = BTN_CAMERA_HELP, .borders = GUI_BORDER_ALL } };

    if (show_click_btn) {
        hdrbtns[1].txt = "S";
        hdrbtns[1].font = VARIOUS_SYMBOLS_FONT;
        hdrbtns[1].ev_id = BTN_CAMERA_CLICK;
    }

    gui_view_node_t* hsplit;
    gui_make_hsplit(&hsplit, GUI_SPLIT_RELATIVE, 3, 15, 70, 15);
    gui_set_parent(hsplit, vsplit);

    // Back/cancel button and any help or 'click' button.
    add_button(hsplit, &hdrbtns[0]);
#if defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA)
    if (!show_click_btn) {
        gui_make_text(scan_status_node, "Starting...", TFT_WHITE);
        gui_set_align(*scan_status_node, GUI_ALIGN_CENTER, GUI_ALIGN_MIDDLE);
        gui_set_parent(*scan_status_node, hsplit);
        if (show_help_btn) {
            add_button(hsplit, &hdrbtns[1]);
        }
    } else
#endif
    if (show_help_btn || show_click_btn) {
        gui_view_node_t* spacer;
        gui_make_vsplit(&spacer, GUI_SPLIT_RELATIVE, 1, 100);
        gui_set_parent(spacer, hsplit);
        add_button(hsplit, &hdrbtns[1]);
    }

    // Text label across the centre. On S3 Pro QR scans reserve the right
    // column for a separate, vertically centred lamp button under '?'.
    gui_view_node_t* label_parent = vsplit;
#if defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA)
    gui_view_node_t* body = NULL;
    if (!show_click_btn) {
        gui_make_hsplit(&body, GUI_SPLIT_RELATIVE, 3, 15, 70, 15);
        gui_set_parent(body, vsplit);
        gui_view_node_t* spacer;
        gui_make_vsplit(&spacer, GUI_SPLIT_RELATIVE, 1, 100);
        gui_set_parent(spacer, body);
        label_parent = body;
    }
#endif
    gui_make_text(label_node, "Initializing...", TFT_WHITE);
    gui_set_align(*label_node, GUI_ALIGN_CENTER, GUI_ALIGN_MIDDLE);
    gui_set_parent(*label_node, label_parent);
#if defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA)
    if (body) {
        gui_view_node_t* right;
        gui_make_vsplit(&right, GUI_SPLIT_RELATIVE, 3, 33, 34, 33);
        gui_set_parent(right, body);
        gui_view_node_t* spacer;
        gui_make_vsplit(&spacer, GUI_SPLIT_RELATIVE, 1, 100);
        gui_set_parent(spacer, right);
        gui_make_icon(light_label_node, &s3pro_flash_off_icon, TFT_WHITE, NULL);
        gui_set_align(*light_label_node, GUI_ALIGN_CENTER, GUI_ALIGN_MIDDLE);
        btn_data_t light = { .content = *light_label_node,
            .ev_id = BTN_S3PRO_CAMERA_LIGHT, .borders = GUI_BORDER_ALL };
        add_button(right, &light);
    }
#endif

    // Bottom part, any progress bar if applicable (transparent)
    if (progress_bar) {
        progress_bar->transparent = true;
        make_progress_bar(vsplit, progress_bar);
        gui_set_borders(progress_bar->container, GUI_BLOCKSTREAM_BUTTONBORDER_GREY, 1, GUI_BORDER_ALL);
        gui_set_margins(progress_bar->container, GUI_MARGIN_ALL_DIFFERENT, 12, 12, 4, 12);
    }

    return act;
}
#endif // AMALGAMATED_BUILD
