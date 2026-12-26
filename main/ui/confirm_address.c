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

#if ADDRESS_STRING_GRID || defined(CONFIG_BOARD_TYPE_TTGO_TWATCHS3)
// Highlight the ends of the full address, not the ends of each page.
static bool address_highlighted(size_t position, size_t total)
{
    JADE_ASSERT(position < total);
    return position < 8 || total - position <= 6;
}

static gui_activity_t* make_highlighted_address_page(const char* title, btn_data_t* buttons,
    const char* address, size_t offset, size_t total)
{
    JADE_ASSERT(offset < total);
    const size_t count = total - offset < MAX_DISPLAY_ADDRESS_LEN ? total - offset : MAX_DISPLAY_ADDRESS_LEN;
    gui_activity_t* act = gui_make_activity();
    gui_view_node_t* parent = add_title_bar(act, title, buttons, 2, NULL);
#if defined(CONFIG_BOARD_TYPE_TTGO_TWATCHS3) && !ADDRESS_STRING_GRID
    // 240x240: 3 groups per row, 8 rows, divided into two 4-row blocks.
    const size_t blocks = 2, row_count = 4, columns = 3;
#else
    // Keep the upstream wide-screen 4x6 grid.
    const size_t blocks = 1, row_count = 6, columns = 4;
#endif
    gui_view_node_t* block_parent = parent;
    if (blocks == 2) {
        block_parent = make_even_split(UI_COLUMN, 2);
        gui_set_parent(block_parent, parent);
    }
    for (size_t block = 0; block < blocks; ++block) {
        gui_view_node_t* rows = make_even_split(UI_COLUMN, row_count);
        gui_set_parent(rows, block_parent);
        for (size_t y = 0; y < row_count; ++y) {
            const size_t row_start = (block * row_count + y) * columns * 4;
            if (row_start >= count) {
                break;
            }
            gui_view_node_t* row = make_even_split(UI_ROW, columns);
            gui_set_parent(row, rows);
            for (size_t x = 0; x < columns; ++x) {
                const size_t group_start = row_start + x * 4;
                if (group_start >= count) {
                    break;
                }
                gui_view_node_t* group = make_even_split(UI_ROW, 4);
                gui_set_padding(group, GUI_MARGIN_ALL_DIFFERENT, 0, 3, 0, 3);
                gui_set_parent(group, row);
                for (size_t c = 0; c < 4 && group_start + c < count; ++c) {
                    const size_t pos = offset + group_start + c;
                    char glyph[] = { address[pos], '\0' };
                    gui_view_node_t* node;
                    // RGB565 display byte order, quantised from #72CAFF.
                    gui_make_text_font(&node, glyph, address_highlighted(pos, total) ? 0x5F76 : TFT_WHITE,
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
#if ADDRESS_STRING_GRID || defined(CONFIG_BOARD_TYPE_TTGO_TWATCHS3)
    const bool highlight = addrlen && (strcmp(title, "Verify Address") == 0 || strcmp(title, "To Address") == 0);
#endif

#if ADDRESS_STRING_GRID
    size_t num_words = 0; // Number of 'words' string is split into
    size_t words_len = 0; // NOTE: words_len will include all included (incl.trailing) '\0'
    char address_words[SPLIT_TEXT_LEN(MAX_ADDRESS_SCREENS * MAX_DISPLAY_ADDRESS_LEN, ADDR_TEXTSPLITLEN)];
    split_text(address, addrlen, ADDR_TEXTSPLITLEN, address_words, sizeof(address_words), &num_words, &words_len);
    JADE_ASSERT(num_words <= MAX_ADDRESS_SCREENS * ADDR_GRID_SIZE);
    JADE_ASSERT(words_len <= sizeof(address_words));
#else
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

#if ADDRESS_STRING_GRID || defined(CONFIG_BOARD_TYPE_TTGO_TWATCHS3)
        if (highlight) {
            act = make_highlighted_address_page(title, hdrbtns, address, 0, addrlen);
        } else
#endif
        {
#if ADDRESS_STRING_GRID
            JADE_ASSERT(num_words <= ADDR_GRID_SIZE);
            const char* remaining_words = NULL;
            act = make_text_grid_activity(title, hdrbtns, 2, ADDR_GRID_TOPPAD, ADDR_GRID_X, ADDR_GRID_Y, address_words,
                num_words, ADDR_GRID_FONT, &remaining_words);
            JADE_ASSERT(remaining_words == address_words + words_len); // all words consumed (displayed)
#else
            const int ret = snprintf(buf, sizeof(buf), "\n%s", address);
            JADE_ASSERT(ret > 0 && ret < sizeof(buf));

            act = make_show_message_activity(message, 1, title, hdrbtns, 2, NULL, 0);
#endif // ADDRESS_STRING_GRID
        }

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
        const char* remaining_words = NULL;
#endif
#if ADDRESS_STRING_GRID || defined(CONFIG_BOARD_TYPE_TTGO_TWATCHS3)
        if (highlight) {
            act = make_highlighted_address_page(titlebuf, hdrbtns1, address, 0, addrlen);
        } else
#endif
        {
#if ADDRESS_STRING_GRID
            JADE_ASSERT(num_words > ADDR_GRID_SIZE);
            act = make_text_grid_activity(titlebuf, hdrbtns1, 2, ADDR_GRID_TOPPAD, ADDR_GRID_X, ADDR_GRID_Y, address_words,
                ADDR_GRID_SIZE, ADDR_GRID_FONT, &remaining_words);
            JADE_ASSERT(remaining_words > address_words);
            JADE_ASSERT(remaining_words < address_words + words_len); // Some words remaining
#else
            ret = snprintf(buf, sizeof(buf), "\n%.*s", MAX_DISPLAY_ADDRESS_LEN, address);
            JADE_ASSERT(ret > 0 && ret < sizeof(buf));

            act = make_show_message_activity(message, 1, titlebuf, hdrbtns1, 2, NULL, 0);
#endif // ADDRESS_STRING_GRID
        }

        gui_set_activity_initial_selection(hdrbtns1[1].btn);

        // Second screen 'reject' button becomes 'back'
        btn_data_t hdrbtns2[] = { { .txt = "=", .font = JADE_SYMBOLS_16x16_FONT, .ev_id = BTN_BACK },
            { .txt = "S", .font = VARIOUS_SYMBOLS_FONT, .ev_id = BTN_ADDRESS_ACCEPT } };

        ret = snprintf(titlebuf, sizeof(titlebuf), "%s (2/2)", title);
        JADE_ASSERT(ret > 0 && ret < sizeof(titlebuf));

#if ADDRESS_STRING_GRID || defined(CONFIG_BOARD_TYPE_TTGO_TWATCHS3)
        if (highlight) {
            *actaddr2 = make_highlighted_address_page(titlebuf, hdrbtns2, address, MAX_DISPLAY_ADDRESS_LEN, addrlen);
        } else
#endif
        {
#if ADDRESS_STRING_GRID
            const size_t num_p2words = num_words - ADDR_GRID_SIZE;
            *actaddr2 = make_text_grid_activity(titlebuf, hdrbtns2, 2, ADDR_GRID_TOPPAD, ADDR_GRID_X, ADDR_GRID_Y,
                remaining_words, num_p2words, ADDR_GRID_FONT, &remaining_words);
            JADE_ASSERT(remaining_words == address_words + words_len); // all words consumed (displayed)
#else
            ret = snprintf(buf, sizeof(buf), "\n%s", address + MAX_DISPLAY_ADDRESS_LEN);
            JADE_ASSERT(ret > 0 && ret < sizeof(buf));

            *actaddr2 = make_show_message_activity(message, 1, titlebuf, hdrbtns2, 2, NULL, 0);
#endif // ADDRESS_STRING_GRID
        }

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
