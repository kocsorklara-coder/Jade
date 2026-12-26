#ifndef AMALGAMATED_BUILD
#include "../button_events.h"
#include "../jade_assert.h"
#include "../random.h"
#include "../ui.h"
#if defined(CONFIG_BOARD_TYPE_TTGO_TWATCHS3) && defined(CONFIG_DISPLAY_TOUCH_DIRECT)
#include "../idletimer.h"
#include "../utils/event.h"
#endif

#define CHAR_BACKSPACE '|'
#define CHAR_ENTER '~'
static const char ENTRY_CHARS[] = { '0', '1', '2', '3', '4', '5', '6', '7', '8', '9', CHAR_BACKSPACE, CHAR_ENTER };
enum {
    NUM_ENTRY_CHARS = sizeof(ENTRY_CHARS) / sizeof(ENTRY_CHARS[0]),
    // The number of available digits, i.e. not including backspace or enter
    NUM_ENTRY_DIGITS = NUM_ENTRY_CHARS - 2,
};

static inline bool entry_invert_navigation(void)
{
#if defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAY) || defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3)                             \
    || defined(CONFIG_BOARD_TYPE_M5_STICKC_PLUS_2)
    // These boards need to locally invert navigation so number entry matches the rest of the UI.
    return true;
#else
    return false;
#endif
}

static uint8_t get_digit_entry_size(const digit_entry_t* digit_entry)
{
    JADE_ASSERT(digit_entry);
    const uint8_t max_digits = digit_entry->max_digits ? digit_entry->max_digits : DIGIT_ENTRY_SIZE;
    // TODO: Relax this assertion once we support an arbitrary number of digits up to DIGIT_ENTRY_SIZE
    JADE_ASSERT(max_digits == DIGIT_ENTRY_WORD_NUMBER_SIZE || max_digits == DIGIT_ENTRY_SIZE);
    return max_digits;
}

static bool digit_entry_allows_enter(const digit_entry_t* digit_entry)
{
    JADE_ASSERT(digit_entry);
    return digit_entry->entry_type == DIGIT_ENTRY_INDEX || digit_entry->entry_type == DIGIT_ENTRY_WORD_NUMBER;
}

static uint32_t get_candidate_entry_value(const digit_entry_t* digit_entry, const uint8_t value)
{
    JADE_ASSERT(digit_entry && value < NUM_ENTRY_DIGITS);

    uint32_t candidate = 0;
    for (uint8_t i = 0; i < digit_entry->selected_digit; ++i) {
        JADE_ASSERT(digit_entry->digit_status[i] == SET && digit_entry->digit[i] < NUM_ENTRY_DIGITS);
        candidate = candidate * 10 + digit_entry->digit[i];
    }
    return candidate * 10 + value;
}

static bool digit_entry_digit_allowed(const digit_entry_t* digit_entry, const uint8_t value)
{
    JADE_ASSERT(digit_entry && value < NUM_ENTRY_DIGITS);

    const uint8_t entry_size = get_digit_entry_size(digit_entry);
    JADE_ASSERT(digit_entry->selected_digit < entry_size);

    if (!digit_entry->max_value) {
        return true;
    }

    return get_candidate_entry_value(digit_entry, value) <= digit_entry->max_value;
}

#if defined(CONFIG_BOARD_TYPE_TTGO_TWATCHS3) && defined(CONFIG_DISPLAY_TOUCH_DIRECT)
static bool twatch_secret_pin(const digit_entry_t* digit_entry)
{
    return digit_entry->entry_type == DIGIT_ENTRY_PIN && !digit_entry->digits_shown;
}
#endif

static bool digit_entry_value_allowed(const digit_entry_t* digit_entry, const uint8_t value)
{
    JADE_ASSERT(digit_entry && value < NUM_ENTRY_CHARS);

    if (value < NUM_ENTRY_DIGITS) {
        return digit_entry_digit_allowed(digit_entry, value);
    }
    if (ENTRY_CHARS[value] == CHAR_BACKSPACE) {
#if defined(CONFIG_BOARD_TYPE_TTGO_TWATCHS3) && defined(CONFIG_DISPLAY_TOUCH_DIRECT)
        if (twatch_secret_pin(digit_entry)) {
            return false; // explicit Back/Cancel button; selector cycles 0..9
        }
#endif
        return true;
    }
    if (digit_entry_allows_enter(digit_entry)) {
        return ENTRY_CHARS[value] == CHAR_ENTER;
    }
    return false;
}

static void normalise_current_digit_entry_value(digit_entry_t* digit_entry)
{
    JADE_ASSERT(digit_entry);
    if (digit_entry_value_allowed(digit_entry, digit_entry->current_selected_value)) {
        return;
    }

    if (digit_entry_allows_enter(digit_entry) && digit_entry->selected_digit > 0) {
        digit_entry->current_selected_value = NUM_ENTRY_CHARS - 1;
        JADE_ASSERT(ENTRY_CHARS[digit_entry->current_selected_value] == CHAR_ENTER
            && digit_entry_value_allowed(digit_entry, digit_entry->current_selected_value));
        return;
    }

    for (uint8_t i = 0; i < NUM_ENTRY_CHARS; ++i) {
        digit_entry->current_selected_value = i;
        if (digit_entry_value_allowed(digit_entry, digit_entry->current_selected_value)) {
            return;
        }
    }

    JADE_ASSERT(false);
}

static void step_current_digit_entry_value(digit_entry_t* digit_entry, const int8_t direction)
{
    JADE_ASSERT(digit_entry && (direction == -1 || direction == 1));

    for (uint8_t i = 0; i < NUM_ENTRY_CHARS; ++i) {
        digit_entry->current_selected_value
            = (digit_entry->current_selected_value + NUM_ENTRY_CHARS + direction) % NUM_ENTRY_CHARS;
        if (digit_entry_value_allowed(digit_entry, digit_entry->current_selected_value)) {
            return;
        }
    }
    JADE_ASSERT(false);
}

static inline char get_current_digit_entry_char(const digit_entry_t* digit_entry)
{
    JADE_ASSERT(digit_entry_value_allowed(digit_entry, digit_entry->current_selected_value));
    return ENTRY_CHARS[digit_entry->current_selected_value];
}

static void reinitialise_current_entry_digit(digit_entry_t* digit_entry)
{
    JADE_ASSERT(digit_entry);

    switch (digit_entry->initial_state) {
    case ZERO:
        digit_entry->current_selected_value = 0;
        break;
    case POSITION:
        digit_entry->current_selected_value = digit_entry->selected_digit;
        break;
    default:
        digit_entry->current_selected_value = get_uniform_random_byte(NUM_ENTRY_DIGITS);
        break;
    }
    normalise_current_digit_entry_value(digit_entry);
}

#if defined(CONFIG_BOARD_TYPE_TTGO_TWATCHS3) && defined(CONFIG_DISPLAY_TOUCH_DIRECT)
static void twatch_pin_update(digit_entry_t* entry)
{
    char progress[DIGIT_ENTRY_SIZE * 2] = {0};
    unsigned count = 0;
    for (unsigned i = 0; i < DIGIT_ENTRY_SIZE; ++i) {
        const bool set = entry->digit_status[i] == SET;
        progress[i * 2] = set ? '*' : '_'; // never read any stored PIN digits
        if (i + 1 < DIGIT_ENTRY_SIZE) { progress[i * 2 + 1] = ' '; }
        count += set;
    }
    const char value[] = { count == DIGIT_ENTRY_SIZE ? '-' : (char)('0' + entry->current_selected_value), '\0' };
    JADE_ASSERT(entry->current_selected_value < NUM_ENTRY_DIGITS);
    gui_update_text(entry->twatch_pin_progress, progress);
    gui_update_text(entry->twatch_pin_value, value);
    gui_update_text(entry->twatch_pin_back_label, count ? "Back" : "Cancel");
    gui_update_text(entry->twatch_pin_next_label, count >= DIGIT_ENTRY_SIZE - 1 ? "Done" : "Next");
}

// Fixed touchscreen controls and 56px digit. No new PIN storage: accepted
// digits are never copied into the progress label.
static gui_view_node_t* twatch_pin_text(gui_view_node_t* parent, const char* value, color_t ink, uint32_t font)
{
    gui_view_node_t* text;
    gui_make_text_font(&text, value, ink, font);
    gui_set_align(text, GUI_ALIGN_CENTER, GUI_ALIGN_MIDDLE);
    if (parent) { gui_set_parent(text, parent); }
    return text;
}

static void twatch_make_pin_activity(digit_entry_t* entry, gui_view_node_t* parent, const char* message)
{
    JADE_ASSERT(get_digit_entry_size(entry) == DIGIT_ENTRY_SIZE);
    gui_view_node_t *layout, *row, *value_fill;
    gui_make_vsplit(&layout, GUI_SPLIT_RELATIVE, 4, 14, 14, 44, 28);
    gui_set_parent(layout, parent);
    gui_view_node_t* fill;
    gui_make_fill(&fill, TFT_BLACK, FILL_PLAIN, layout);
    entry->twatch_pin_progress = twatch_pin_text(fill, "", TFT_WHITE, GUI_DEFAULT_FONT);
    (void)twatch_pin_text(layout, message ? message : "Select digit, then Next", TFT_LIGHTGREY, GUI_TITLE_FONT);

    gui_make_hsplit(&row, GUI_SPLIT_RELATIVE, 3, 25, 50, 25);
    gui_set_margins(row, GUI_MARGIN_ALL_DIFFERENT, 2, 6, 2, 6);
    gui_set_parent(row, layout);
    btn_data_t minus = { .txt = "-", .font = DEJAVU24_FONT, .ev_id = BTN_TWATCH_PIN_MINUS };
    btn_data_t plus = { .txt = "+", .font = DEJAVU24_FONT, .ev_id = BTN_TWATCH_PIN_PLUS };
    add_button(row, &minus);
    gui_make_fill(&value_fill, gui_get_highlight_color(), FILL_PLAIN, row);
    gui_set_margins(value_fill, GUI_MARGIN_ALL_DIFFERENT, 2, 4, 2, 4);
    entry->twatch_pin_value = twatch_pin_text(value_fill, "", TFT_WHITE, TWATCH_CLOCK_FONT);
    add_button(row, &plus);
    gui_set_borders(minus.btn, GUI_BLOCKSTREAM_BUTTONBORDER_GREY, 2, GUI_BORDER_ALL);
    gui_set_borders(plus.btn, GUI_BLOCKSTREAM_BUTTONBORDER_GREY, 2, GUI_BORDER_ALL);

    gui_make_hsplit(&row, GUI_SPLIT_RELATIVE, 2, 38, 62);
    gui_set_margins(row, GUI_MARGIN_ALL_DIFFERENT, 4, 6, 4, 6);
    gui_set_parent(row, layout);
    entry->twatch_pin_back_label = twatch_pin_text(NULL, "Cancel", TFT_WHITE, GUI_DEFAULT_FONT);
    entry->twatch_pin_next_label = twatch_pin_text(NULL, "Next", TFT_WHITE, DEJAVU24_FONT);
    btn_data_t back = { .content = entry->twatch_pin_back_label, .ev_id = BTN_TWATCH_PIN_BACK };
    btn_data_t next = { .content = entry->twatch_pin_next_label, .ev_id = BTN_TWATCH_PIN_NEXT };
    add_button(row, &back);
    add_button(row, &next);
    gui_set_borders(back.btn, GUI_BLOCKSTREAM_BUTTONBORDER_GREY, 2, GUI_BORDER_ALL);
    gui_set_borders(next.btn, gui_get_highlight_color(), 2, GUI_BORDER_ALL);
    gui_set_activity_initial_selection(next.btn);

    entry->selected_digit = 0;
    entry->twatch_pin_wait = NULL;
    for (size_t i = 0; i < DIGIT_ENTRY_SIZE; ++i) {
        entry->digit[i] = 0xFF;
        entry->digit_status[i] = i == 0 ? SELECTED : EMPTY;
    }
    reinitialise_current_entry_digit(entry);
    twatch_pin_update(entry);
    gui_twatch_pin_enable(entry->activity);
}
#endif

static void update_digit_node(digit_entry_t* digit_entry, uint8_t i)
{
    JADE_ASSERT(digit_entry && i < get_digit_entry_size(digit_entry));
#if defined(CONFIG_BOARD_TYPE_TTGO_TWATCHS3) && defined(CONFIG_DISPLAY_TOUCH_DIRECT)
    if (twatch_secret_pin(digit_entry)) {
        twatch_pin_update(digit_entry);
        return;
    }
#endif

    char strdigit[] = { '\0', '\0' };
    switch (digit_entry->digit_status[i]) {
    case EMPTY:
        gui_set_color(digit_entry->digit_nodes[i].fill_node, TFT_BLACK);
        gui_set_borders(digit_entry->digit_nodes[i].fill_node, TFT_LIGHTGREY, 2, GUI_BORDER_ALL);
        gui_update_text(digit_entry->digit_nodes[i].up_arrow_node, "");
        gui_update_text(digit_entry->digit_nodes[i].down_arrow_node, "");
        break;
    case SELECTED:
#if defined(CONFIG_BOARD_TYPE_TTGO_TWATCHS3) && defined(CONFIG_DISPLAY_TOUCH_DIRECT)
        gui_twatch_vertical_nav(digit_entry->activity, digit_entry->digit_nodes[i].fill_node);
#endif
        gui_set_color(digit_entry->digit_nodes[i].fill_node, gui_get_highlight_color());
        gui_set_borders(digit_entry->digit_nodes[i].fill_node, gui_get_highlight_color(), 2, GUI_BORDER_ALL);
        gui_update_text(digit_entry->digit_nodes[i].up_arrow_node, "K");
        gui_update_text(digit_entry->digit_nodes[i].down_arrow_node, "L");
        strdigit[0] = ENTRY_CHARS[digit_entry->current_selected_value];
        break;
    case SET:
        gui_set_color(digit_entry->digit_nodes[i].fill_node, TFT_BLACK);
        gui_set_borders(digit_entry->digit_nodes[i].fill_node, gui_get_highlight_color(), 2, GUI_BORDER_ALL);
        gui_update_text(digit_entry->digit_nodes[i].up_arrow_node, "");
        gui_update_text(digit_entry->digit_nodes[i].down_arrow_node, "");
        strdigit[0] = digit_entry->digits_shown ? ENTRY_CHARS[digit_entry->digit[i]] : '*';
        break;
    }
    gui_update_text(digit_entry->digit_nodes[i].digit_node, strdigit);
    gui_repaint(digit_entry->digit_nodes[i].fill_node);
}

void make_digit_entry_activity(digit_entry_t* digit_entry, const char* title, const char* message)
{
    JADE_ASSERT(digit_entry && digit_entry->entry_type != DIGIT_ENTRY_INVALID);

    digit_entry->activity = gui_make_activity();
    gui_view_node_t* parent = add_title_bar(digit_entry->activity, title, NULL, 0, &digit_entry->title);
#if defined(CONFIG_BOARD_TYPE_TTGO_TWATCHS3) && defined(CONFIG_DISPLAY_TOUCH_DIRECT)
    if (twatch_secret_pin(digit_entry)) {
        twatch_make_pin_activity(digit_entry, parent, message);
        return;
    }
#endif
    gui_view_node_t* node;

    gui_view_node_t* vsplit;
    if (message) {
        gui_make_vsplit(&vsplit, GUI_SPLIT_RELATIVE, 2, 25, 75);
        gui_make_text(&node, message, TFT_WHITE);
        gui_set_align(node, GUI_ALIGN_CENTER, GUI_ALIGN_MIDDLE);
    } else {
        gui_make_vsplit(&vsplit, GUI_SPLIT_RELATIVE, 3, 10, 75, 15);
        gui_make_fill(&node, TFT_BLACK, FILL_PLAIN, NULL);
    }
    gui_set_parent(vsplit, parent);
    gui_set_parent(node, vsplit);

    const size_t toppad = CONFIG_DISPLAY_HEIGHT > 200 ? 20 : CONFIG_DISPLAY_HEIGHT > 160 ? 12 : 4;
    const uint8_t entry_size = get_digit_entry_size(digit_entry);
    const size_t lrpad = (CONFIG_DISPLAY_WIDTH - (entry_size * 35)) / 2;
    gui_view_node_t* hsplit;
    // TODO: Add splits for other entry widths once they get support
    if (entry_size == DIGIT_ENTRY_WORD_NUMBER_SIZE) {
        gui_make_hsplit(&hsplit, GUI_SPLIT_ABSOLUTE, 4, 35, 35, 35, 35);
    } else {
        JADE_ASSERT(entry_size == DIGIT_ENTRY_SIZE);
        gui_make_hsplit(&hsplit, GUI_SPLIT_ABSOLUTE, 6, 35, 35, 35, 35, 35, 35);
    }
    gui_set_margins(hsplit, GUI_MARGIN_ALL_DIFFERENT, toppad, lrpad, toppad + 8, lrpad);
    gui_set_parent(hsplit, vsplit);

    reinitialise_current_entry_digit(digit_entry);

    for (size_t i = 0; i < entry_size; ++i) {
        digit_entry->digit[i] = 0xFF;
        digit_entry->digit_status[i] = i == 0 ? SELECTED : EMPTY;

        gui_make_fill(&node, TFT_BLACK, FILL_PLAIN, hsplit);
        digit_entry->digit_nodes[i].fill_node = node;

        gui_make_vsplit(&vsplit, GUI_SPLIT_RELATIVE, 3, 25, 50, 25);
        gui_set_parent(vsplit, node);
        // no need to store the vsplit

        // Up arrow
        gui_make_text_font(&node, "K", TFT_WHITE, JADE_SYMBOLS_16x16_FONT);
        gui_set_align(node, GUI_ALIGN_CENTER, GUI_ALIGN_MIDDLE);
        gui_set_parent(node, vsplit);
        digit_entry->digit_nodes[i].up_arrow_node = node;

        // Digit
        gui_make_text_font(&node, "", TFT_WHITE, DEJAVU24_FONT);
        gui_set_align(node, GUI_ALIGN_CENTER, GUI_ALIGN_MIDDLE);
        gui_set_parent(node, vsplit);
        gui_set_padding(node, GUI_MARGIN_ALL_DIFFERENT, 5, 0, 0, 0);
        digit_entry->digit_nodes[i].digit_node = node;

        // Down arrow
        gui_make_text_font(&node, "L", TFT_WHITE, JADE_SYMBOLS_16x16_FONT);
        gui_set_align(node, GUI_ALIGN_CENTER, GUI_ALIGN_MIDDLE);
        gui_set_parent(node, vsplit);
        digit_entry->digit_nodes[i].down_arrow_node = node;

        update_digit_node(digit_entry, i);
    }
}

static bool next_selected_digit(digit_entry_t* digit_entry)
{
    JADE_ASSERT(digit_entry);
    const uint8_t entry_size = get_digit_entry_size(digit_entry);
    JADE_ASSERT(digit_entry->selected_digit < entry_size);

    // make sure the '<' is not selected
    JADE_ASSERT(digit_entry->current_selected_value < 10);

    // copy the value
    digit_entry->digit[digit_entry->selected_digit] = digit_entry->current_selected_value;

    // set the status and update the ui
    digit_entry->digit_status[digit_entry->selected_digit] = SET;
#if defined(CONFIG_BOARD_TYPE_TTGO_TWATCHS3) && defined(CONFIG_DISPLAY_TOUCH_DIRECT)
    if (!twatch_secret_pin(digit_entry)) {
        update_digit_node(digit_entry, digit_entry->selected_digit);
    }
#else
    update_digit_node(digit_entry, digit_entry->selected_digit);
#endif
    ++digit_entry->selected_digit;

    // reached the last digit - cannot select next, return false
    if (digit_entry->selected_digit >= entry_size) {
#if defined(CONFIG_BOARD_TYPE_TTGO_TWATCHS3) && defined(CONFIG_DISPLAY_TOUCH_DIRECT)
        if (twatch_secret_pin(digit_entry)) {
            twatch_pin_update(digit_entry); // masked progress, no final digit left visible
        }
#endif
        return false;
    }

    // set the status and update the ui
    digit_entry->digit_status[digit_entry->selected_digit] = SELECTED;

    reinitialise_current_entry_digit(digit_entry);
    update_digit_node(digit_entry, digit_entry->selected_digit);

    return true;
}

static bool prev_selected_digit(digit_entry_t* digit_entry)
{
    JADE_ASSERT(digit_entry && digit_entry->selected_digit < get_digit_entry_size(digit_entry));

    // at the first digit - cannot select previous, return false
    if (digit_entry->selected_digit == 0) {
        return false;
    }

    // set the status and update the ui
    digit_entry->digit_status[digit_entry->selected_digit] = EMPTY;
#if defined(CONFIG_BOARD_TYPE_TTGO_TWATCHS3) && defined(CONFIG_DISPLAY_TOUCH_DIRECT)
    if (!twatch_secret_pin(digit_entry)) {
        update_digit_node(digit_entry, digit_entry->selected_digit);
    }
#else
    update_digit_node(digit_entry, digit_entry->selected_digit);
#endif

    --digit_entry->selected_digit;
#if defined(CONFIG_BOARD_TYPE_TTGO_TWATCHS3) && defined(CONFIG_DISPLAY_TOUCH_DIRECT)
    if (twatch_secret_pin(digit_entry)) {
        digit_entry->digit[digit_entry->selected_digit] = 0xFF;
    }
#endif
    reinitialise_current_entry_digit(digit_entry);

    // set the status and update the ui
    digit_entry->digit_status[digit_entry->selected_digit] = SELECTED;
    update_digit_node(digit_entry, digit_entry->selected_digit);

    return true;
}

#if defined(CONFIG_BOARD_TYPE_TTGO_TWATCHS3) && defined(CONFIG_DISPLAY_TOUCH_DIRECT)
static bool twatch_run_pin_loop(digit_entry_t* entry)
{
    // One persistent registration for all six digits and the confirmation
    // pass. No stale generic GUI click or home request can complete a PIN.
    if (!entry->twatch_pin_wait) {
        entry->twatch_pin_wait = gui_activity_make_wait_event_data(entry->activity);
        JADE_ASSERT(entry->twatch_pin_wait);
        gui_activity_register_event(entry->activity, GUI_BUTTON_EVENT, ESP_EVENT_ANY_ID,
            sync_wait_event_handler, entry->twatch_pin_wait);
    }
    (void)idletimer_register_activity(true);
    while (true) {
        gui_twatch_pin_arm(entry->activity);
        int32_t event = BTN_EVENT_TIMEOUT;
        if (sync_wait_event(entry->twatch_pin_wait, NULL, &event, NULL, 0) != ESP_OK) {
            return false;
        }
        switch (event) {
        case BTN_TWATCH_PIN_MINUS:
            step_current_digit_entry_value(entry, -1);
            update_digit_node(entry, entry->selected_digit);
            break;
        case BTN_TWATCH_PIN_PLUS:
            step_current_digit_entry_value(entry, 1);
            update_digit_node(entry, entry->selected_digit);
            break;
        case BTN_TWATCH_PIN_BACK:
            if (!prev_selected_digit(entry)) { return false; }
            break;
        case BTN_TWATCH_PIN_NEXT:
            if (!next_selected_digit(entry)) { return true; }
            break;
        default:
            // No other event source/ID advances the PIN.
            break;
        }
    }
}
#endif

// Returns true if number entry completes and digit_entry->digit is valid,
// and false if number entry abandoned and digit_entry->digit is not to be used.
bool run_digit_entry_loop(digit_entry_t* digit_entry)
{
    JADE_ASSERT(digit_entry && digit_entry->activity);
#if defined(CONFIG_BOARD_TYPE_TTGO_TWATCHS3) && defined(CONFIG_DISPLAY_TOUCH_DIRECT)
    if (twatch_secret_pin(digit_entry)) {
        return twatch_run_pin_loop(digit_entry);
    }
#endif

    int32_t ev_id;
    while (true) {
        // wait for a GUI event
        gui_activity_wait_event(digit_entry->activity, GUI_EVENT, ESP_EVENT_ANY_ID, NULL, &ev_id, NULL, 0);
        if (entry_invert_navigation()) {
            // Swap left/right wheel events
            if (ev_id == GUI_WHEEL_LEFT_EVENT) {
                ev_id = GUI_WHEEL_RIGHT_EVENT;
            } else if (ev_id == GUI_WHEEL_RIGHT_EVENT) {
                ev_id = GUI_WHEEL_LEFT_EVENT;
            }
        }

        switch (ev_id) {
        case GUI_WHEEL_LEFT_EVENT:
            step_current_digit_entry_value(digit_entry, -1);
            update_digit_node(digit_entry, digit_entry->selected_digit);
            break;
        case GUI_WHEEL_RIGHT_EVENT:
            step_current_digit_entry_value(digit_entry, 1);
            update_digit_node(digit_entry, digit_entry->selected_digit);
            break;

        default:
            if (ev_id == gui_get_click_event()) {
                switch (get_current_digit_entry_char(digit_entry)) {
                case CHAR_BACKSPACE:
                    if (!prev_selected_digit(digit_entry)) {
                        // Returns false when click 'backspace' on first digit (cannot move to previous)
                        return false; // number entry abandoned
                    }
                    break;
                case CHAR_ENTER:
                    JADE_ASSERT(digit_entry_allows_enter(digit_entry));
                    // If enter clicked on first digit, abandon entry
                    if (digit_entry->selected_digit == 0) {
                        return false; // number entry abandoned
                    }
                    return true; // number entry complete
                default:
                    if (!next_selected_digit(digit_entry)) {
                        // Returns false when click number on last digit (cannot move to next)
                        return true; // number entry complete
                    }
                    break;
                }
            }
        }
    }
}

void reset_digit_entry(digit_entry_t* digit_entry, const char* title)
{
    JADE_ASSERT(digit_entry);
    // title is optional

    // Select and re-randomise first digit
    digit_entry->selected_digit = 0;
    reinitialise_current_entry_digit(digit_entry);

    // Mark all digits as unset
    for (size_t i = 0; i < get_digit_entry_size(digit_entry); ++i) {
        digit_entry->digit[i] = 0xFF;
        digit_entry->digit_status[i] = i == 0 ? SELECTED : EMPTY;
#if defined(CONFIG_BOARD_TYPE_TTGO_TWATCHS3) && defined(CONFIG_DISPLAY_TOUCH_DIRECT)
        if (twatch_secret_pin(digit_entry)) {
            continue;
        }
#endif
        update_digit_node(digit_entry, i);
    }
#if defined(CONFIG_BOARD_TYPE_TTGO_TWATCHS3) && defined(CONFIG_DISPLAY_TOUCH_DIRECT)
    if (twatch_secret_pin(digit_entry)) {
        twatch_pin_update(digit_entry);
    }
#endif

    // Update title if passed
    if (title) {
        gui_update_text(digit_entry->title, title);
    }
}

uint32_t get_entry_as_number(const digit_entry_t* digit_entry)
{
    JADE_ASSERT(digit_entry);
    if (digit_entry_allows_enter(digit_entry)) {
        JADE_ASSERT(
            digit_entry->selected_digit > 0 && digit_entry->selected_digit <= get_digit_entry_size(digit_entry));
    } else {
        JADE_ASSERT(digit_entry->selected_digit == get_digit_entry_size(digit_entry)); // entry complete
    }

    uint32_t val = 0;
    for (uint8_t i = 0; i < digit_entry->selected_digit; ++i) {
        JADE_ASSERT(digit_entry->digit_status[i] == SET && digit_entry->digit[i] < NUM_ENTRY_DIGITS);
        val = val * 10 + digit_entry->digit[i];
    }

    return val;
}
#endif // AMALGAMATED_BUILD
