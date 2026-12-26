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

#if ADDRESS_STRING_GRID && defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA)
// Presentation only: keep the original page boundaries and button events.
static gui_activity_t* make_s3pro_address_grid(const char* title, btn_data_t* hdrbtns, size_t num_hdrbtns,
    size_t toppad, uint8_t xcells, uint8_t ycells, const char* texts, size_t num_texts,
    uint32_t font, const char** remaining_texts, size_t addrlen, size_t offset, bool verify)
{
    JADE_ASSERT(xcells == 4 && ycells == 6);
    JADE_ASSERT(num_texts && num_texts <= 24);
    (void)font;
    gui_activity_t* act = gui_make_activity();
    gui_view_node_t* parent = add_title_bar(act, title, hdrbtns, num_hdrbtns, NULL);
    gui_view_node_t* rows = make_even_split(UI_COLUMN, 4);
    gui_set_padding(rows, GUI_MARGIN_ALL_DIFFERENT, toppad, 2, 0, 2);
    gui_set_parent(rows, parent);
    const char* word = texts;
    for (size_t y = 0; y < 4; ++y) {
        gui_view_node_t* row = make_even_split(UI_ROW, 6);
        gui_set_parent(row, rows);
        for (size_t x = 0; x < 6 && y * 6 + x < num_texts; ++x) {
            const size_t len = strlen(word);
            JADE_ASSERT(len > 0 && len <= ADDR_TEXTSPLITLEN);
            JADE_ASSERT(offset <= addrlen && len <= addrlen - offset);
            // RGB565 in display byte order: #72CAFF (quantised to 16 bits).
            const color_t blue = 0x5F76;
            const size_t suffix = addrlen > 6 ? addrlen - 6 : 0;
            const bool first_blue = offset < 8 || offset >= suffix;
            const bool last_blue = offset + len - 1 < 8 || offset + len - 1 >= suffix;
            gui_view_node_t* node;
            if (verify && first_blue != last_blue) {
                // The suffix can begin inside a four-character group.
                size_t cut = 1;
                while (cut < len && ((offset + cut < 8 || offset + cut >= suffix) == first_blue)) {
                    ++cut;
                }
                JADE_ASSERT(cut < len);
                char left[ADDR_TEXTSPLITLEN + 1];
                memcpy(left, word, cut);
                left[cut] = '\0';
                gui_view_node_t* cell;
                const int pct = (int)(100 * cut / len);
                gui_make_hsplit(&cell, GUI_SPLIT_RELATIVE, 2, pct, 100 - pct);
                gui_set_parent(cell, row);
                gui_make_text_font(&node, left, first_blue ? blue : TFT_WHITE, DEJAVU24_FONT);
                gui_set_align(node, GUI_ALIGN_RIGHT, GUI_ALIGN_MIDDLE);
                gui_set_parent(node, cell);
                gui_make_text_font(&node, word + cut, last_blue ? blue : TFT_WHITE, DEJAVU24_FONT);
                gui_set_align(node, GUI_ALIGN_LEFT, GUI_ALIGN_MIDDLE);
                gui_set_parent(node, cell);
            } else {
                const color_t color = verify ? (first_blue ? blue : TFT_WHITE)
                                             : ((x % 2) ? TFT_WHITE : GUI_BLOCKSTREAM_JADE_GREEN);
                gui_make_text_font(&node, word, color, DEJAVU24_FONT);
                gui_set_align(node, GUI_ALIGN_CENTER, GUI_ALIGN_MIDDLE);
                gui_set_parent(node, row);
            }
            offset += len;
            word += len + 1;
        }
    }
    if (remaining_texts) {
        *remaining_texts = word;
    }
    return act;
}
#define ADDRESS_GRID_RENDER make_s3pro_address_grid
#else
#define ADDRESS_GRID_RENDER(t, h, n, p, x, y, w, nw, f, r, al, off, v) \
    make_text_grid_activity(t, h, n, p, x, y, w, nw, f, r)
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
        act = ADDRESS_GRID_RENDER(title, hdrbtns, 2, ADDR_GRID_TOPPAD, ADDR_GRID_X, ADDR_GRID_Y, address_words,
            num_words, ADDR_GRID_FONT, &remaining_words, addrlen, 0, (strcmp(title, "Verify Address") == 0 || strcmp(title, "To Address") == 0));
        JADE_ASSERT(remaining_words == address_words + words_len); // all words consumed (displayed)
#else
        const int ret = snprintf(buf, sizeof(buf), "\n%s", address);
        JADE_ASSERT(ret > 0 && ret < sizeof(buf));

        act = make_show_message_activity(message, 1, title, hdrbtns, 2, NULL, 0);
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
        act = ADDRESS_GRID_RENDER(titlebuf, hdrbtns1, 2, ADDR_GRID_TOPPAD, ADDR_GRID_X, ADDR_GRID_Y, address_words,
            ADDR_GRID_SIZE, ADDR_GRID_FONT, &remaining_words, addrlen, 0, (strcmp(title, "Verify Address") == 0 || strcmp(title, "To Address") == 0));
        JADE_ASSERT(remaining_words > address_words);
        JADE_ASSERT(remaining_words < address_words + words_len); // Some words remaining
#else
        ret = snprintf(buf, sizeof(buf), "\n%.*s", MAX_DISPLAY_ADDRESS_LEN, address);
        JADE_ASSERT(ret > 0 && ret < sizeof(buf));

        act = make_show_message_activity(message, 1, titlebuf, hdrbtns1, 2, NULL, 0);
#endif // ADDRESS_STRING_GRID

        gui_set_activity_initial_selection(hdrbtns1[1].btn);

        // Second screen 'reject' button becomes 'back'
        btn_data_t hdrbtns2[] = { { .txt = "=", .font = JADE_SYMBOLS_16x16_FONT, .ev_id = BTN_BACK },
            { .txt = "S", .font = VARIOUS_SYMBOLS_FONT, .ev_id = BTN_ADDRESS_ACCEPT } };

        ret = snprintf(titlebuf, sizeof(titlebuf), "%s (2/2)", title);
        JADE_ASSERT(ret > 0 && ret < sizeof(titlebuf));

#if ADDRESS_STRING_GRID
        const size_t num_p2words = num_words - ADDR_GRID_SIZE;
        *actaddr2 = ADDRESS_GRID_RENDER(titlebuf, hdrbtns2, 2, ADDR_GRID_TOPPAD, ADDR_GRID_X, ADDR_GRID_Y,
            remaining_words, num_p2words, ADDR_GRID_FONT, &remaining_words, addrlen, MAX_DISPLAY_ADDRESS_LEN,
            (strcmp(title, "Verify Address") == 0 || strcmp(title, "To Address") == 0));
        JADE_ASSERT(remaining_words == address_words + words_len); // all words consumed (displayed)
#else
        ret = snprintf(buf, sizeof(buf), "\n%s", address + MAX_DISPLAY_ADDRESS_LEN);
        JADE_ASSERT(ret > 0 && ret < sizeof(buf));

        *actaddr2 = make_show_message_activity(message, 1, titlebuf, hdrbtns2, 2, NULL, 0);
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
