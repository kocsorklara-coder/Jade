#ifndef AMALGAMATED_BUILD
#include "../button_events.h"
#include "../ui.h"
#include "../utils/util.h"
#include "jade_assert.h"

// Should the address be displayed a formatted grid, or as a single long string (traditional)
#define ADDRESS_STRING_GRID (CONFIG_DISPLAY_WIDTH >= 320)

// Max amount of address we can show on a single screen
#define MAX_DISPLAY_ADDRESS_LEN 96
#define MAX_ADDRESS_SCREENS 2

#if ADDRESS_STRING_GRID
// Target 4 characters per cell
#define ADDR_GRID_FONT GUI_DEFAULT_FONT
#define ADDR_GRID_TOPPAD 4
#define ADDR_GRID_X 4
#define ADDR_GRID_Y 6

#define ADDR_GRID_SIZE (ADDR_GRID_X * ADDR_GRID_Y)
#define ADDR_TEXTSPLITLEN (MAX_DISPLAY_ADDRESS_LEN / ADDR_GRID_SIZE)
#endif // ADDRESS_STRING_GRID

#if !ADDRESS_STRING_GRID && defined(CONFIG_BOARD_TYPE_TTGO_TWATCHS3)
// Three groups of four characters per row, eight rows (96 characters).
// Fixed character slots avoid proportional-font clipping at colour boundaries.
static bool twatch_address_blue(size_t pos, size_t total)
{
    return pos < 8 || total - pos <= 6;
}

static gui_activity_t* make_twatch_address_page(const char* title, btn_data_t* buttons,
    const char* address, size_t offset, size_t total)
{
    JADE_ASSERT(offset <= total);
    const size_t count = total - offset < MAX_DISPLAY_ADDRESS_LEN ? total - offset : MAX_DISPLAY_ADDRESS_LEN;
    gui_activity_t* act = gui_make_activity();
    gui_view_node_t* parent = add_title_bar(act, title, buttons, 2, NULL);
    gui_view_node_t* halves = make_even_split(UI_COLUMN, 2);
    gui_set_parent(halves, parent);
    for (size_t half = 0; half < 2; ++half) {
        gui_view_node_t* rows = make_even_split(UI_COLUMN, 4);
        gui_set_parent(rows, halves);
        for (size_t y = 0; y < 4; ++y) {
            gui_view_node_t* row;
            gui_make_hsplit(&row, GUI_SPLIT_RELATIVE, 3, 33, 34, 33);
            gui_set_parent(row, rows);
            for (size_t x = 0; x < 3; ++x) {
                gui_view_node_t* group = make_even_split(UI_ROW, 4);
                gui_set_padding(group, GUI_MARGIN_ALL_DIFFERENT, 0, 3, 0, 3);
                gui_set_parent(group, row);
                for (size_t c = 0; c < 4; ++c) {
                    const size_t i = ((half * 4 + y) * 3 + x) * 4 + c;
                    if (i >= count) {
                        break;
                    }
                    char glyph[] = { address[offset + i], '\0' };
                    gui_view_node_t* node;
                    gui_make_text_font(&node, glyph, twatch_address_blue(offset + i, total) ? 0x5F76 : TFT_WHITE,
                        UBUNTU16_FONT);
                    gui_set_align(node, GUI_ALIGN_CENTER, GUI_ALIGN_MIDDLE);
                    gui_set_parent(node, group);
                }
            }
        }
    }
    return act;
}
#endif

// also used in sign_tx
gui_activity_t* make_display_address_activities(const char* title, const bool show_one_screen_tick, const char* address,
    const bool default_selection, gui_activity_t** actaddr2)
{
    JADE_ASSERT(address);
    JADE_INIT_OUT_PPTR(actaddr2);

    gui_activity_t* act;

    const size_t addrlen = strlen(address);
    JADE_ASSERT(addrlen <= MAX_ADDRESS_SCREENS * MAX_DISPLAY_ADDRESS_LEN);

#if ADDRESS_STRING_GRID
    size_t num_words = 0; // Number of 'words' string is split into
    size_t words_len = 0; // NOTE: words_len will include all included (incl.trailing) '\0'
    char address_words[SPLIT_TEXT_LEN(MAX_ADDRESS_SCREENS * MAX_DISPLAY_ADDRESS_LEN, ADDR_TEXTSPLITLEN)];
    split_text(address, addrlen, ADDR_TEXTSPLITLEN, address_words, sizeof(address_words), &num_words, &words_len);
    JADE_ASSERT(num_words <= MAX_ADDRESS_SCREENS * ADDR_GRID_SIZE);
    JADE_ASSERT(words_len <= sizeof(address_words));
#else
#ifdef CONFIG_BOARD_TYPE_TTGO_TWATCHS3
    const bool is_address = strcmp(title, "Verify Address") == 0 || strcmp(title, "To Address") == 0;
#endif
    char buf[1 + MAX_DISPLAY_ADDRESS_LEN + 1];
    const char* message[] = { buf };
#endif // ADDRESS_STRING_GRID

    if (addrlen <= MAX_DISPLAY_ADDRESS_LEN) {
        // Just one screen to show address
        btn_data_t hdrbtns[] = { { .txt = "=", .font = JADE_SYMBOLS_16x16_FONT, .ev_id = BTN_ADDRESS_REJECT },
            { .txt = "S", .font = VARIOUS_SYMBOLS_FONT, .ev_id = BTN_ADDRESS_ACCEPT } };

        if (!show_one_screen_tick) {
            hdrbtns[1].txt = NULL;
            hdrbtns[1].ev_id = GUI_BUTTON_EVENT_NONE;
        }

#if ADDRESS_STRING_GRID
        JADE_ASSERT(num_words <= ADDR_GRID_SIZE);
        const char* remaining_words = NULL;
        act = make_text_grid_activity(title, hdrbtns, 2, ADDR_GRID_TOPPAD, ADDR_GRID_X, ADDR_GRID_Y, address_words,
            num_words, ADDR_GRID_FONT, &remaining_words);
        JADE_ASSERT(remaining_words == address_words + words_len); // all words consumed (displayed)
#else
        const int ret = snprintf(buf, sizeof(buf), "\n%s", address);
        JADE_ASSERT(ret > 0 && ret < sizeof(buf));

#ifdef CONFIG_BOARD_TYPE_TTGO_TWATCHS3
        if (is_address && addrlen) {
            act = make_twatch_address_page(title, hdrbtns, address, 0, addrlen);
        } else
#endif
        {
            act = make_show_message_activity(message, 1, title, hdrbtns, 2, NULL, 0);
        }
#endif // ADDRESS_STRING_GRID

        gui_set_activity_initial_selection(show_one_screen_tick && default_selection ? hdrbtns[1].btn : hdrbtns[0].btn);
    } else {
        // Need two (MAX_ADDRESS_SCREENS) screens to show address
        // First screen 'confirm' button becomes 'next'
        btn_data_t hdrbtns1[] = { { .txt = "=", .font = JADE_SYMBOLS_16x16_FONT, .ev_id = BTN_ADDRESS_REJECT },
            { .txt = ">", .font = JADE_SYMBOLS_16x16_FONT, .ev_id = BTN_ADDRESS_NEXT } };

        char titlebuf[32];
        int ret = snprintf(titlebuf, sizeof(titlebuf), "%s (1/2)", title);
        JADE_ASSERT(ret > 0 && ret < sizeof(titlebuf));

#if ADDRESS_STRING_GRID
        JADE_ASSERT(num_words > ADDR_GRID_SIZE);
        const char* remaining_words = NULL;
        act = make_text_grid_activity(titlebuf, hdrbtns1, 2, ADDR_GRID_TOPPAD, ADDR_GRID_X, ADDR_GRID_Y, address_words,
            ADDR_GRID_SIZE, ADDR_GRID_FONT, &remaining_words);
        JADE_ASSERT(remaining_words > address_words);
        JADE_ASSERT(remaining_words < address_words + words_len); // Some words remaining
#else
        ret = snprintf(buf, sizeof(buf), "\n%.*s", MAX_DISPLAY_ADDRESS_LEN, address);
        JADE_ASSERT(ret > 0 && ret < sizeof(buf));

#ifdef CONFIG_BOARD_TYPE_TTGO_TWATCHS3
        if (is_address && addrlen) {
            act = make_twatch_address_page(titlebuf, hdrbtns1, address, 0, addrlen);
        } else
#endif
        {
            act = make_show_message_activity(message, 1, titlebuf, hdrbtns1, 2, NULL, 0);
        }
#endif // ADDRESS_STRING_GRID

        gui_set_activity_initial_selection(hdrbtns1[1].btn);

        // Second screen 'reject' button becomes 'back'
        btn_data_t hdrbtns2[] = { { .txt = "=", .font = JADE_SYMBOLS_16x16_FONT, .ev_id = BTN_BACK },
            { .txt = "S", .font = VARIOUS_SYMBOLS_FONT, .ev_id = BTN_ADDRESS_ACCEPT } };

        ret = snprintf(titlebuf, sizeof(titlebuf), "%s (2/2)", title);
        JADE_ASSERT(ret > 0 && ret < sizeof(titlebuf));

#if ADDRESS_STRING_GRID
        const size_t num_p2words = num_words - ADDR_GRID_SIZE;
        *actaddr2 = make_text_grid_activity(titlebuf, hdrbtns2, 2, ADDR_GRID_TOPPAD, ADDR_GRID_X, ADDR_GRID_Y,
            remaining_words, num_p2words, ADDR_GRID_FONT, &remaining_words);
        JADE_ASSERT(remaining_words == address_words + words_len); // all words consumed (displayed)
#else
        ret = snprintf(buf, sizeof(buf), "\n%s", address + MAX_DISPLAY_ADDRESS_LEN);
        JADE_ASSERT(ret > 0 && ret < sizeof(buf));

#ifdef CONFIG_BOARD_TYPE_TTGO_TWATCHS3
        if (is_address && addrlen) {
            *actaddr2 = make_twatch_address_page(titlebuf, hdrbtns2, address, MAX_DISPLAY_ADDRESS_LEN, addrlen);
        } else
#endif
        {
            *actaddr2 = make_show_message_activity(message, 1, titlebuf, hdrbtns2, 2, NULL, 0);
        }
#endif // ADDRESS_STRING_GRID

        gui_set_activity_initial_selection(default_selection ? hdrbtns2[1].btn : hdrbtns2[0].btn);
    }

    return act;
}

bool show_confirm_address_activity(const char* address, const bool default_selection)
{
    JADE_ASSERT(address);
    // warning_msg is optional

    const bool show_tick = true;
    gui_activity_t* act_addr2 = NULL;
    gui_activity_t* const act_addr1
        = make_display_address_activities("Verify Address", show_tick, address, default_selection, &act_addr2);

    gui_activity_t* act = act_addr1;

    while (true) {
        gui_set_current_activity(act);

        const int32_t ev_id = gui_activity_wait_button(act, BTN_ADDRESS_ACCEPT);
        switch (ev_id) {
        case BTN_BACK:
            act = act_addr1;
            break;

        case BTN_ADDRESS_NEXT:
            act = act_addr2;
            break;

        case BTN_ADDRESS_REJECT:
            return false;

        case BTN_ADDRESS_ACCEPT:
            return true;
        }
    }
}
#endif // AMALGAMATED_BUILD
