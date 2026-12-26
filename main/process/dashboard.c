#ifndef AMALGAMATED_BUILD
#include "../bcur.h"
#include "../button_events.h"
#include "../descriptor.h"
#include "../display.h"
#include "../input.h"
#include "../idletimer.h"
#include "../jade_assert.h"
#include "../jade_wally_verify.h"
#include "../keychain.h"
#include "../multisig.h"
#include "../otpauth.h"
#include "../power.h"
#include "../process.h"
#include "../qrmode.h"
#include "../random.h"
#include "../sensitive.h"
#include "../serial.h"
#include "../storage.h"
#include "../ui.h"
#include "../utils/cbor_rpc.h"
#include "../utils/event.h"
#include "../utils/malloc_ext.h"
#include "../utils/network.h"
#include "../utils/util.h"
#include "../utils/wally_ext.h"
#include "../wallet.h"
#ifdef CONFIG_IDF_TARGET_ESP32S3
#include "usbhmsc/usbhmsc.h"
#include "usbhmsc/usbmode.h"
#endif
#include <esp_app_desc.h>
#include <esp_system.h>
#ifdef CONFIG_BOARD_TYPE_TTGO_TWATCHS3
#include <esp_efuse.h>
#include <esp_efuse_table.h>
#include <esp_secure_boot.h>
#include <esp_flash_encrypt.h>
#include <esp_heap_caps.h>
#include <esp_chip_info.h>
#include <esp_psram.h>
#include "../twatch_time_policy.h"
#endif
#ifdef CONFIG_HEAP_TRACING
#include <esp_heap_trace.h>
#endif

// A genuine production v2 Jade may be awaiting mandatory attestation data
#if defined(CONFIG_BOARD_TYPE_JADE_V2_ANY) && defined(CONFIG_SECURE_BOOT)                                              \
    && defined(CONFIG_SECURE_BOOT_V2_ALLOW_EFUSE_RD_DIS) && !defined(CONFIG_JADE_FAKEPROD)
#include "attestation/attestation.h"
static inline bool awaiting_attestation_data(void) { return !attestation_initialised(); }
#else
// Jade v1.x, diy, and fakeprod devices are never awaiting mandatory attestation data
static inline bool awaiting_attestation_data(void) { return false; }
#endif

#include "../ble/ble.h"
#include "process/ota_defines.h"
#include "process_utils.h"

#include <esp_ota_ops.h>

#include <sodium/utils.h>
#include <time.h>

// Whether during initialisation we select USB, BLE QR etc.
static jade_msg_source_t initialisation_source = SOURCE_NONE;
static jade_msg_source_t internal_relogin_source = SOURCE_NONE;
static bool tolerate_usb_disconnection = false;
static bool show_connect_screen = false;
#ifdef CONFIG_BOARD_TYPE_TTGO_TWATCHS3
static bool show_watch_screen = false;
static twatch_face_nodes_t watch_face;
static uint8_t watch_face_prefs;
static TickType_t watch_power_tick, watch_refresh_tick;
static bool watch_power_sampled, watch_refreshed;
static bool watch_crown_confirmed;
static char watch_last_time[16], watch_last_date[32], watch_last_power[8], watch_last_battery[2];
#endif

// The dynamic home screen menu
#define HOME_SCREEN_TYPE_UNINIT 0
#define HOME_SCREEN_TYPE_LOCKED 1
#define HOME_SCREEN_TYPE_ACTIVE 2
#define HOME_SCREEN_TYPE_NUM_STATES 3

static uint8_t home_screen_type = 0;
static uint8_t home_screen_menu_item = 0;

home_menu_entry_t home_screen_selected_entry;
home_menu_entry_t home_screen_next_entry;

typedef struct {
    const char* symbol;
    const char* text;
    const uint32_t btn_id;
} home_menu_item_t;

// Menus for the HOME_SCREEN_TYPE_XXX values above
#ifdef TWATCH_FLUID_ENABLED
#define NUM_HOME_SCREEN_MENU_ENTRIES 4
#elif defined(CONFIG_HAS_CAMERA) || defined(CONFIG_BOARD_TYPE_TTGO_TWATCHS3)
#define NUM_HOME_SCREEN_MENU_ENTRIES 3
#else
#define NUM_HOME_SCREEN_MENU_ENTRIES 2
#endif

static const home_menu_item_t home_menu_items[HOME_SCREEN_TYPE_NUM_STATES][NUM_HOME_SCREEN_MENU_ENTRIES] = {
    // Uninitialised
    { { .symbol = "1", .text = "Set Up Jade", .btn_id = BTN_INITIALIZE },
#ifdef CONFIG_HAS_CAMERA
        { .symbol = "2", .text = "Scan SeedQR", .btn_id = BTN_SCAN_SEEDQR },
#endif
        { .symbol = "3", .text = "Options", .btn_id = BTN_SETTINGS }
#ifdef TWATCH_FLUID_ENABLED
        , { .symbol = "M", .text = "Security", .btn_id = BTN_TWATCH_INFO_SECURITY }
#endif
#ifdef CONFIG_BOARD_TYPE_TTGO_TWATCHS3
        , { .symbol = "M", .text = "Watch Mode", .btn_id = BTN_TWATCH_WATCH }
#endif
    },

    // Initialised/Locked
    { { .symbol = "5", .text = "Ready", .btn_id = BTN_CONNECT },
#ifdef CONFIG_HAS_CAMERA
        { .symbol = "2", .text = "QR Mode", .btn_id = BTN_QR_MODE },
#endif
        { .symbol = "3", .text = "Options", .btn_id = BTN_SETTINGS }
#ifdef TWATCH_FLUID_ENABLED
        , { .symbol = "M", .text = "Security", .btn_id = BTN_TWATCH_INFO_SECURITY }
#endif
#ifdef CONFIG_BOARD_TYPE_TTGO_TWATCHS3
        , { .symbol = "M", .text = "Watch Mode", .btn_id = BTN_TWATCH_WATCH }
#endif
    },

    // Active/Unlocked/Ready
    { { .symbol = "4", .text = "Session", .btn_id = BTN_SESSION },
#ifdef CONFIG_HAS_CAMERA
        { .symbol = "2", .text = "Scan QR", .btn_id = BTN_SCAN_QR },
#endif
        { .symbol = "3", .text = "Options", .btn_id = BTN_SETTINGS }
#ifdef TWATCH_FLUID_ENABLED
        , { .symbol = "M", .text = "Security", .btn_id = BTN_TWATCH_INFO_SECURITY }
#endif
#if defined(CONFIG_BOARD_TYPE_TTGO_TWATCHS3) && defined(CONFIG_DISPLAY_TOUCH_DIRECT)
        , { .symbol = "M", .text = "Lock & Watch", .btn_id = BTN_TWATCH_LOCK_WATCH }
#endif
    }
};

// The device name and running firmware info, loaded at startup
static const char* device_name;

// The mac-id and running firmware-info, loaded at startup in main.c
extern esp_app_desc_t running_app_info;
extern uint8_t macid[6];

// Flag set when main thread is busy processing a message or awaiting user menu navigation
#define MAIN_THREAD_ACTIVITY_NONE 0
#define MAIN_THREAD_ACTIVITY_MESSAGE 1
#define MAIN_THREAD_ACTIVITY_UI_MENU 2
uint32_t main_thread_action = MAIN_THREAD_ACTIVITY_NONE;

// Functional actions
void register_attestation_process(void* process_ptr);
void sign_attestation_process(void* process_ptr);
void register_otp_process(void* process_ptr);
void get_otp_code_process(void* process_ptr);
void get_xpubs_process(void* process_ptr);
void get_registered_multisigs_process(void* process_ptr);
void get_registered_multisig_process(void* process_ptr);
void register_multisig_process(void* process_ptr);
void get_registered_descriptors_process(void* process_ptr);
void get_registered_descriptor_process(void* process_ptr);
void register_descriptor_process(void* process_ptr);
void get_receive_address_process(void* process_ptr);
void get_identity_pubkey_process(void* process_ptr);
void get_identity_shared_key_process(void* process_ptr);
void sign_identity_process(void* process_ptr);
void sign_message_process(void* process_ptr);
void sign_psbt_process(void* process_ptr);
void sign_tx_process(void* process_ptr);
void get_master_blinding_key_process(void* process_ptr);
void get_blinding_key_process(void* process_ptr);
void get_shared_nonce_process(void* process_ptr);
void get_commitments_process(void* process_ptr);
void get_blinding_factor_process(void* process_ptr);
void sign_liquid_tx_process(void* process_ptr);
void get_bip85_pubkey_process(void* process_ptr);
void sign_bip85_digests_process(void* process_ptr);
void show_bip85_bip39_entropy_process(void* process_ptr);
void get_bip85_bip39_entropy_process(void* process_ptr);
#ifdef CONFIG_DEBUG_MODE
void get_bip85_rsa_entropy_process(void* process_ptr);
void debug_capture_image_data_process(void* process_ptr);
void debug_scan_qr_process(void* process_ptr);
void debug_set_mnemonic_process(void* process_ptr);
void debug_clean_reset_process(void* process_ptr);
void debug_handshake(void* process_ptr);
#ifdef CONFIG_DEBUG_UNATTENDED_CI
void debug_set_pin_process(void* process_ptr);
#endif
bool debug_selfcheck(jade_process_t* process);
#endif
void ota_process(void* process_ptr);
void ota_delta_process(void* process_ptr);
void update_pinserver_process(void* process_ptr);
void auth_user_process(void* process_ptr);

// Home screen
gui_activity_t* make_home_screen_activity(const char* device_name, const char* firmware_version,
    home_menu_entry_t* selected_entry, home_menu_entry_t* next_entry, gui_view_node_t** status_light,
    gui_view_node_t** status_text, gui_view_node_t** label);

// Temporary screens while connecting
gui_activity_t* make_connect_activity(void);
gui_activity_t* make_connect_to_activity(const char* device_name, jade_msg_source_t initialisation_source);

// GUI screens
gui_activity_t* make_select_connection_activity_if_required(bool temporary_restore);
gui_activity_t* make_connect_qrmode_activity(const char* device_name);
gui_activity_t* make_confirm_qrmode_activity(void);

gui_activity_t* make_startup_options_activity(void);
gui_activity_t* make_uninitialised_settings_activity(void);
gui_activity_t* make_locked_settings_activity(void);
gui_activity_t* make_unlocked_settings_activity(void);

gui_activity_t* make_wallet_settings_activity(void);
#ifdef CONFIG_BOARD_TYPE_TTGO_TWATCHS3
gui_activity_t* make_twatch_uninitialised_device_settings_activity(void);
#endif
gui_activity_t* make_device_settings_activity(void);
gui_activity_t* make_usbstorage_settings_activity(bool unlocked);
gui_activity_t* make_authentication_activity(bool initialised_and_pin_unlocked);
gui_activity_t* make_prefs_settings_activity(bool initialised_and_locked, gui_view_node_t** qr_mode_network_item);
gui_activity_t* make_display_settings_activity(void);
gui_activity_t* make_info_activity(const char* fw_version);
gui_activity_t* make_device_info_activity(void);

#ifdef CONFIG_BOARD_TYPE_JADE_ANY
gui_activity_t* make_legal_certifications_activity(void);
#endif
gui_activity_t* make_storage_stats_activity(size_t entries_used, size_t entries_free);

gui_activity_t* make_wallet_erase_pin_info_activity(void);
gui_activity_t* make_wallet_erase_pin_options_activity(gui_view_node_t** pin_text);

gui_activity_t* make_bip39_passphrase_prefs_activity(
    gui_view_node_t** frequency_textbox, gui_view_node_t** method_textbox);

gui_activity_t* make_otp_activity(void);
gui_activity_t* make_new_otp_activity(void);

gui_activity_t* make_view_export_otp_activity(const char* name);

bool show_otp_details_activity(
    const otpauth_ctx_t* ctx, bool initial_confirmation, bool is_valid, bool show_delete_btn);
gui_activity_t* make_show_hotp_code_activity(const char* name, const char* codestr, bool confirm_only);
gui_activity_t* make_show_totp_code_activity(const char* name, const char* timestamp, const char* codestr,
    bool confirm_only, progress_bar_t* progress_bar, gui_view_node_t** txt_ts, gui_view_node_t** txt_code);

gui_activity_t* make_pinserver_activity(void);

bool select_registered_wallet(const char multisig_names[][NVS_KEY_NAME_MAX_SIZE], size_t num_multisigs,
    const char descriptor_names[][NVS_KEY_NAME_MAX_SIZE], size_t num_descriptors, const char** wallet_name_out,
    bool* is_multisig);
gui_activity_t* make_view_delete_wallet_activity(const char* wallet_name, bool allow_export);
bool show_multisig_activity(const char* multisig_name, bool is_sorted, uint32_t threshold, size_t num_signers,
    script_variant_t variant, const signer_t* signer_details, size_t num_signer_details, const char* master_blinding_key_hex,
    const uint8_t* wallet_fingerprint, size_t wallet_fingerprint_len, bool initial_confirmation, bool overwriting,
    bool is_valid);
bool show_descriptor_activity(const char* descriptor_name, const descriptor_data_t* descriptor,
    const char* blinding_key, const signer_t* signer_details, size_t num_signer_details,
    const uint8_t* wallet_fingerprint, size_t wallet_fingerprint_len, network_t network_id, bool initial_confirmation,
    bool overwriting, bool is_valid);

gui_activity_t* make_session_activity(void);
gui_activity_t* make_ble_activity(gui_view_node_t** ble_status_item);

// Wallet initialisation functions
bool derive_keychain(bool temporary_restore, const char* mnemonic);
void initialise_with_mnemonic(bool temporary_restore, bool force_qr_scan, bool* offer_qr_temporary);

// Register a new otp code
bool register_otp_qr(void);
bool register_otp_kb_entry(void);

// Updating Pinserver settings
void show_pinserver_details(void);
bool handle_update_pinserver_qr(const uint8_t* cbor, const size_t cbor_len);
bool reset_pinserver(void);

// Bip85
void handle_bip85_mnemonic();

// Version info reply
void build_version_info_reply(const void* ctx, CborEncoder* container);

// Set flag to change PIN on next successful unlock
void set_request_change_pin(bool change_pin);

static void process_get_version_info_request(jade_process_t* process)
{
    ASSERT_CURRENT_MESSAGE(process, "get_version_info");

    uint8_t buf[1024];
    jade_process_reply_to_message_result(
        &process->ctx, buf, sizeof(buf), &process->ctx.source, build_version_info_reply);
}

// If the user has successfully authenticated over a given connection interface,
// we stop/close the 'other' interface for security and performance/stability reasons.
// If the user is not authenticated or tied to a given interface, enable all.
static void enable_connection_interfaces(const jade_msg_source_t source)
{
    JADE_LOGD("enable_connection_interfaces(%u)", source);
#if defined(CONFIG_BOARD_TYPE_TTGO_TWATCHS3) && defined(CONFIG_DISPLAY_TOUCH_DIRECT)
    if (show_watch_screen) {
        ble_stop();
        return;
    }
#endif

    if (source == SOURCE_SERIAL || (source == SOURCE_NONE && internal_relogin_source == SOURCE_SERIAL)) {
        // serial_start();
        ble_stop();
    } else if (source == SOURCE_BLE || (source == SOURCE_NONE && internal_relogin_source == SOURCE_BLE)) {
        ble_start();
#ifdef CONFIG_LOG_DEFAULT_LEVEL_NONE // Leave serial up if used for logging
        // serial_stop();
#endif
    } else if (source == SOURCE_INTERNAL || (source == SOURCE_NONE && internal_relogin_source == SOURCE_INTERNAL)) {
        ble_stop();
#ifdef CONFIG_LOG_DEFAULT_LEVEL_NONE // Leave serial up if used for logging
        // serial_stop();
#endif
    } else { // ie. SOURCE_NONE
        JADE_ASSERT(internal_relogin_source == SOURCE_NONE);

        // Ensure serial running, and start BLE if configured but not running
        // serial_start();

#ifdef CONFIG_BT_ENABLED
        if (!ble_enabled()) {
#ifndef CONFIG_DEBUG_UNATTENDED_CI
            const uint8_t ble_flags = storage_get_ble_flags();
#else
            const uint8_t ble_flags = BLE_ENABLED;
#endif
            if (ble_flags & BLE_ENABLED) {
                ble_start();
            }
        }
#endif
    }
}

// Home screen/menu update
static void update_home_screen(gui_view_node_t* status_light, gui_view_node_t* status_text, gui_view_node_t* label)
{
    if (home_screen_type == HOME_SCREEN_TYPE_ACTIVE) {
        gui_set_color(status_light, gui_get_highlight_color());
        gui_update_text(status_light, keychain_has_temporary() ? "N" : "J"); // Clock or Filled circle
        gui_update_text(status_text, "Active");

        // Wallet fingerprint in uppercase hex
        char* fphex = NULL;
        uint8_t fingerprint[BIP32_KEY_FINGERPRINT_LEN];
        wallet_get_fingerprint(fingerprint, sizeof(fingerprint));
        JADE_WALLY_VERIFY(wally_hex_from_bytes(fingerprint, sizeof(fingerprint), &fphex));
        map_string(fphex, safe_toupper);
        gui_update_text(label, fphex);
        JADE_WALLY_VERIFY(wally_free_string(fphex));
    } else if (home_screen_type == HOME_SCREEN_TYPE_LOCKED) {
        gui_set_color(status_light, TFT_LIGHTGREY);
        gui_update_text(status_light, "J"); // Filled circle
#if defined(CONFIG_BOARD_TYPE_TTGO_TWATCHS3) && defined(CONFIG_DISPLAY_TOUCH_DIRECT)
        gui_update_text(status_text, "Locked");
#else
        gui_update_text(status_text, "Initialized");
#endif
        gui_update_text(label, running_app_info.version);
    } else if (home_screen_type == HOME_SCREEN_TYPE_UNINIT) {
        gui_set_color(status_light, GUI_BLOCKSTREAM_BUTTONBORDER_GREY);
        gui_update_text(status_light, "J"); // Filled circle
        gui_update_text(status_text, "Uninitialized");
        gui_update_text(label, running_app_info.version);
    } else {
        JADE_ASSERT_MSG(false, "Unexpected home screen type: %u", home_screen_type);
    }
}

#ifndef TWATCH_FLUID_ENABLED
static const home_menu_item_t* get_selected_home_screen_menu_item(const home_menu_item_t** next_item)
{
    // next_item is optional
    const size_t nbtns = sizeof(home_menu_items[0]) / sizeof(home_menu_items[0][0]);
    JADE_ASSERT(home_screen_type < sizeof(home_menu_items) / sizeof(home_menu_items[0]));
    JADE_ASSERT(home_screen_menu_item < nbtns);

    const home_menu_item_t* const menu_item = &home_menu_items[home_screen_type][home_screen_menu_item];
    if (next_item) {
        uint8_t next_index = home_screen_menu_item;
        do {
            next_index = (next_index + 1) % nbtns;
        } while (!home_menu_items[home_screen_type][next_index].text);
        *next_item = &home_menu_items[home_screen_type][next_index];
    }
    return menu_item;
}

static void update_home_screen_menu_entry(home_menu_entry_t* entry, const home_menu_item_t* item)
{
    JADE_ASSERT(entry);
    JADE_ASSERT(item);

    gui_update_text(entry->symbol, item->symbol);
    gui_update_text(entry->text, item->text);
}

#endif

static void update_home_screen_menu(void)
{
#ifdef TWATCH_FLUID_ENABLED
    const char* labels[NUM_HOME_SCREEN_MENU_ENTRIES];
    for (size_t i = 0; i < NUM_HOME_SCREEN_MENU_ENTRIES; ++i) {
        labels[i] = home_menu_items[home_screen_type][i].text;
    }
    gui_twatch_fluid_set_labels(labels);
#else
    const home_menu_item_t* next_item = NULL;
    const home_menu_item_t* selected_item = get_selected_home_screen_menu_item(&next_item);
    update_home_screen_menu_entry(&home_screen_selected_entry, selected_item);
    update_home_screen_menu_entry(&home_screen_next_entry, next_item);
#endif
}

// Function to print a pin into a char buffer.
// Assumes each pin component value is a single digit.
// NOTE: the passed buffer must be large enough.
// (In normal circumstances that should be DIGIT_ENTRY_SIZE digits)
static void format_pin(char* buf, const uint8_t buf_len, const uint8_t* pin, const size_t pin_len)
{
    JADE_ASSERT(pin_len == DIGIT_ENTRY_SIZE);
    JADE_ASSERT(buf_len > pin_len);

    for (int i = 0; i < pin_len; ++i) {
        JADE_ASSERT(pin[i] < 10);
        const int ret = snprintf(buf++, buf_len - i, "%d", pin[i]);
        JADE_ASSERT(ret == 1);
    }
}

// Unpack entropy bytes from message and add to random generator
static void process_add_entropy_request(jade_process_t* process)
{
    const uint8_t* entropy = NULL;
    size_t written = 0;

    ASSERT_CURRENT_MESSAGE(process, "add_entropy");
    GET_MSG_PARAMS(process);

    rpc_get_bytes_ptr("entropy", &params, &entropy, &written);

    if (!written) {
        jade_process_reject_message(
            process, CBOR_RPC_BAD_PARAMETERS, "Failed to extract valid entropy bytes from parameters");
        goto cleanup;
    }

    // Feed received entropy into the random generator
    refeed_entropy(entropy, written);
    jade_process_reply_to_message_ok(process);

cleanup:
    return;
}

// Set the current time epoch value
static void process_set_epoch_request(jade_process_t* process)
{
    ASSERT_CURRENT_MESSAGE(process, "set_epoch");
    GET_MSG_PARAMS(process);

    const char* errmsg = NULL;
    const int errcode = params_set_epoch_time(&params, &errmsg);
    if (errcode) {
        jade_process_reject_message(process, errcode, errmsg);
        goto cleanup;
    }

    jade_process_reply_to_message_ok(process);

cleanup:
    return;
}

// Logout of jade hww, clear all key material
static void process_logout_request(jade_process_t* process)
{
    ASSERT_CURRENT_MESSAGE(process, "logout");

    if (keychain_get() && !KEYCHAIN_UNLOCKED_BY_MESSAGE_SOURCE(process)) {
        // Reject the message as hw not unlocked on this source
        jade_process_reject_message(
            process, CBOR_RPC_HW_LOCKED, "Cannot process message - hardware not unlocked by this source");
        return;
    }

    keychain_clear();
    jade_process_reply_to_message_ok(process);
}

// OTA is allowed if either:
// a) There is no PIN set (ie. no encrypted keys set, eg. new device)
// or
// b) User has passed PIN screen and unlocked Jade (ie. not a temporary signer) and:
//   - OTA is over same network interface
//  or
//   - OTA is from the 'INTERNAL' source (eg. is coming via QR codes or connected usb mass storage)
static bool ota_allowed(const jade_msg_source_t ota_source)
{
    return !keychain_has_pin()
        || (keychain_get() && !keychain_has_temporary()
            && (ota_source == (jade_msg_source_t)keychain_get_userdata() || ota_source == SOURCE_INTERNAL));
}

// method_name should be a string literal - or at least non-null and nul terminated
#define IS_METHOD(method_name) (!strncmp(method, method_name, method_len) && strlen(method_name) == method_len)

// Message dispatcher - expects valid cbor messages, routed by 'method'
static void dispatch_message(jade_process_t* process)
{
    ASSERT_HAS_CURRENT_MESSAGE(process);
    JADE_ASSERT(process->ctx.cbor);
    JADE_ASSERT(process->ctx.cbor_len);

    size_t method_len = 0;
    const char* method = NULL;
    rpc_get_method(&process->ctx.value, &method, &method_len);
    JADE_ASSERT(method_len != 0);

    TaskFunction_t task_function = NULL;

    JADE_LOGD("dashboard dispatching message method='%.*s'", method_len, method);

#ifdef CONFIG_BOARD_TYPE_TTGO_TWATCHS3
    // Deliberately unreachable wallet while disguised. No host message may
    // summon a PIN, pairing/attestation workflow, or OTA approval on this face.
    if (show_watch_screen && !IS_METHOD("get_version_info") && !IS_METHOD("set_epoch")) {
        jade_process_reject_message(process, CBOR_RPC_HW_LOCKED, "Watch mode: press the crown to open the wallet");
        return;
    }
#endif
    // Methods available before user is authorised
    if (IS_METHOD("get_version_info")) {
        JADE_LOGD("Received request for version");
        process_get_version_info_request(process);
    } else if (IS_METHOD("add_entropy")) {
        JADE_LOGD("Received external entropy message");
        process_add_entropy_request(process);
    } else if (IS_METHOD("set_epoch")) {
        JADE_LOGD("Received set-epoch message");
        process_set_epoch_request(process);
    } else if (IS_METHOD("logout")) {
        JADE_LOGD("Received logout message");
        process_logout_request(process);
    } else if (IS_METHOD("register_attestation")) {
        JADE_LOGD("Received register_attestation message");
        task_function = register_attestation_process;
    } else if (IS_METHOD("sign_attestation")) {
        JADE_LOGD("Received sign_attestation message");
        task_function = sign_attestation_process;
    } else if (IS_METHOD("update_pinserver")) {
        JADE_LOGD("Received update to pinserver details");
        task_function = update_pinserver_process;
    } else if (IS_METHOD("auth_user")) {
        JADE_LOGD("Received auth-user request");
        task_function = auth_user_process;
    } else if (IS_METHOD("cancel")) {
        // 'cancel' is completely ignored (as nothing is 'in-progress' to cancel)
        JADE_LOGD("Received 'cancel' request - no-op");
    } else if (IS_METHOD("ota")) {
        if (ota_allowed(process->ctx.source)) {
            // If we are about to start an OTA we stop the other/unused external connection
            // interface for performance, stability and security reasons.
            enable_connection_interfaces(process->ctx.source);
            task_function = ota_process;
        } else {
            // Reject the message as hw locked
            jade_process_reject_message(process, CBOR_RPC_HW_LOCKED, "OTA is only allowed on new or logged-in device.");
        }
    } else if (IS_METHOD("ota_delta")) {
        if (ota_allowed(process->ctx.source)) {
            // If we are about to start an OTA we stop the other/unused external connection
            // interface for performance, stability and security reasons.
            enable_connection_interfaces(process->ctx.source);
            task_function = ota_delta_process;
        } else {
            // Reject the message as hw locked
            jade_process_reject_message(
                process, CBOR_RPC_HW_LOCKED, "OTA delta is only allowed on new or logged-in device.");
        }
#ifdef CONFIG_DEBUG_MODE
    } else if (IS_METHOD("debug_selfcheck")) {
        // Time test run and return to caller
        const TickType_t start_time = xTaskGetTickCount();
        if (debug_selfcheck(process)) {
            const TickType_t end_time = xTaskGetTickCount();
            const uint64_t elapsed_time_ms = (end_time - start_time) * portTICK_PERIOD_MS;

            uint8_t buf[64];
            jade_process_reply_to_message_result(
                &process->ctx, buf, sizeof(buf), &elapsed_time_ms, cbor_result_uint64_cb);
        } else {
            jade_process_reject_message(process, CBOR_RPC_INTERNAL_ERROR, "ERROR");
        }
    } else if (IS_METHOD("debug_clean_reset")) {
        task_function = debug_clean_reset_process;
    } else if (IS_METHOD("debug_set_mnemonic")) {
        task_function = debug_set_mnemonic_process;
    } else if (IS_METHOD("debug_handshake")) {
        task_function = debug_handshake;

#ifdef CONFIG_DEBUG_UNATTENDED_CI
    } else if (IS_METHOD("debug_set_pin")) {
        task_function = debug_set_pin_process;
#endif
    } else if (IS_METHOD("debug_scan_qr")) {
        task_function = debug_scan_qr_process;
    } else if (IS_METHOD("get_bip85_rsa_entropy")) {
        // ATM only exposed for testing purposes
        task_function = get_bip85_rsa_entropy_process;
#ifdef CONFIG_RETURN_CAMERA_IMAGES
    } else if (IS_METHOD("debug_capture_image_data")) {
        task_function = debug_capture_image_data_process;
#endif // CONFIG_RETURN_CAMERA_IMAGES
#endif // CONFIG_DEBUG_MODE
    } else {
        // Methods only available after user authorised
        if (!KEYCHAIN_UNLOCKED_BY_MESSAGE_SOURCE(process)) {
            // Reject the message as hw locked
            jade_process_reject_message(
                process, CBOR_RPC_HW_LOCKED, "Cannot process message - hardware locked or uninitialized");
        } else if (IS_METHOD("register_otp")) {
            task_function = register_otp_process;
        } else if (IS_METHOD("get_otp_code")) {
            task_function = get_otp_code_process;
        } else if (IS_METHOD("get_xpub")) {
            task_function = get_xpubs_process;
        } else if (IS_METHOD("get_registered_multisigs")) {
            task_function = get_registered_multisigs_process;
        } else if (IS_METHOD("get_registered_multisig")) {
            task_function = get_registered_multisig_process;
        } else if (IS_METHOD("register_multisig")) {
            task_function = register_multisig_process;
        } else if (IS_METHOD("get_registered_descriptors")) {
            task_function = get_registered_descriptors_process;
        } else if (IS_METHOD("get_registered_descriptor")) {
            task_function = get_registered_descriptor_process;
        } else if (IS_METHOD("register_descriptor")) {
            task_function = register_descriptor_process;
        } else if (IS_METHOD("get_receive_address")) {
            task_function = get_receive_address_process;
        } else if (IS_METHOD("get_identity_pubkey")) {
            task_function = get_identity_pubkey_process;
        } else if (IS_METHOD("get_identity_shared_key")) {
            task_function = get_identity_shared_key_process;
        } else if (IS_METHOD("sign_identity")) {
            task_function = sign_identity_process;
        } else if (IS_METHOD("sign_message")) {
            task_function = sign_message_process;
        } else if (IS_METHOD("sign_psbt")) {
            task_function = sign_psbt_process;
        } else if (IS_METHOD("sign_tx")) {
            task_function = sign_tx_process;
        } else if (IS_METHOD("sign_liquid_tx")) {
            task_function = sign_liquid_tx_process;
        } else if (IS_METHOD("get_commitments")) {
            task_function = get_commitments_process;
        } else if (IS_METHOD("get_blinding_factor")) {
            task_function = get_blinding_factor_process;
        } else if (IS_METHOD("get_master_blinding_key")) {
            task_function = get_master_blinding_key_process;
        } else if (IS_METHOD("get_blinding_key")) {
            task_function = get_blinding_key_process;
        } else if (IS_METHOD("get_shared_nonce")) {
            task_function = get_shared_nonce_process;
        } else if (IS_METHOD("get_bip85_pubkey")) {
            task_function = get_bip85_pubkey_process;
        } else if (IS_METHOD("get_bip85_bip39_entropy")) {
            task_function = get_bip85_bip39_entropy_process;
        } else if (IS_METHOD("sign_bip85_digests")) {
            task_function = sign_bip85_digests_process;
        } else if (IS_METHOD("show_bip85_bip39_entropy")) {
            task_function = show_bip85_bip39_entropy_process;
        } else if (IS_METHOD("ota_data") || IS_METHOD("ota_complete") || IS_METHOD("tx_input")
            || IS_METHOD("get_extended_data") || IS_METHOD("get_signature") || IS_METHOD("pin")) {
            // Method we only expect as part of a multi-message protocol
            jade_process_reject_message(process, CBOR_RPC_PROTOCOL_ERROR, "Unexpected method");
        } else {
            // Reject the message as unknown, and free message
            jade_process_reject_message(process, CBOR_RPC_UNKNOWN_METHOD, "Unknown method");
        }
    }

    if (task_function) {
        // Make new process object for the message
        jade_process_t task_process;
        init_jade_process(&task_process);
        jade_process_transfer_current_message(process, &task_process);

        // re-randomize secp256k1 ctx for this task
        jade_wally_randomize_secp_ctx();

        // Call the function
        task_function(&task_process);

        // Then clean up after the process has finished
        cleanup_jade_process(&task_process);

        // When the authentication process exits clear any initialisation-source.
        // Also set the 'connect screen' flag if it looks like the auth failed,
        // and handle any relogin data that may have been cached.
        if (task_function == auth_user_process) {
            show_connect_screen = (keychain_get() && keychain_get_userdata() == SOURCE_NONE);
            initialisation_source = SOURCE_NONE;

            if (internal_relogin_source != SOURCE_NONE) {
                if (keychain_has_temporary() || !keychain_has_pin() || keychain_get_userdata() != SOURCE_INTERNAL) {
                    // If pin-wallet wiped (eg bad pins) or a temporary login or non-internal
                    // login made, wipe the internal-relogin data as it no longer applies.
                    internal_relogin_source = SOURCE_NONE;
                } else if (keychain_get()) {
                    // On successful login, re-instate original login source
                    keychain_set(keychain_get(), internal_relogin_source, false);
                    internal_relogin_source = SOURCE_NONE;
                }
                // else bad-pin (no wallet loaded) but still have tries remaining.
                // Retain re-login data until successful login or ultimate failure
                // when encrypted pin-protected wallet is wiped completely.
            }
        }
    }

    // Reset this flag after processing a single message, so that we will automatically lock the
    // device should an in-use serial connection be physically disconnected/unplugged.
    // (We may have tolerated it briefly to handle an action involving a usb mass storage device.)
    tolerate_usb_disconnection = false;
}

// Function to get user confirmation, then erase all flash memory.
static void offer_jade_reset(void)
{
    // Run 'Reset Jade?'  confirmation screen and wait for yes/no response
    const char* question[] = { "Reset Jade and erase all", "PIN and wallet data?", "This cannot be undone!" };
    if (!await_yesno_activity_critical("Factory Reset", question, 3, false, "blkstrm.com/reset")) {
        // User decided against it
        return;
    }

    // Force user to confirm a random number
    uint8_t num[DIGIT_ENTRY_SIZE];
    for (int i = 0; i < DIGIT_ENTRY_SIZE; ++i) {
        num[i] = get_uniform_random_byte(10);
    }
    char pinstr[sizeof(num) + 1];
    format_pin(pinstr, sizeof(pinstr), num, sizeof(num));

    JADE_LOGI("User must enter: %s to reset all data", pinstr);

    char confirm_msg[64];
    const int ret = snprintf(confirm_msg, sizeof(confirm_msg), "Confirm reset: %s", pinstr);
    JADE_ASSERT(ret > 0 && ret < sizeof(confirm_msg));

    digit_entry_t digit_entry = { .entry_type = DIGIT_ENTRY_PIN, .initial_state = RANDOM, .digits_shown = true };
    make_digit_entry_activity(&digit_entry, "Reset Jade", confirm_msg);
    JADE_ASSERT(digit_entry.activity);
    JADE_STATIC_ASSERT(sizeof(num) == sizeof(digit_entry.digit));

    gui_set_current_activity(digit_entry.activity);
    if (!run_digit_entry_loop(&digit_entry)) {
        // User abandoned pin entry - continue to boot screen
        JADE_LOGI("User confirmation abandoned, not wiping data.");
        return;
    }

    format_pin(pinstr, sizeof(pinstr), digit_entry.digit, sizeof(digit_entry.digit));
    JADE_LOGI("User entered: %s", pinstr);

    if (!sodium_memcmp(num, digit_entry.digit, sizeof(num))) {
        // Correct - erase all jade non-volatile storage
        JADE_LOGI("User confirmed - erasing Jade data");
        if (storage_erase()) {
            // Erase succeeded, better reboot to re-initialise
            esp_restart();
        } else {
            // Erase failed ?    What can we do other than alert the user ?
            JADE_LOGE("Factory reset failed!");
            await_error_2("Unable to completely", "reset Jade.");
        }
    } else {
        // Incorrect - continue to boot screen
        JADE_LOGI("User confirmation number incorrect, not wiping data.");
        await_error_2("Confirmation number", "incorrect!");
    }
}

// Offer to communicate with pinserver via QRs
static bool auth_qr_mode_ex(const bool suppress_pin_change_confirmation)
{
    // Temporary login via QR - just set the message source
    if (keychain_has_temporary()) {
        keychain_set(keychain_get(), SOURCE_INTERNAL, true);
        initialisation_source = SOURCE_INTERNAL;
        show_connect_screen = false;
        return true;
    }

    // Otherwise user to confirm pinserver-via-QRs
    char buf[16];
    const int ret = snprintf(buf, sizeof(buf), "pn to %s", keychain_has_pin() ? "unlock" : "secure");
    JADE_ASSERT(ret > 0 && ret < sizeof(buf));
    const char* message[] = { "Visit", "blkstrm.com/", buf };
    if (!await_qr_back_continue_activity(message, 3, "blkstrm.com/pn", true)) {
        // User decided against it
        return false;
    }

    // Start pinserver/qr handshake process
    initialisation_source = SOURCE_INTERNAL;
    show_connect_screen = true;
    handle_qr_auth(suppress_pin_change_confirmation);
    return true;
}

// Offer to communicate with pinserver via QRs
static bool auth_qr_mode(void)
{
    // Standard/normal authentication using QR codes
    const bool suppress_pin_change_confirmation = false;
    return auth_qr_mode_ex(suppress_pin_change_confirmation);
}

// Unlock jade using qr-codes to effect communication with the pinserver
static bool offer_pinserver_qr_unlock(void)
{
    JADE_ASSERT(keychain_has_pin());
    JADE_ASSERT(!keychain_has_temporary());
    return auth_qr_mode();
}

// Screen to select whether the initial connection is via USB, BLE or QR
static void select_initial_connection(const bool offer_qr_temporary)
{
    // Don't offer temporary (qr-mode) if already a temporary wallet
    JADE_ASSERT(!offer_qr_temporary || !keychain_has_temporary());

    // If there are connection options, the user must choose one
    // Otherwise this call returns null and we default to USB
    gui_activity_t* const act_select = make_select_connection_activity_if_required(keychain_has_temporary());
    gui_activity_t* act = act_select;

    // In advanced-setup, when choosing QRs double check re: temporary-restore/'QR Mode'
    gui_activity_t* const act_confirm_qr_mode
        = (act_select && offer_qr_temporary) ? make_confirm_qrmode_activity() : NULL;

    // If no BLE and no camera/QR-scan (ie. no selection screen created) then assume USB
    initialisation_source = act_select ? SOURCE_NONE : SOURCE_SERIAL;
    show_connect_screen = initialisation_source != SOURCE_NONE;

    while (initialisation_source == SOURCE_NONE) {
        gui_set_current_activity(act);

        const int32_t ev_id = gui_activity_wait_button(act, BTN_CONNECT_VIA_USB);
        if (ev_id == BTN_CONNECT_VIA_USB) {
            // Set USB/SERIAL source
            initialisation_source = SOURCE_SERIAL;
            show_connect_screen = true;
        } else if (ev_id == BTN_CONNECT_VIA_BLE) {
            // Set BLE source and ensure ble enabled now and by default
            initialisation_source = SOURCE_BLE;
            show_connect_screen = true;
            if (!ble_enabled()) {
                const uint8_t ble_flags = storage_get_ble_flags() | BLE_ENABLED;
                storage_set_ble_flags(ble_flags);
                ble_start();
            }
        } else if (ev_id == BTN_CONNECT_VIA_QR) {
            // Offer pinserver via qr with urls etc
            if (act_confirm_qr_mode) {
                // Double check re: temporary-restore/'QR Mode'
                act = act_confirm_qr_mode;
            } else if (auth_qr_mode()) {
                JADE_ASSERT(initialisation_source == SOURCE_INTERNAL);
                JADE_ASSERT(show_connect_screen == !keychain_has_temporary());
            }
        } else if (ev_id == BTN_CONNECT_QR_PIN) {
            // Offer pinserver via qr with urls etc
            if (auth_qr_mode()) {
                JADE_ASSERT(initialisation_source == SOURCE_INTERNAL);
                JADE_ASSERT(show_connect_screen == !keychain_has_temporary());
            }
        } else if (ev_id == BTN_CONNECT_QR_SCAN) {
            const char* message[] = { "This wallet will be", "temporary and", "forgotten on reboot" };
            if (await_continueback_activity(NULL, message, 3, true, "blkstrm.com/qrmode")) {
                // 'QR-Mode' temporary login only
                keychain_set_temporary();
                if (auth_qr_mode()) {
                    JADE_ASSERT(initialisation_source == SOURCE_INTERNAL);
                    JADE_ASSERT(show_connect_screen == !keychain_has_temporary());
                }
            }
        } else if (ev_id == BTN_CONNECT_QR_BACK) {
            act = act_select;
        } else if (ev_id == BTN_CONNECT_QR_HELP) {
            await_qr_help_activity("blkstrm.com/qrmode");
        }
    }
}

// Called when the generic QR-scanner sees a valid mnemonic QR
bool handle_mnemonic_qr(const char* mnemonic)
{
    JADE_ASSERT(mnemonic);

    const char* question[] = { "Wallet QR identified.", "Log out and switch", "wallets?" };
    if (!await_yesno_activity("Switch Wallet", question, 3, true, "blkstrm.com/temporary")) {
        // User opted against - return true to show qr handled without processing error
        return true;
    }

    // Log-out and switch to new wallet
    const bool assume_qr_mode = (keychain_get_userdata() == SOURCE_INTERNAL);
    JADE_LOGI("Switching wallets - qrmode: %u", assume_qr_mode);

    const bool temporary_restore = true;
    if (!derive_keychain(temporary_restore, mnemonic)) {
        JADE_LOGE("Failed to derive new wallet to switch into");
        return false;
    }

    // If the original wallet was in qrmode, remain in qr-mode, otherwise ask user
    if (assume_qr_mode) {
        auth_qr_mode();
    } else {
        select_initial_connection(!temporary_restore);
    }

    return true;
}

// Helper to initialise with mnemonic, and (if successful) request whether the
// initial connection will be over USB or BLE.
static void initialise_wallet(const bool temporary_restore)
{
    const bool force_qr_scan = false;
    bool offer_qr_temporary = false;
    initialise_with_mnemonic(temporary_restore, force_qr_scan, &offer_qr_temporary);
    if (keychain_get()) {
        select_initial_connection(offer_qr_temporary);
    }
}

static bool offer_temporary_wallet_login(void)
{
    const char* message[] = { "Do you want to", "temporarily log in with", "a recovery phrase?" };
    if (!await_continueback_activity(NULL, message, 3, true, "blkstrm.com/temporary")) {
        // User decided against it
        return false;
    }

    // Initialise 'temporary' wallet
    const bool temporary_restore = true;
    initialise_wallet(temporary_restore);
    return true;
}

#ifdef CONFIG_BOARD_TYPE_JADE_ANY
static void handle_legal(void)
{
    gui_activity_t* const first_activity = make_legal_certifications_activity();
    gui_set_current_activity(first_activity);

    while (sync_await_single_event(GUI_BUTTON_EVENT, BTN_LEGAL_EXIT, NULL, NULL, NULL, 0) != ESP_OK) {
        // Wait until we get this event
    }
}
#endif

#ifdef CONFIG_BT_ENABLED
// Reset BLE pairing data
static void handle_ble_reset(void)
{
    const char* question[] = { "Delete Bluetooth", "pairings for all", "bonded devices?" };
#if defined(CONFIG_BOARD_TYPE_TTGO_TWATCHS3) && defined(CONFIG_DISPLAY_TOUCH_DIRECT)
    if (!await_yesno_activity_critical(device_name, question, 3, false, NULL)) {
#else
    if (!await_yesno_activity(device_name, question, 3, false, NULL)) {
#endif
        return;
    }

    if (ble_remove_all_devices()) {
        await_message_2("Bluetooth pairings", "deleted");
    } else {
        await_error_2("Failed to remove all", "Bluetooth pairings!");
    }
}

static inline void update_ble_status_item(gui_view_node_t* ble_status_item, const bool enabled)
{
    gui_update_text(ble_status_item, enabled ? "Status: Enabled" : "Status: Disabled");
}

static inline void update_ble_carousel_label(gui_view_node_t* status_textbox, const bool enabled)
{
    gui_update_text(status_textbox, enabled ? "Enabled" : "Disabled");
}

// BLE properties screen
static void handle_ble(void)
{
    uint8_t ble_flags = storage_get_ble_flags();
    bool enabled = (ble_flags & BLE_ENABLED);

    gui_view_node_t* ble_status_item = NULL;
    gui_activity_t* const act = make_ble_activity(&ble_status_item);
    update_ble_status_item(ble_status_item, enabled);
    gui_twatch_home_enable(act);
    gui_set_current_activity(act);

    gui_view_node_t* status_textbox = NULL;
    gui_activity_t* const act_status = make_settings_carousel_activity("Bluetooth Status", NULL, &status_textbox);
    gui_twatch_home_enable(act_status);
    update_ble_carousel_label(status_textbox, enabled);

    while (true) {
        // Show, and await button click
        gui_set_current_activity(act);

        int32_t ev_id = gui_activity_wait_button(act, BTN_BLE_EXIT);
        if (gui_twatch_home_pending()) {
            return;
        }
        if (ev_id == BTN_BLE_STATUS) {
            const bool original_enabled = enabled;
            bool cancelled = false;
            gui_set_current_activity(act_status);
            while (true) {
                update_ble_carousel_label(status_textbox, enabled);
                if (gui_activity_wait_event(act_status, GUI_EVENT, ESP_EVENT_ANY_ID, NULL, &ev_id, NULL, 0)) {
                    if (gui_twatch_home_pending()) {
                        return;
                    }
                    if (ev_id == GUI_TWATCH_BACK_EVENT) {
                        enabled = original_enabled;
                        cancelled = true;
                        break;
                    }
                    if (ev_id == GUI_WHEEL_LEFT_EVENT || ev_id == GUI_WHEEL_RIGHT_EVENT) {
                        enabled = !enabled; // Just toggle label at this point
                    } else if (ev_id == gui_get_click_event()) {
                        // Done - apply ble change
                        break;
                    }
                }
            }

            if (cancelled) {
                continue;
            }
            // Start/stop BLE and persist pref/flags
            if (enabled) {
                if (!ble_enabled()) {
                    // Only start BLE immediately if not using some other interface
                    if (keychain_get_userdata() == SOURCE_NONE) {
                        ble_start();
                    } else {
                        await_message_3("Bluetooth will be", "started on logout", "or disconnection");
                    }
                }
                ble_flags |= BLE_ENABLED;
                storage_set_ble_flags(ble_flags);
            } else {
                if (ble_enabled()) {
                    ble_stop();
                }
                ble_flags &= ~BLE_ENABLED;
                storage_set_ble_flags(ble_flags);
            }
            update_ble_status_item(ble_status_item, enabled);
        } else if (ev_id == BTN_BLE_RESET_PAIRING) {
            handle_ble_reset();
        } else if (ev_id == BTN_BLE_HELP) {
            await_qr_help_activity("blkstrm.com/bluetooth");
        } else if (ev_id == BTN_BLE_EXIT) {
            // Done
            break;
        }
    }
}
#else
static void handle_ble(void) { await_message_2("BLE disabled in", "this firmware"); }

#endif // CONFIG_BT_ENABLED

static void handle_change_pin(void)
{
    // Set flag to change pin on next successful auth/unlock
    const char* message[] = { "Change your PIN", "after unlocking Jade?" };
    const bool change_pin = await_yesno_activity("Change PIN", message, 2, true, NULL);
    set_request_change_pin(change_pin);
}

#ifdef CONFIG_HAS_CAMERA
static bool handle_change_pin_qr(void)
{
    // Request/start a qr unlock
    // NOTE: we suppress the pin-change confirmation mid-handling,
    // as we ask up-front before the process is initiated.
    const bool suppress_pin_change_confirmation = true;
    const char* message[] = { "Do you want to", "change your PIN now", "using QR codes?" };
    if (!await_yesno_activity("Change PIN", message, 3, true, NULL)
        || !auth_qr_mode_ex(suppress_pin_change_confirmation)) {
        return false;
    }

    // Cache the existing 'source' userdata so it can be re-instated after a
    // successful pin-change and re-login (otherwise we'd be left in QR mode)
    internal_relogin_source = keychain_get_userdata();

    // Set flag to change pin on next successful auth/unlock and log out of
    // the current session (note the qr unlock has already been initiated).
    // Return to main loop to handle the qr unlock
    set_request_change_pin(true);
    keychain_clear();
    return true;
}
#endif // CONFIG_HAS_CAMERA

// Helper to delete a wallet registration record after user confirms
static bool offer_delete_registered_wallet(const char* name, const bool is_multisig)
{
    JADE_ASSERT(name);

    if (!await_yesno_activity_critical("Delete Wallet", &name, 1, false, "blkstrm.com/wallets")) {
        return false;
    }

    const bool erased
        = is_multisig ? storage_erase_multisig_registration(name) : storage_erase_descriptor_registration(name);
    if (!erased) {
        await_error_2("Failed to delete", "registered wallet!");
        return false;
    }

    await_message_2("Registered Wallet", "Deleted");
    return true;
}

static void handle_registered_wallets(void)
{
    char multisig_names[MAX_MULTISIG_REGISTRATIONS][NVS_KEY_NAME_MAX_SIZE]; // Sufficient
    const size_t num_multisig_names = sizeof(multisig_names) / sizeof(multisig_names[0]);
    size_t num_multisigs = 0;
    bool done = storage_get_all_multisig_registration_names(multisig_names, num_multisig_names, &num_multisigs);
    JADE_ASSERT(done);

    char descriptor_names[MAX_DESCRIPTOR_REGISTRATIONS][NVS_KEY_NAME_MAX_SIZE]; // Sufficient
    const size_t num_descriptor_names = sizeof(descriptor_names) / sizeof(descriptor_names[0]);
    size_t num_descriptors = 0;
    done = storage_get_all_descriptor_registration_names(descriptor_names, num_descriptor_names, &num_descriptors);
    JADE_ASSERT(done);

    const size_t num_registered_wallets = num_multisigs + num_descriptors;
    if (!num_registered_wallets) {
        await_message_2("No additional wallets", "registered");
        return;
    }

    bool is_multisig = false;
    const char* wallet_name = NULL;
    if (!select_registered_wallet(
            multisig_names, num_multisigs, descriptor_names, num_descriptors, &wallet_name, &is_multisig)
        || !wallet_name) {
        // No wallet selected
        return;
    }

    uint8_t fingerprint[BIP32_KEY_FINGERPRINT_LEN];
    wallet_get_fingerprint(fingerprint, sizeof(fingerprint));
    signer_t* const signer_details = JADE_CALLOC(MAX_ALLOWED_SIGNERS, sizeof(signer_t));
    char* blinding_key = NULL;

    done = false;
    while (!done && !gui_twatch_home_pending()) {
        // View/export/delete wallet
        int32_t ev_id;
        gui_activity_t* const act_wallet = make_view_delete_wallet_activity(wallet_name, is_multisig);
        gui_twatch_home_enable(act_wallet);
        gui_set_current_activity_ex(act_wallet, true);
        if (gui_activity_wait_event(act_wallet, GUI_BUTTON_EVENT, ESP_EVENT_ANY_ID, NULL, &ev_id, NULL, 0)) {
            if (ev_id == BTN_BACK || gui_twatch_home_pending()) {
                done = true;
                continue;
            }

            if (ev_id == BTN_DELETE_WALLET) {
                done = offer_delete_registered_wallet(wallet_name, is_multisig);
                continue;
            }

            if (ev_id != BTN_EXPORT_WALLET && ev_id != BTN_VIEW_WALLET) {
                // Unexpected event - ignore
                continue;
            }

            // Display or export
            if (is_multisig) {
                // Load selected multisig record from storage given the name
                // Note we pass signer_t structs here to retrieve full signer details
                const char* errmsg = NULL;
                multisig_data_t multisig_data;
                size_t num_signer_details = 0;
                const bool is_valid = multisig_load_from_storage(
                    wallet_name, &multisig_data, signer_details, MAX_ALLOWED_SIGNERS, &num_signer_details, &errmsg);
                JADE_ASSERT(num_signer_details <= MAX_ALLOWED_SIGNERS);

                // We will display the names of invalid entries, just log any message
                if (errmsg) {
                    JADE_LOGW("%s", errmsg);
                }

                if (ev_id == BTN_EXPORT_WALLET) {
                    // Export as QR
                    if (!is_valid || num_signer_details != multisig_data.num_xpubs) {
                        JADE_LOGW("Unable to export multisig details - invalid or incomplete");
                        await_error_2("Unable to export", "wallet details");
                        continue;
                    }

                    // Warning for unsorted multisig, as this is not strictly handled by the original
                    // common file format and may not be supported by the importing wallet.
                    if (!multisig_data.sorted) {
                        await_message_4(
                            "Exporting unsorted", "multisig - ensure the", "wallet app supports", "this configuration");
                    }
                    display_processing_message_activity();

                    // Create output file
                    const size_t output_len = MULTISIG_FILE_MAX_LEN(num_signer_details);
                    char* const output = JADE_MALLOC(output_len);
                    size_t written = 0;
                    if (!multisig_create_export_file(wallet_name, &multisig_data, signer_details, num_signer_details,
                            output, output_len, &written)) {
                        JADE_LOGE("Failed to export multisig details");
                        await_error_2("Unable to export", "wallet details");
                        free(output);
                        continue;
                    }

                    // Get as cbor bytes
                    const char* message[] = { "Export", "Multisig", "wallet" };
                    if (!display_bcur_bytes_qr(message, 3, (const uint8_t*)output, written, "blkstrm.com/wallets")) {
                        JADE_LOGE("Failed to create multisig export details QR code");
                        await_error_2("Unable to export", "wallet details");
                        free(output);
                        continue;
                    }

                    // Done
                    free(output);
                } else {
                    // Display details on screen
                    JADE_ASSERT(ev_id == BTN_VIEW_WALLET);

                    char* master_blinding_key_hex = NULL;
                    if (is_valid && multisig_data.master_blinding_key_len) {
                        JADE_WALLY_VERIFY(wally_hex_from_bytes(multisig_data.master_blinding_key,
                            multisig_data.master_blinding_key_len, &master_blinding_key_hex));
                    }

                    // We are not confirming or writing-to-storage
                    const bool initial_confirmation = false;
                    const bool overwriting = false;
                    if (!show_multisig_activity(wallet_name, multisig_data.sorted, multisig_data.threshold,
                            multisig_data.num_xpubs, is_valid ? multisig_data.variant : GREEN,
                            signer_details, num_signer_details, master_blinding_key_hex,
                            fingerprint, sizeof(fingerprint), initial_confirmation, overwriting, is_valid)) {
                        // Delete record ?
                        done = offer_delete_registered_wallet(wallet_name, is_multisig);
                    }

                    if (master_blinding_key_hex) {
                        JADE_WALLY_VERIFY(wally_free_string(master_blinding_key_hex));
                    }
                }
            } else {
                // Load selected descriptor record from storage given the name
                const char* errmsg = NULL;
                descriptor_data_t descriptor;
                const bool is_valid = descriptor_load_from_storage(wallet_name, &descriptor, &errmsg);

                // We will display the names of invalid entries, just log any message
                if (errmsg) {
                    JADE_LOGW("%s", errmsg);
                }

                // No option to export (atm)
                JADE_ASSERT(ev_id == BTN_VIEW_WALLET);

                // Free any blinding_key from a previous pass through the loop
                if (blinding_key) {
                    JADE_WALLY_VERIFY(wally_free_string(blinding_key));
                    blinding_key = NULL;
                }

                // Get signer info from descriptor
                size_t num_signer_details = 0;
                if (!descriptor_get_signers(wallet_name, &descriptor, NETWORK_NONE, NULL, signer_details,
                        MAX_ALLOWED_SIGNERS, &num_signer_details, &blinding_key, &errmsg)) {
                    JADE_LOGE("Failed to load signer information from descriptor data");
                    await_error_2("Unable to load", "signer details");
                    continue;
                }

                // We are not confirming or writing-to-storage
                const bool initial_confirmation = false;
                const bool overwriting = false;
                if (!show_descriptor_activity(wallet_name, &descriptor, blinding_key, signer_details,
                        num_signer_details, fingerprint, sizeof(fingerprint), NETWORK_NONE, initial_confirmation,
                        overwriting, is_valid)) {
                    // Delete record ?
                    done = offer_delete_registered_wallet(wallet_name, is_multisig);
                }
            }
        }
    }

    // Free any signer / blinding key details
    free(signer_details);
    if (blinding_key) {
        JADE_WALLY_VERIFY(wally_free_string(blinding_key));
    }
}

static void set_wallet_erase_pin(void)
{
    JADE_LOGI("Requesting wallet-erase PIN");

    // Ask user to enter a wallet-erase pin
    digit_entry_t digit_entry = { .entry_type = DIGIT_ENTRY_PIN, .initial_state = RANDOM, .digits_shown = false };
    make_digit_entry_activity(&digit_entry, "Wallet-Erase PIN", "Different from main PIN");
    JADE_ASSERT(digit_entry.activity);

    while (true) {
        reset_digit_entry(&digit_entry, "Wallet-Erase PIN");
        gui_set_current_activity(digit_entry.activity);

        if (!run_digit_entry_loop(&digit_entry)) {
            // User abandoned pin entry
            JADE_LOGI("User abandoned setting wallet erase PIN");
            break;
        }

        // This is the first pin, copy it and clear screen fields
        uint8_t pin[sizeof(digit_entry.digit)];
        memcpy(pin, digit_entry.digit, sizeof(pin));
        reset_digit_entry(&digit_entry, "Confirm Erase PIN");

        // Ask user to re-enter PIN
        if (!run_digit_entry_loop(&digit_entry)) {
            // User abandoned second input - back to first ...
            continue;
        }

        // Check that the two pins are the same
        JADE_LOGD("Checking pins match");
        if (!sodium_memcmp(pin, digit_entry.digit, sizeof(pin))) {
            JADE_LOGI("Setting Wallet-Erase PIN");
            storage_set_wallet_erase_pin(digit_entry.digit, sizeof(digit_entry.digit));
            break;
        } else {
            // Pins mismatch - try again
            const char* message[] = { "Pin mismatch,", "please try again." };
            if (!await_continueback_activity(NULL, message, 2, true, NULL)) {
                // Abandon
                break;
            }
        }
    }
}

static void handle_wallet_erase_pin(void)
{
    gui_activity_t* act_info = make_wallet_erase_pin_info_activity();

    gui_view_node_t* pin_text = NULL;
    gui_activity_t* act_options = make_wallet_erase_pin_options_activity(&pin_text);
    JADE_ASSERT(pin_text);

    while (true) {
        // Add wallet erase pin confirmation screens
        uint8_t pin_erase[DIGIT_ENTRY_SIZE];
        gui_activity_t* act = NULL;
        if (storage_get_wallet_erase_pin(pin_erase, sizeof(pin_erase))) {
            char pinstr[sizeof(pin_erase) + 1];
            format_pin(pinstr, sizeof(pinstr), pin_erase, sizeof(pin_erase));
            gui_update_text(pin_text, pinstr);
            act = act_options;
        } else {
            act = act_info;
        }
        gui_twatch_home_enable(act);
        gui_set_current_activity(act);

        int32_t ev_id;
        if (gui_activity_wait_event(act, GUI_BUTTON_EVENT, ESP_EVENT_ANY_ID, NULL, &ev_id, NULL, 0)) {
            if (gui_twatch_home_pending()) {
                return;
            }
            if (ev_id == BTN_WALLET_ERASE_PIN_SET) {
                // User opted to set a new wallet-erasing PIN
                set_wallet_erase_pin();
            } else if (ev_id == BTN_WALLET_ERASE_PIN_DISABLE) {
                // User opted to disable/erase wallet-erasing PIN
                JADE_LOGI("Erasing Wallet-Erase PIN");
                storage_erase_wallet_erase_pin();

                await_message_2("Wallet-Erase PIN", "deleted");
            } else if (ev_id == BTN_WALLET_ERASE_PIN_HELP) {
                await_qr_help_activity("blkstrm.com/duress");
            } else if (ev_id == BTN_WALLET_ERASE_PIN_EXIT) {
                // Done
                break;
            }
        }
    }
}

// Handle passphrase preferences
static inline const char* passphrase_frequency_desc_from_flags(const passphrase_freq_t freq, const bool shortname)
{
    return freq == PASSPHRASE_ALWAYS ? "Always Ask"
        : freq == PASSPHRASE_ONCE    ? (shortname ? "Next Login" : "Next Login Only")
                                     : "Disabled";
}
static inline const char* passphrase_method_desc_from_flags(const passphrase_type_t type)
{
    return type == PASSPHRASE_WORDLIST ? "WordList" : "Manual";
}

static void handle_passphrase_prefs()
{
    passphrase_freq_t freq = keychain_get_passphrase_freq();
    passphrase_type_t type = keychain_get_passphrase_type();

    // In some cases may need to use shorter names on smaller displays
    const bool menu_freq_shortname = CONFIG_DISPLAY_WIDTH < 320;
    const bool carousel_freq_shortname = false;

    gui_view_node_t* frequency_item = NULL;
    gui_view_node_t* method_item = NULL;
    gui_activity_t* const act = make_bip39_passphrase_prefs_activity(&frequency_item, &method_item);
    update_menu_item(frequency_item, "Frequency", passphrase_frequency_desc_from_flags(freq, menu_freq_shortname));
    update_menu_item(method_item, "Method", passphrase_method_desc_from_flags(type));
    gui_twatch_home_enable(act);
    gui_set_current_activity(act);

    gui_view_node_t* frequency_textbox = NULL;
    gui_activity_t* const act_freq = make_settings_carousel_activity("Frequency", NULL, &frequency_textbox);
    gui_twatch_home_enable(act_freq);
    gui_update_text(frequency_textbox, passphrase_frequency_desc_from_flags(freq, carousel_freq_shortname));

    gui_view_node_t* method_textbox = NULL;
    gui_activity_t* const act_method = make_settings_carousel_activity("Method", NULL, &method_textbox);
    gui_twatch_home_enable(act_method);
    gui_update_text(method_textbox, passphrase_method_desc_from_flags(type));

    while (true) {
        // Show, and await button click
        gui_set_current_activity(act);

        int32_t ev_id = gui_activity_wait_button(act, BTN_PASSPHRASE_EXIT);
        if (gui_twatch_home_pending()) {
            return;
        }
        if (ev_id == BTN_PASSPHRASE_FREQUENCY) {
            // Never -> Once -> Always -> Once ...
            const passphrase_freq_t original_freq = freq;
            gui_set_current_activity(act_freq);
            while (true) {
                gui_update_text(frequency_textbox, passphrase_frequency_desc_from_flags(freq, carousel_freq_shortname));
                if (gui_activity_wait_event(act_freq, GUI_EVENT, ESP_EVENT_ANY_ID, NULL, &ev_id, NULL, 0)) {
                    if (gui_twatch_home_pending()) {
                        return;
                    }
                    if (ev_id == GUI_TWATCH_BACK_EVENT) {
                        freq = original_freq;
                        break;
                    }
                    if (ev_id == GUI_WHEEL_LEFT_EVENT) {
                        freq = (freq == PASSPHRASE_NEVER  ? PASSPHRASE_ALWAYS
                                : freq == PASSPHRASE_ONCE ? PASSPHRASE_NEVER
                                                          : PASSPHRASE_ONCE);
                    } else if (ev_id == GUI_WHEEL_RIGHT_EVENT) {
                        freq = (freq == PASSPHRASE_NEVER  ? PASSPHRASE_ONCE
                                : freq == PASSPHRASE_ONCE ? PASSPHRASE_ALWAYS
                                                          : PASSPHRASE_NEVER);
                    } else if (ev_id == gui_get_click_event()) {
                        // Done
                        break;
                    }
                }
            }
            update_menu_item(
                frequency_item, "Frequency", passphrase_frequency_desc_from_flags(freq, menu_freq_shortname));
        } else if (ev_id == BTN_PASSPHRASE_METHOD) {
            const passphrase_type_t original_type = type;
            gui_set_current_activity(act_method);
            while (true) {
                gui_update_text(method_textbox, passphrase_method_desc_from_flags(type));
                if (gui_activity_wait_event(act_method, GUI_EVENT, ESP_EVENT_ANY_ID, NULL, &ev_id, NULL, 0)) {
                    if (gui_twatch_home_pending()) {
                        return;
                    }
                    if (ev_id == GUI_TWATCH_BACK_EVENT) {
                        type = original_type;
                        break;
                    }
                    if (ev_id == GUI_WHEEL_LEFT_EVENT || ev_id == GUI_WHEEL_RIGHT_EVENT) {
                        type = (type == PASSPHRASE_FREETEXT ? PASSPHRASE_WORDLIST : PASSPHRASE_FREETEXT);
                    } else if (ev_id == gui_get_click_event()) {
                        // Done
                        break;
                    }
                }
            }
            update_menu_item(method_item, "Method", passphrase_method_desc_from_flags(type));
        } else if (ev_id == BTN_PASSPHRASE_HELP) {
            await_qr_help_activity("blkstrm.com/passphrase");
        } else if (ev_id == BTN_PASSPHRASE_EXIT) {
            // Done
            break;
        }
    }

    // If user updated the passphrase settings, save the new settings
    if (freq != keychain_get_passphrase_freq() || type != keychain_get_passphrase_type()) {
        keychain_set_passphrase_frequency(freq);
        keychain_set_passphrase_type(type);
        keychain_persist_key_flags();
    }
}

// Helper to delete an otp record after user confirms
static bool delete_otp_record(const char* otpname)
{
    JADE_ASSERT(otpname);

    if (!await_yesno_activity_critical("Delete OTP Record", &otpname, 1, false, "blkstrm.com/otp")) {
        return false;
    }

    if (!storage_erase_otp(otpname)) {
        await_error_2("Failed to delete", "OTP record!");
        return false;
    }

    await_message("OTP Record Deleted");
    return true;
}

static bool show_otp_detail_options_activity(
    const otpauth_ctx_t* otp_ctx, const bool initial_confirmation, const bool is_valid, const bool show_delete_btn)
{
    JADE_ASSERT(otp_ctx);
    JADE_ASSERT(otp_ctx->name);

    gui_activity_t* const act = make_view_export_otp_activity(otp_ctx->name);
    int32_t ev_id;

    while (true) {
        gui_set_current_activity(act);

        if (gui_activity_wait_event(act, GUI_BUTTON_EVENT, ESP_EVENT_ANY_ID, NULL, &ev_id, NULL, 0)) {
            if (ev_id == BTN_BACK) {
                return true;
            } else if (ev_id == BTN_OTP_DETAILS_VIEW) {
                show_otp_details_activity(otp_ctx, initial_confirmation, is_valid, show_delete_btn);
            } else if (ev_id == BTN_OTP_DETAILS_EXPORT) {
                show_otp_uri_qr_activity(otp_ctx);
            }
        }
    }
    return true;
}
// HOTP token-code fixed
static bool display_hotp_screen(const otpauth_ctx_t* otp_ctx, const char* token, const bool confirm_only)
{
    JADE_ASSERT(otp_is_valid(otp_ctx));
    JADE_ASSERT(token);

    gui_activity_t* const act = make_show_hotp_code_activity(otp_ctx->name, token, confirm_only);

    while (true) {
        gui_set_current_activity(act);

        const int32_t ev_id = gui_activity_wait_button(act, BTN_OTP_RETAIN_CONFIRM);
        if (ev_id == BTN_OTP_DETAILS) {
            const bool is_valid = true; // asserted above
            const bool initial_confirmation = false;
            const bool show_delete_btn = false;
            const bool retain
                = show_otp_detail_options_activity(otp_ctx, initial_confirmation, is_valid, show_delete_btn);
            JADE_ASSERT(retain); // should be no 'discard' option
        } else if (ev_id == BTN_OTP_DISCARD_DELETE) {
            if (confirm_only || delete_otp_record(otp_ctx->name))
                return false;
        } else if (ev_id == BTN_OTP_RETAIN_CONFIRM) {
            return true;
        }
    }
}

// TOTP token-code display updates with passage of time (unless flagged not to)
static bool display_totp_screen(otpauth_ctx_t* otp_ctx, uint64_t epoch_value, char* token, const size_t token_len,
    const bool confirm_only, const bool auto_update)
{
    JADE_ASSERT(otp_is_valid(otp_ctx));
    JADE_ASSERT(otp_ctx->otp_type == OTPTYPE_TOTP);
    JADE_ASSERT(token);

    char timestr[32];
    ctime_r((time_t*)&epoch_value, timestr);

    gui_view_node_t* txt_ts = NULL;
    gui_view_node_t* txt_code = NULL;
    progress_bar_t time_left = {};
    gui_activity_t* const act
        = make_show_totp_code_activity(otp_ctx->name, timestr, token, confirm_only, &time_left, &txt_ts, &txt_code);
    JADE_ASSERT(txt_ts);
    JADE_ASSERT(txt_code);
    gui_set_current_activity(act);
    vTaskDelay(100 / portTICK_PERIOD_MS);

    // Make an event-data structure to track events - attached to the activity
    wait_event_data_t* const event_data = gui_activity_make_wait_event_data(act);
    JADE_ASSERT(event_data);

    // Register for button events
    gui_activity_register_event(act, GUI_BUTTON_EVENT, ESP_EVENT_ANY_ID, sync_wait_event_handler, event_data);
    int32_t ev_id;

    // Token code updates with time (unless explicitly specified otherwise - eg. test fixed value)
    uint8_t count = epoch_value % otp_ctx->period;
    uint8_t last_count = count;
    while (true) {
        gui_set_current_activity(act);

        // Update values
        if (auto_update) {
            switch (otp_set_default_value(otp_ctx, &epoch_value)) {
            case OTP_ERR_TOTP_TIME: {
                await_error_3("Failed to fetch time.", "Unlock with the", "Blockstream app.");
                return false;
            }
            case OTP_ERR_HOTP_COUNTER: {
                await_error_2("Failed to fetch", "counter!");
                return false;
            }
            case OTP_ERR_OK:
                break;
            }
            ctime_r((time_t*)&epoch_value, timestr);
            gui_update_text(txt_ts, timestr);

            count = epoch_value % otp_ctx->period;
            if (count < last_count) {
                // Wrapped - token code should have changed
                if (!otp_get_auth_code(otp_ctx, token, token_len)) {
                    await_error_2("Failed to calculate", "OTP!");
                    return false;
                }
                gui_update_text(txt_code, token);
            }
            last_count = count;
        }

        // NOTE: this is outside the 'auto-update' check as the
        // progress-bar needs to be updated at least once.
        update_progress_bar(&time_left, otp_ctx->period, count);

        // In a debug unattended ci build, assume 'accept' button pressed after a short delay
#ifndef CONFIG_DEBUG_UNATTENDED_CI
        // update every 1s
        const bool ret = sync_wait_event(event_data, NULL, &ev_id, NULL, 1000 / portTICK_PERIOD_MS) == ESP_OK;
#else
        sync_wait_event(event_data, NULL, &ev_id, NULL, CONFIG_DEBUG_UNATTENDED_CI_TIMEOUT_MS / portTICK_PERIOD_MS);
        const bool ret = true;
        ev_id = BTN_OTP_RETAIN_CONFIRM;
#endif

        if (ret) {
            if (ev_id == BTN_OTP_DETAILS) {
                const bool is_valid = true; // asserted above
                const bool initial_confirmation = false;
                const bool show_delete_btn = false;
                const bool retain
                    = show_otp_detail_options_activity(otp_ctx, initial_confirmation, is_valid, show_delete_btn);
                JADE_ASSERT(retain); // should be no 'discard' option
            } else if (ev_id == BTN_OTP_DISCARD_DELETE) {
                if (confirm_only || delete_otp_record(otp_ctx->name))
                    return false;
            } else if (ev_id == BTN_OTP_RETAIN_CONFIRM) {
                return true;
            }
        }
    }
}

bool display_otp_screen(otpauth_ctx_t* otp_ctx, const uint64_t value, char* token, const size_t token_len,
    const bool confirm_only, const bool auto_update)
{
    JADE_ASSERT(otp_is_valid(otp_ctx));
    JADE_ASSERT(token);

    if (otp_ctx->otp_type == OTPTYPE_TOTP) {
        // Token code updates with time (unless explicitly specified otherwise - eg. test fixed value)
        return display_totp_screen(otp_ctx, value, token, token_len, confirm_only, auto_update);
    } else {
        // NOTE: the 'auto_update' flag is ignored as the hotp counter does not change without
        // the caller making an entirely new 'get token code' request - so the value is fixed.
        // Also, ignore counter value as not displayed.
        return display_hotp_screen(otp_ctx, token, confirm_only);
    }
}

static bool show_otp_code(otpauth_ctx_t* otp_ctx)
{
    JADE_ASSERT(otp_is_valid(otp_ctx));

    // Update context with current default 'moving' element
    uint64_t value = 0;
    switch (otp_set_default_value(otp_ctx, &value)) {
    case OTP_ERR_TOTP_TIME: {
        await_error_3("Failed to fetch time.", "Unlock with the", "Blockstream app.");
        return false;
    }
    case OTP_ERR_HOTP_COUNTER: {
        await_error_2("Failed to fetch", "counter!");
        return false;
    }
    case OTP_ERR_OK:
        break;
    }

    // Calculate token
    char token[OTP_MAX_TOKEN_LEN];
    if (!otp_get_auth_code(otp_ctx, token, sizeof(token))) {
        await_error_2("Failed to calculate", "OTP!");
        return false;
    }

    // totp token/code updates with time
    const bool auto_update = true;
    const bool confirm_only = false;
    display_otp_screen(otp_ctx, value, token, sizeof(token), confirm_only, auto_update);
    return true;
}

static void handle_view_otps(void)
{
    char names[OTP_MAX_RECORDS][NVS_KEY_NAME_MAX_SIZE]; // Sufficient
    const size_t num_names = sizeof(names) / sizeof(names[0]);
    size_t num_otp_records = 0;
    bool done = storage_get_all_otp_names(names, num_names, &num_otp_records);
    JADE_ASSERT(done);

    if (num_otp_records == 0) {
        await_message_2("No OTP records", "registered");
        return;
    }

    size_t selected = 0;
    gui_view_node_t* otpname = NULL;
    gui_activity_t* const act = make_settings_carousel_activity("View OTP", NULL, &otpname);
    gui_update_text(otpname, names[selected]);
    gui_twatch_home_enable(act);
    gui_set_current_activity(act);
    int32_t ev_id;

    const size_t limit = num_otp_records + 1;
    done = false;
    while (!done) {
        JADE_ASSERT(selected <= limit);
        gui_update_text(otpname, selected < num_otp_records ? names[selected] : "[Cancel]");

        if (gui_activity_wait_event(act, GUI_EVENT, ESP_EVENT_ANY_ID, NULL, &ev_id, NULL, 0)) {
            if (gui_twatch_home_pending() || ev_id == GUI_TWATCH_BACK_EVENT) {
                return;
            }
            switch (ev_id) {
            case GUI_WHEEL_LEFT_EVENT:
                selected = (selected + limit - 1) % limit;
                break;

            case GUI_WHEEL_RIGHT_EVENT:
                selected = (selected + 1) % limit;
                break;

            default:
                if (ev_id == gui_get_click_event()) {
                    done = true;
                    break;
                }
            }
        }
    }
    if (selected >= num_otp_records) {
        // Back/exit
        return;
    }

    // Load selected OTP record from storage given the name
    JADE_ASSERT(selected < num_otp_records);
    char otp_uri[OTP_MAX_URI_LEN];
    SENSITIVE_PUSH(otp_uri, sizeof(otp_uri));
    otpauth_ctx_t otp_ctx = { .name = names[selected] };

    size_t written = 0;
    const bool is_valid = otp_load_uri(names[selected], otp_uri, sizeof(otp_uri), &written) && written
        && otp_uri_to_ctx(otp_uri, written, &otp_ctx) && otp_is_valid(&otp_ctx);

    // We will display the names of invalid entries and allow the user to delete
    if (!is_valid || !show_otp_code(&otp_ctx)) {
        JADE_LOGE("Error loading or executing otp record: %s", names[selected]);
        const bool initial_confirmation = false;
        const bool show_delete_btn = true;
        if (!show_otp_detail_options_activity(&otp_ctx, initial_confirmation, is_valid, show_delete_btn)) {
            // Delete invalid record
            delete_otp_record(otp_ctx.name);
        }
    }
    SENSITIVE_POP(otp_uri);
}

// NOTE: Only boards listed here have brightness controls
#if defined(CONFIG_BOARD_TYPE_JADE_V1_1) || defined(CONFIG_BOARD_TYPE_JADE_V2_ANY)                                     \
    || defined(CONFIG_BOARD_TYPE_WS_TOUCH_LCD2) || defined(CONFIG_BOARD_TYPE_WS_TOUCH_LCD35)                           \
    || defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAY) || defined(CONFIG_BOARD_TYPE_M5_STICKC_PLUS_2)                         \
    || defined(CONFIG_BOARD_TYPE_TTGO_TWATCHS3)
static void handle_screen_brightness(void)
{
#ifdef CONFIG_BOARD_TYPE_TTGO_TWATCHS3
    static const char* const labels[] = { "Minimum (1/5)", "Low (2/5)", "Medium (3/5)",
        "High (4/5)", "Maximum (5/5)", "Auto (power-aware)" };
    const uint8_t stored = storage_get_brightness();
    const uint8_t initial = stored >= BACKLIGHT_MIN && stored <= TWATCH_BRIGHTNESS_AUTO
        ? stored : BACKLIGHT_MAX;
    uint8_t level = initial;
    while (true) {
        if (power_backlight_on(level) != ESP_OK) {
            (void)power_backlight_on(initial);
            await_error("Brightness unavailable");
            return;
        }
        const char* lines[] = { labels[level - BACKLIGHT_MIN],
            level == TWATCH_BRIGHTNESS_AUTO ? "Battery and USB based" : "Manual brightness",
            level == TWATCH_BRIGHTNESS_AUTO ? "Not a light sensor" : "Preview before saving" };
        btn_data_t hdr[] = {
            { .txt = "=", .font = JADE_SYMBOLS_16x16_FONT, .ev_id = BTN_BACK },
            { .txt = "Save", .font = GUI_DEFAULT_FONT, .ev_id = BTN_YES }
        };
        btn_data_t ftr[] = {
            { .txt = "-", .font = GUI_DEFAULT_FONT, .ev_id = BTN_TWATCH_BRIGHTNESS_LOWER },
            { .txt = "+", .font = GUI_DEFAULT_FONT, .ev_id = BTN_TWATCH_BRIGHTNESS_HIGHER }
        };
        gui_activity_t* const page = make_show_message_activity(lines, 3, "Brightness", hdr, 2, ftr, 2);
        gui_twatch_scroll_labels(page->root_node);
        // Keep the touch-based settings navigation bounded; caller rebuilds its menu.
        gui_twatch_home_enable(page);
        gui_set_current_activity_ex(page, true);
        int32_t event = BTN_EVENT_TIMEOUT;
        if (!gui_activity_wait_event(page, GUI_BUTTON_EVENT, ESP_EVENT_ANY_ID, NULL, &event, NULL, 0)
            || event == BTN_BACK || gui_twatch_home_pending()) {
            (void)power_backlight_on(initial);
            return;
        }
        if (event == BTN_YES) {
            // An idle wake may have restored the stored mode while previewing.
            if (power_backlight_on(level) != ESP_OK || (level != stored && !storage_set_brightness(level))) {
                (void)power_backlight_on(initial);
                await_error("Brightness not saved");
            }
            return;
        }
        if (event == BTN_TWATCH_BRIGHTNESS_LOWER && level > BACKLIGHT_MIN) {
            --level;
        } else if (event == BTN_TWATCH_BRIGHTNESS_HIGHER && level < TWATCH_BRIGHTNESS_AUTO) {
            ++level;
        }
    }
#else
    static const char* LABELS[] = { "Min(1)", "Low(2)", "Medium(3)", "High(4)", "Max(5)" };
    const uint8_t max_brightness = sizeof(LABELS) / sizeof(LABELS[0]);

    const uint8_t initial_brightness = storage_get_brightness();
    uint8_t new_brightness = initial_brightness;
    if (new_brightness < BACKLIGHT_MIN) {
        new_brightness = BACKLIGHT_MIN;
    }
    if (new_brightness > max_brightness) {
        new_brightness = max_brightness;
    }

    gui_view_node_t* item_text = NULL;
    gui_activity_t* const act = make_carousel_activity("Brightness", NULL, &item_text);
    JADE_ASSERT(item_text);
    gui_update_text(item_text, LABELS[new_brightness - 1]);
    gui_set_current_activity(act);

    int32_t ev_id;
    bool done = false;
    while (!done) {
        // wait for a GUI event
        gui_activity_wait_event(act, GUI_EVENT, ESP_EVENT_ANY_ID, NULL, &ev_id, NULL, 0);

#if defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAY)
        // Match TTGO value-selection direction to the rest of its numeric entry UI.
        if (ev_id == GUI_WHEEL_LEFT_EVENT) {
            ev_id = GUI_WHEEL_RIGHT_EVENT;
        } else if (ev_id == GUI_WHEEL_RIGHT_EVENT) {
            ev_id = GUI_WHEEL_LEFT_EVENT;
        }
#endif

        switch (ev_id) {
        case GUI_WHEEL_LEFT_EVENT:
            if (new_brightness > BACKLIGHT_MIN) {
                power_backlight_on(--new_brightness);
                gui_update_text(item_text, LABELS[new_brightness - 1]);
            }
            break;

        case GUI_WHEEL_RIGHT_EVENT:
            if (new_brightness < max_brightness) {
                power_backlight_on(++new_brightness);
                gui_update_text(item_text, LABELS[new_brightness - 1]);
            }
            break;

        default:
            done = (ev_id == gui_get_click_event());
        }
    }

    // Persist updated preferences
    if (new_brightness != initial_brightness) {
        storage_set_brightness(new_brightness);
    }
#endif // CONFIG_BOARD_TYPE_TTGO_TWATCHS3
}
#endif

static void update_idle_timeout_text(gui_view_node_t* timeout_text, const uint16_t timeout)
{
    JADE_ASSERT(timeout_text);
    char txt[16];

    // Prefer to display in minutes
    if (timeout == UINT16_MAX) {
        const int ret = snprintf(txt, sizeof(txt), "Disabled");
        JADE_ASSERT(ret > 0 && ret < sizeof(txt));
    } else if (timeout == 60) {
        const int ret = snprintf(txt, sizeof(txt), "1 minute");
        JADE_ASSERT(ret > 0 && ret < sizeof(txt));
    } else if (timeout % 60 == 0) {
        const int ret = snprintf(txt, sizeof(txt), "%u minutes", timeout / 60);
        JADE_ASSERT(ret > 0 && ret < sizeof(txt));
    } else {
        const int ret = snprintf(txt, sizeof(txt), "%u seconds", timeout);
        JADE_ASSERT(ret > 0 && ret < sizeof(txt));
    }
    gui_update_text(timeout_text, txt);
}

static void handle_idle_timeout(void)
{
    static const uint16_t VALUES[] = {
        60, 120, 180, 300, 600, 900, 1200, 1800, 3600, UINT16_MAX // UINT16_MAX == OFF
    };
    static const uint16_t num_values = sizeof(VALUES) / sizeof(VALUES[0]);

    // Get/track the idle timeout
    const uint16_t initial_timeout = storage_get_idle_timeout();
    uint16_t new_timeout = initial_timeout;

    // Find the position in the list of allowed values
    // (NOTE: UINT16_MAX as final value prevents off-the-end)
    uint8_t pos = 0;
    while (VALUES[pos] < new_timeout) {
        ++pos;
    }

    gui_view_node_t* item_text = NULL;
    gui_activity_t* const act = make_settings_carousel_activity("Idle Timeout", NULL, &item_text);
    JADE_ASSERT(item_text);
    update_idle_timeout_text(item_text, new_timeout);
    gui_twatch_home_enable(act);
    gui_set_current_activity(act);

    int32_t ev_id;
    bool done = false;
    while (!done) {
        // wait for a GUI event
        gui_activity_wait_event(act, GUI_EVENT, ESP_EVENT_ANY_ID, NULL, &ev_id, NULL, 0);
        if (gui_twatch_home_pending() || ev_id == GUI_TWATCH_BACK_EVENT) {
            return;
        }

        switch (ev_id) {
        case GUI_WHEEL_LEFT_EVENT:
            pos = (pos + num_values - 1) % num_values;
            new_timeout = VALUES[pos];
            update_idle_timeout_text(item_text, new_timeout);
            break;

        case GUI_WHEEL_RIGHT_EVENT:
            pos = (pos + 1) % num_values;
            new_timeout = VALUES[pos];
            update_idle_timeout_text(item_text, new_timeout);
            break;

        default:
            done = (ev_id == gui_get_click_event());
        }
    }

    // Persist updated preferences
    if (new_timeout != initial_timeout) {
        storage_set_idle_timeout(new_timeout);
    }
}

#ifndef TWATCH_FLUID_ENABLED
static void update_home_screen_item_highlight_color(gui_view_node_t* item)
{
    JADE_ASSERT(item);
    JADE_ASSERT(item->parent);
    JADE_ASSERT(item->parent->kind == FILL);
    gui_set_color(item->parent, gui_get_highlight_color());
}

#endif

static void handle_display_theme(void)
{
    static const char* THEME_NAMES[GUI_NUM_DISPLAY_THEMES]
        = {
#ifdef CONFIG_BOARD_TYPE_TTGO_TWATCHS3
        "Professional Gold",
#else
        "Jade Green",
#endif
        "Bitcoin Orange", "Liquid Blue", "Cypherpunk Black", "Open-Source Opal"
#ifdef CONFIG_BOARD_TYPE_TTGO_TWATCHS3
        , "Jade Green"
#endif
    };
    JADE_ASSERT(GUI_NUM_DISPLAY_THEMES < GUI_FLAGS_THEMES_MASK);

    const uint8_t initial_gui_flags = storage_get_gui_flags();
    const uint8_t initial_theme = initial_gui_flags & GUI_FLAGS_THEMES_MASK;

    uint8_t new_theme = initial_theme < GUI_NUM_DISPLAY_THEMES ? initial_theme : 0;

    gui_view_node_t* item_text = NULL;
    gui_activity_t* const act = make_settings_carousel_activity("Theme", NULL, &item_text);
    JADE_ASSERT(item_text);
    gui_update_text(item_text, THEME_NAMES[new_theme]);
    gui_twatch_home_enable(act);
    gui_set_current_activity(act);

    int32_t ev_id;
    bool done = false;
    while (!done) {
        // wait for a GUI event
        gui_activity_wait_event(act, GUI_EVENT, ESP_EVENT_ANY_ID, NULL, &ev_id, NULL, 0);
        if (gui_twatch_home_pending() || ev_id == GUI_TWATCH_BACK_EVENT) {
            gui_set_highlight_color(initial_theme < GUI_NUM_DISPLAY_THEMES ? initial_theme : 0);
            return;
        }

        switch (ev_id) {
        case GUI_WHEEL_LEFT_EVENT:
            new_theme = (new_theme + GUI_NUM_DISPLAY_THEMES - 1) % GUI_NUM_DISPLAY_THEMES;
            gui_set_highlight_color(new_theme);
            update_carousel_highlight_color(item_text, gui_get_highlight_color(), true);
            gui_update_text(item_text, THEME_NAMES[new_theme]);
            break;

        case GUI_WHEEL_RIGHT_EVENT:
            new_theme = (new_theme + 1) % GUI_NUM_DISPLAY_THEMES;
            gui_set_highlight_color(new_theme);
            update_carousel_highlight_color(item_text, gui_get_highlight_color(), true);
            gui_update_text(item_text, THEME_NAMES[new_theme]);
            break;

        default:
            done = (ev_id == gui_get_click_event());
        }
    }

    // Persist updated preferences
    if (new_theme != initial_theme) {
        JADE_ASSERT(new_theme < GUI_FLAGS_THEMES_MASK);
        const uint8_t new_gui_flags
            = (new_theme & GUI_FLAGS_THEMES_MASK) | (initial_gui_flags & ~GUI_FLAGS_THEMES_MASK);
        storage_set_gui_flags(new_gui_flags);

        // Also update top-level (long-lived) home screen with new colors
#ifndef TWATCH_FLUID_ENABLED
        update_home_screen_item_highlight_color(home_screen_selected_entry.symbol);
        update_home_screen_item_highlight_color(home_screen_selected_entry.text);
#endif
    }
}

static void handle_flip_orientation(void)
{
    const uint8_t initial_gui_flags = storage_get_gui_flags();
    const bool initial_flipped_orientation = initial_gui_flags & GUI_FLAGS_FLIP_ORIENTATION;
    const bool new_flipped_orientation = gui_set_flipped_orientation(!initial_flipped_orientation); // toggle

    if (new_flipped_orientation != initial_flipped_orientation) {
        const uint8_t new_gui_flags = new_flipped_orientation ? initial_gui_flags | GUI_FLAGS_FLIP_ORIENTATION
                                                              : initial_gui_flags & ~GUI_FLAGS_FLIP_ORIENTATION;
        storage_set_gui_flags(new_gui_flags);
    }

    // Repaint the screen (as now inverted/rotated)
    const gui_activity_t* const act = gui_current_activity();
    if (act) {
        gui_repaint(act->root_node);
    }
}

#if defined(CONFIG_HAS_CAMERA) && !defined(CONFIG_BOARD_TYPE_JADE_ANY)
static void handle_camera_rotate(void)
{
    // Toggle the extra 180-degree camera image rotation - takes effect
    // next time the camera is used
    const uint8_t gui_flags = storage_get_gui_flags();
    storage_set_gui_flags(gui_flags ^ GUI_FLAGS_CAMERA_ROTATED);
}
#endif

#ifdef CONFIG_HAS_CAMERA
static void handle_pinserver_scan(void)
{
    if (keychain_has_pin()) {
        // Not allowed if wallet initialised
        await_error_3("Set Oracle not", "permitted once", "wallet initialized");
        return;
    }

    char* type;
    uint8_t* data = NULL;
    size_t data_len = 0;
    if (!bcur_scan_qr(NULL, &type, &data, &data_len, 0, "blkstrm.com/oracle")) {
        // Scan aborted
        JADE_ASSERT(!type);
        JADE_ASSERT(!data);
        return;
    }

    if (!type || strcasecmp(type, BCUR_TYPE_JADE_UPDPS) || !data || !data_len) {
        await_error("Failed to parse Oracle data");
        goto cleanup;
    }

    if (!handle_update_pinserver_qr(data, data_len)) {
        JADE_LOGD("Failed to persist Oracle details");
        goto cleanup;
    }

    await_message("Oracle details updated");

cleanup:
    free(type);
    free(data);
}
#endif // CONFIG_HAS_CAMERA

static void handle_pinserver_reset(void)
{
    if (keychain_has_pin()) {
        // Not allowed if wallet initialised
        await_error_3("Reset Oracle not", "permitted once", "wallet initialized");
        return;
    }

    const char* question[] = { "Reset Oracle details", "and certificate?" };
    if (await_yesno_activity("Reset Oracle", question, 2, false, NULL)) {
        if (!reset_pinserver()) {
            await_error("Error resetting Oracle");
        }
    }
}

// Device info
#ifdef CONFIG_BOARD_TYPE_TTGO_TWATCHS3
// Read-only information pages: no eFuse writes, secrets or wallet state changes.
static bool twatch_info_page(const char* title, const char* lines[], size_t count, bool more)
{
    btn_data_t hdr[] = {
        { .txt = "=", .font = JADE_SYMBOLS_16x16_FONT, .ev_id = BTN_BACK },
        { .txt = NULL, .font = GUI_DEFAULT_FONT, .ev_id = GUI_BUTTON_EVENT_NONE }
    };
    btn_data_t footer = { .txt = more ? "Next" : "Done", .font = GUI_DEFAULT_FONT,
        .ev_id = BTN_YES, .borders = GUI_BORDER_TOP };
    gui_activity_t* const page = make_show_message_activity(lines, count, title, hdr, 2, &footer, 1);
    // Read-only diagnostic pages: scroll clipped single-line labels, not signing data.
    gui_twatch_scroll_labels(page->root_node);
    gui_twatch_home_enable(page);
    gui_set_current_activity_ex(page, true);
    int32_t event;
    while (gui_activity_wait_event(page, GUI_BUTTON_EVENT, ESP_EVENT_ANY_ID, NULL, &event, NULL, 0)) {
        if (event == BTN_BACK || gui_twatch_home_pending()) {
            return false;
        }
        if (event == BTN_YES) {
            return true;
        }
    }
    return false;
}

// Local, read-only info rows. The caller supplies the same sampled values as
// the original diagnostic pages; no hardware status is inferred by this UI.
static uint32_t twatch_security_info_pixels[] = {
    0x00000000, 0xff80007e, 0x0781e001, 0x380e0070, 0x3c181c00, 0x303c0c18,
    0x06303c0c, 0x3c066000, 0x603c0660, 0x06603c06, 0x3c06603c, 0x303c0c60,
    0x18303c0c, 0x0038183c, 0x0e00701c, 0x800781e0, 0x7e0001ff, 0x00000000
};
static const Icon twatch_security_info_icon = { .width = 24, .height = 24, .data = twatch_security_info_pixels };
static uint32_t twatch_security_dot_pixels[] = { 0x9fe3f000, 0xe7f9fe7f, 0x00fc7f9f, 0x00000000 };
static const Icon twatch_security_dot_icon = { .width = 10, .height = 10, .data = twatch_security_dot_pixels };

static bool twatch_security_guide_page(const char* title, const char* lines[], const char* help[][3],
    size_t count, bool live)
{
    JADE_ASSERT(count > 0 && count <= 4);
    size_t offset = 0;
    for (;;) {
        gui_activity_t* page = gui_make_activity();
        gui_view_node_t *layout, *heading, *status, *rows, *node;
        gui_make_vsplit(&layout, GUI_SPLIT_RELATIVE, 4, 18, 12, 50, 20);
        gui_set_parent(layout, page->root_node);
        gui_make_hsplit(&heading, GUI_SPLIT_RELATIVE, 2, 18, 82);
        gui_set_parent(heading, layout);
        btn_data_t back = { .txt = "=", .font = JADE_SYMBOLS_16x16_FONT, .ev_id = BTN_BACK };
        add_button(heading, &back);
        gui_make_text_font(&node, title, TFT_WHITE, GUI_TITLE_FONT);
        gui_set_align(node, GUI_ALIGN_CENTER, GUI_ALIGN_MIDDLE);
        gui_set_parent(node, heading);

        gui_make_hsplit(&status, GUI_SPLIT_RELATIVE, 3, 23, 8, 69);
        gui_set_parent(status, layout);
        gui_make_vsplit(&node, GUI_SPLIT_RELATIVE, 1, 100);
        gui_set_parent(node, status);
        if (live) {
            gui_make_icon(&node, &twatch_security_dot_icon, GUI_BLOCKSTREAM_JADE_GREEN, NULL);
            gui_set_align(node, GUI_ALIGN_CENTER, GUI_ALIGN_MIDDLE);
        } else {
            gui_make_vsplit(&node, GUI_SPLIT_RELATIVE, 1, 100);
        }
        gui_set_parent(node, status);
        gui_make_text_font(&node, live ? "Live Status" : "Policy / Build",
            live ? GUI_BLOCKSTREAM_JADE_GREEN : TFT_WHITE, UBUNTU16_FONT);
        gui_set_align(node, GUI_ALIGN_LEFT, GUI_ALIGN_MIDDLE);
        gui_set_parent(node, status);

        rows = make_even_split(UI_COLUMN, 3);
        gui_set_parent(rows, layout);
        for (size_t slot = 0; slot < 3; ++slot) {
            const size_t i = offset + slot;
            if (i >= count) {
                gui_make_vsplit(&node, GUI_SPLIT_RELATIVE, 1, 100);
                gui_set_parent(node, rows);
                continue;
            }
            gui_view_node_t *button, *row;
            gui_make_button(&button, TFT_BLACK, GUI_BLOCKSTREAM_JADE_GREEN,
                BTN_TWATCH_SECURITY_INFO_0 + slot, NULL);
            gui_set_parent(button, rows);
            gui_set_borders(button, GUI_BLOCKSTREAM_BUTTONBORDER_GREY, 1, GUI_BORDER_BOTTOM);
            gui_make_hsplit(&row, GUI_SPLIT_RELATIVE, 2, 86, 14);
            gui_set_parent(row, button);
            const char* sep = strstr(lines[i], ": ");
            if (sep) {
                char label[48];
                const size_t label_len = sep - lines[i];
                JADE_ASSERT(label_len < sizeof(label));
                memcpy(label, lines[i], label_len);
                label[label_len] = '\0';
                gui_view_node_t* text_rows = make_even_split(UI_COLUMN, 2);
                gui_set_padding(text_rows, GUI_MARGIN_ALL_DIFFERENT, 0, 0, 0, 4);
                gui_set_parent(text_rows, row);
                gui_make_text_font(&node, label, TFT_WHITE, UBUNTU16_FONT);
                gui_set_align(node, GUI_ALIGN_LEFT, GUI_ALIGN_MIDDLE);
                gui_set_parent(node, text_rows);
                gui_twatch_scroll_labels(node);
                // Only explicitly positive hardware states use green.
                // Build flags, clear fuses and unknown values never do.
                const bool active = live && (strcmp(lines[i], "Secure Boot v2: ON") == 0
                    || strcmp(lines[i], "Flash enc: Release") == 0
                    || strcmp(lines[i], "Pad JTAG: Hard disabled") == 0
                    || strcmp(lines[i], "USB JTAG: Disabled") == 0
                    || strcmp(lines[i], "ROM: Disabled") == 0);
                gui_make_text_font(&node, sep + 2, active ? GUI_BLOCKSTREAM_JADE_GREEN : TFT_WHITE, UBUNTU16_FONT);
                gui_set_colors(node, active ? GUI_BLOCKSTREAM_JADE_GREEN : TFT_WHITE, TFT_WHITE);
                gui_set_align(node, GUI_ALIGN_LEFT, GUI_ALIGN_MIDDLE);
                gui_set_parent(node, text_rows);
                gui_twatch_scroll_labels(node);
            } else {
                gui_make_text_font(&node, lines[i], TFT_WHITE, UBUNTU16_FONT);
                gui_set_align(node, GUI_ALIGN_LEFT, GUI_ALIGN_MIDDLE);
                gui_set_padding(node, GUI_MARGIN_ALL_DIFFERENT, 0, 0, 0, 4);
                gui_set_parent(node, row);
                gui_twatch_scroll_labels(node);
            }
            gui_make_icon(&node, &twatch_security_info_icon, TFT_WHITE, NULL);
            gui_set_align(node, GUI_ALIGN_CENTER, GUI_ALIGN_MIDDLE);
            gui_set_parent(node, row);
        }

        gui_view_node_t* fill;
        gui_make_fill(&fill, GUI_BLOCKSTREAM_JADE_GREEN, FILL_PLAIN, NULL);
        gui_make_text_font(&node, "Next", TFT_WHITE, GUI_DEFAULT_FONT);
        gui_set_align(node, GUI_ALIGN_CENTER, GUI_ALIGN_MIDDLE);
        gui_set_parent(node, fill);
        btn_data_t next = { .content = fill, .ev_id = BTN_YES, .borders = GUI_BORDER_ALL };
        add_button(layout, &next);
        gui_set_colors(next.btn, GUI_BLOCKSTREAM_JADE_GREEN, GUI_BLOCKSTREAM_JADE_GREEN);
        gui_set_borders(next.btn, GUI_BLOCKSTREAM_JADE_GREEN, 2, GUI_BORDER_ALL);
        gui_set_borders_selected_color(next.btn, TFT_WHITE);
        gui_twatch_home_enable(page);
        gui_set_current_activity_ex(page, true);
        int32_t event;
        bool redraw = false;
        while (gui_activity_wait_event(page, GUI_BUTTON_EVENT, ESP_EVENT_ANY_ID, NULL, &event, NULL, 0)) {
            if (event == BTN_BACK || gui_twatch_home_pending()) {
                return false;
            }
            if (event == BTN_YES) {
                if (offset + 3 >= count) {
                    return true;
                }
                offset += 3;
                redraw = true;
                break;
            }
            if (event >= BTN_TWATCH_SECURITY_INFO_0 && event <= BTN_TWATCH_SECURITY_INFO_2) {
                const size_t i = offset + event - BTN_TWATCH_SECURITY_INFO_0;
                if (i >= count) {
                    continue;
                }
                const char* details[] = { lines[i], help[i][0], help[i][1], help[i][2] };
                twatch_info_page("Security Info", details, 4, false);
                if (gui_twatch_home_pending()) {
                    return false;
                }
                redraw = true;
                break;
            }
        }
        if (!redraw) {
            return false;
        }
    }
}

static void twatch_show_security_center(void)
{
#if defined(CONFIG_EFUSE_VIRTUAL) || defined(CONFIG_EFUSE_VIRTUAL_KEEP_IN_FLASH)
    const char* warning[] = { "Virtual eFuses", "Not hardware protection", "Use a production build" };
    if (!twatch_info_page("Security Center", warning, 3, true)) {
        return;
    }
#else
    const bool sb = esp_secure_boot_enabled();
    const esp_flash_enc_mode_t fe = esp_get_flash_encryption_mode();
    const bool pad = esp_efuse_read_field_bit(ESP_EFUSE_DIS_PAD_JTAG);
    const bool usb = esp_efuse_read_field_bit(ESP_EFUSE_DIS_USB_JTAG)
        || esp_efuse_read_field_bit(ESP_EFUSE_DIS_USB_SERIAL_JTAG);
    const char* boot_lines[] = {
        sb ? "Secure Boot v2: ON" : "Secure Boot v2: OFF",
        fe == ESP_FLASH_ENC_MODE_RELEASE ? "Flash enc: Release"
            : fe == ESP_FLASH_ENC_MODE_DEVELOPMENT ? "Flash enc: Development"
            : fe == ESP_FLASH_ENC_MODE_DISABLED ? "Flash enc: OFF" : "Flash enc: Unknown",
        "Hardware status"
    };
    const char* boot_lines_help[][3] = {
        { "Checks boot signatures", "Blocks unsigned firmware", "See current hardware state" },
        { "Encrypts flash at rest", "Release restricts writes", "Not a full device audit" },
        { "Read from chip at entry", "Not a simulated scan", "Not a certification" },
    };
    if (!twatch_security_guide_page("Security Center", boot_lines, boot_lines_help, 3, true)) {
        return;
    }
    const char* jtag_lines[] = {
        pad ? "Pad JTAG: Hard disabled" : "Pad JTAG: Fuse clear",
        usb ? "USB JTAG: Disabled" : "USB JTAG: Fuse clear",
        "Clear does not prove access"
    };
    const char* jtag_lines_help[][3] = {
        { "External chip debug port", "A set fuse disables it", "Clear is not proof of access" },
        { "USB debug interface", "Fuses can disable it", "Clear is not proof of access" },
        { "Other controls may apply", "A clear fuse alone", "Does not prove debug access" },
    };
    if (!twatch_security_guide_page("Debug Ports", jtag_lines, jtag_lines_help, 3, true)) {
        return;
    }
    const bool rom = esp_efuse_read_field_bit(ESP_EFUSE_DIS_DOWNLOAD_MODE);
    const bool secure_dl = esp_efuse_read_field_bit(ESP_EFUSE_ENABLE_SECURITY_DOWNLOAD);
    const bool serial_dl = esp_efuse_read_field_bit(ESP_EFUSE_DIS_USB_SERIAL_JTAG_DOWNLOAD_MODE)
        || esp_efuse_read_field_bit(ESP_EFUSE_DIS_USB_SERIAL_JTAG);
    const bool otg_dl = esp_efuse_read_field_bit(ESP_EFUSE_DIS_USB_OTG_DOWNLOAD_MODE);
    const char* rom_lines[] = {
        rom ? "ROM: Disabled" : secure_dl ? "ROM: Secure mode" : "ROM: Unrestricted",
        serial_dl ? "USB serial ROM: Blocked" : "USB serial ROM: Fuse clear",
        otg_dl ? "USB OTG ROM: Fuse set" : "USB OTG ROM: Fuse clear",
        "Global ROM lock overrides"
    };
    const char* rom_lines_help[][3] = {
        { "Built-in recovery loader", "Secure mode restricts it", "Disabled blocks ROM mode" },
        { "USB serial download", "Fuse state is shown", "Global ROM lock overrides" },
        { "USB OTG download path", "Fuse state is shown", "Global ROM lock overrides" },
        { "Global ROM lock applies", "Across loader interfaces", "Fuse clear is not proof" },
    };
    if (!twatch_security_guide_page("ROM Download", rom_lines, rom_lines_help, 4, true)) {
        return;
    }
    char fuse_version[40], app_version[40];
    size_t secure_version = 0;
    if (esp_efuse_read_field_cnt(ESP_EFUSE_SECURE_VERSION, &secure_version) == ESP_OK) {
        snprintf(fuse_version, sizeof(fuse_version), "eFuse version: %u", (unsigned)secure_version);
    } else {
        snprintf(fuse_version, sizeof(fuse_version), "eFuse version: Unknown");
    }
    snprintf(app_version, sizeof(app_version), "App secure ver: %lu", (unsigned long)running_app_info.secure_version);
    const char* versions[] = {
#ifdef CONFIG_BOOTLOADER_APP_ANTI_ROLLBACK
        "Anti-rollback: Configured",
#else
        "Anti-rollback: Not configured",
#endif
        fuse_version, app_version, "Build flag + fuse readout"
    };
    const char* versions_help[][3] = {
        { "Build flag only", "Can reject older versions", "See secure version values" },
        { "Hardware secure version", "Minimum version counter", "Read from eFuses" },
        { "Running app secure version", "Compare with eFuse value", "Not the release version" },
        { "Build flag and fuse data", "Shown separately", "Not a certification" },
    };
    if (!twatch_security_guide_page("Anti-Rollback", versions, versions_help, 4, false)) {
        return;
    }
#endif
    const char* policy[] = {
#ifdef CONFIG_DISPLAY_TOUCH_DIRECT
        "Marked critical: Hold 3s",
        "No physical button needed",
        "Moved or interrupted: Cancel",
#else
        "Direct touch not configured",
        "Use normal navigation",
#endif
        "No security certification"
    };
    const char* policy_help[][3] = {
#ifdef CONFIG_DISPLAY_TOUCH_DIRECT
        { "Critical actions use", "The configured approval", "Policy shown above" },
        { "Touch holds require time", "Crown is for navigation", "No approval bypass" },
        { "Moved or released touch", "Cancels a critical hold", "In direct-touch builds" },
#else
        { "Direct touch is absent", "Use configured controls", "No touch hold policy" },
        { "Use normal navigation", "Follow device prompts", "No change to approval" },
#endif
        { "Policy is not proof", "Of overall device security", "No certification" },
    };
    if (!twatch_security_guide_page("Approval Policy", policy, policy_help, sizeof(policy) / sizeof(policy[0]), false)) {
        return;
    }
    const char* build_lines[] = {
#ifdef CONFIG_BT_ENABLED
        "Bluetooth: Compiled in",
#else
        "Bluetooth: Not compiled",
#endif
#ifdef CONFIG_TINYUSB_CDC_ENABLED
        "USB CDC: Compiled in",
#else
        "USB CDC: Not configured",
#endif
#ifdef CONFIG_DEBUG_MODE
        "Debug build: YES",
#else
        "Debug build: NO",
#endif
#ifdef CONFIG_NVS_ENCRYPTION
        "NVS enc: Configured",
#else
        "NVS enc: Not configured",
#endif
    };
    const char* build_lines_help[][3] = {
        { "Bluetooth build support", "Not a live radio state", "See status icon for radio" },
        { "USB serial build support", "Not a live connection", "No cable state shown" },
        { "Debug build configuration", "Not a hardware fuse", "See Debug Ports for fuses" },
        { "NVS encryption build flag", "Not a runtime key audit", "Protects configured storage" },
    };
    if (!twatch_security_guide_page("Build Security", build_lines, build_lines_help, 4, false)) {
        return;
    }
    const char* version_lines[] = { "Running firmware version:", running_app_info.version };
    if (!twatch_info_page("Firmware", version_lines, 2, true)) {
        return;
    }
    // This is the app ELF digest from the descriptor, not the signed OTA hash.
    char digest[4][17];
    const char* digest_lines[] = { digest[0], digest[1], digest[2], digest[3] };
    for (size_t row = 0; row < 4; ++row) {
        for (size_t col = 0; col < 8; ++col) {
            snprintf(&digest[row][col * 2], 3, "%02x", (unsigned)running_app_info.app_elf_sha256[row * 8 + col]);
        }
    }
    twatch_info_page("App ELF SHA256", digest_lines, 4, false);
}

static void twatch_show_diagnostics(void)
{
    char psram[40], ram[40], dma[40];
    snprintf(psram, sizeof(psram), "PSRAM: %u/%u KiB",
        (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
        (unsigned)(esp_psram_is_initialized() ? esp_psram_get_size() / 1024 : 0));
    snprintf(ram, sizeof(ram), "Internal free: %u KiB",
        (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024));
    snprintf(dma, sizeof(dma), "DMA largest: %u KiB",
        (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA) / 1024));
    const char* memory[] = { psram, ram, dma };
    if (!twatch_info_page("Memory Diagnostics", memory, 3, true)) {
        return;
    }
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    char revision[32], cores[32], reset[32];
    snprintf(revision, sizeof(revision), "ESP32-S3 rev: %u", (unsigned)chip.revision);
    snprintf(cores, sizeof(cores), "CPU cores: %u", (unsigned)chip.cores);
    snprintf(reset, sizeof(reset), "Reset reason: %u", (unsigned)esp_reset_reason());
    const char* system[] = { revision, cores, reset, "Power: see Device Info" };
    if (!twatch_info_page("Hardware Diagnostics", system, 4, true)) {
        return;
    }
    uint32_t rtc_epoch;
    const uint32_t synced = storage_get_twatch_rtc_sync();
    const bool rtc_valid = synced && twatch_rtc_read_epoch(&rtc_epoch) && rtc_epoch >= synced;
    const char* peripherals[] = {
        rtc_valid ? "RTC: Synchronized" : "RTC: Sync needed",
        twatch_haptic_available() ? "Haptics: Available" : "Haptics: Unavailable",
        twatch_motion_detected_hardware() ? "BMA423: Present" : "BMA423: Not detected",
        gui_twatch_crown_seen() ? "Crown: Press detected"
            : twatch_crown_available() ? "Crown IRQ: Ready" : "Crown IRQ: Unavailable"
    };
    twatch_info_page("Peripherals", peripherals, 4, false);
}
#endif

// Only used for read-only pages whose sole action is returning to their caller.
static void wait_info_exit(gui_activity_t* act, int32_t exit_event)
{
    gui_twatch_home_enable(act);
    gui_set_current_activity(act);
#if defined(CONFIG_BOARD_TYPE_TTGO_TWATCHS3) && defined(CONFIG_DISPLAY_TOUCH_DIRECT)
    int32_t event;
    while (gui_activity_wait_event(act, GUI_BUTTON_EVENT, ESP_EVENT_ANY_ID, NULL, &event, NULL, 0)) {
        if (event == exit_event || gui_twatch_home_pending()) {
            break;
        }
    }
#else
    while (!gui_activity_wait_event(act, GUI_BUTTON_EVENT, exit_event, NULL, NULL, NULL, 0)) {
        // await button press
    }
#endif
}

static void handle_storage(void)
{
    size_t entries_used, entries_free;
    if (!storage_get_stats(&entries_used, &entries_free)) {
        await_error("Error accessing storage!");
        return;
    }

    gui_activity_t* const act = make_storage_stats_activity(entries_used, entries_free);
    wait_info_exit(act, BTN_SETTINGS_DEVICE_INFO_STORAGE_EXIT);
}

static void handle_info_detail_screen(const char* title, const char* detail)
{
    JADE_ASSERT(title);
    JADE_ASSERT(detail);

    const bool show_help_btn = false;
    gui_activity_t* const act = make_show_single_value_activity(title, detail, show_help_btn);
    wait_info_exit(act, BTN_BACK);
}

static void handle_display_fwversion(void) { handle_info_detail_screen("Firmware Version", running_app_info.version); }

static void handle_display_mac_address(void)
{
    char mac[18] = "NO BLE";
#ifdef CONFIG_BT_ENABLED
    char* hexout = NULL;
    JADE_WALLY_VERIFY(wally_hex_from_bytes((uint8_t*)macid, 6, &hexout));

    mac[0] = safe_toupper(hexout[0]);
    mac[1] = safe_toupper(hexout[1]);
    mac[2] = ':';
    mac[3] = safe_toupper(hexout[2]);
    mac[4] = safe_toupper(hexout[3]);
    mac[5] = ':';
    mac[6] = safe_toupper(hexout[4]);
    mac[7] = safe_toupper(hexout[5]);
    mac[8] = ':';
    mac[9] = safe_toupper(hexout[6]);
    mac[10] = safe_toupper(hexout[7]);
    mac[11] = ':';
    mac[12] = safe_toupper(hexout[8]);
    mac[13] = safe_toupper(hexout[9]);
    mac[14] = ':';
    mac[15] = safe_toupper(hexout[10]);
    mac[16] = safe_toupper(hexout[11]);
    mac[17] = '\0';

    JADE_WALLY_VERIFY(wally_free_string(hexout));
#endif

    handle_info_detail_screen("MAC Address", mac);
}

#ifdef CONFIG_HAS_BATTERY
static void handle_display_battery_volts(void)
{
#ifdef CONFIG_BOARD_TYPE_TTGO_TWATCHS3
    twatch_power_info_t info;
    twatch_get_power_info(&info);
    if (!info.status_valid) {
        const char* lines[] = { "PMU unavailable" };
        twatch_info_page("Power Info", lines, 1, false);
        return;
    }
    char battery[32] = "Battery: unavailable";
    char vbat[32] = "Battery: -- mV";
    char usb[32] = "USB: disconnected";
    char system[32] = "System: -- mV";
    if (!info.battery_present) {
        snprintf(battery, sizeof(battery), "No battery");
    } else if (info.percent <= 100) {
        snprintf(battery, sizeof(battery), "Battery: %u%%", (unsigned)info.percent);
    }
    if (info.battery_mv) {
        snprintf(vbat, sizeof(vbat), "%u mV%s", (unsigned)info.battery_mv, info.charging ? " charging" : "");
    }
    if (info.usb_present) {
        if (info.usb_mv) {
            snprintf(usb, sizeof(usb), "USB: %u mV", (unsigned)info.usb_mv);
        } else {
            snprintf(usb, sizeof(usb), "USB: connected");
        }
    }
    if (info.system_mv) {
        snprintf(system, sizeof(system), "System: %u mV", (unsigned)info.system_mv);
    }
    const char* lines[] = { battery, vbat, usb, system };
    if (twatch_info_page("Power Info", lines, 4, true)) {
        char temperature[32] = "PMU temp: unavailable";
        if (info.pmu_temp_valid) {
            const int temp = info.pmu_temp_deci_c;
            const unsigned magnitude = temp < 0 ? (unsigned)-temp : (unsigned)temp;
            snprintf(temperature, sizeof(temperature), "PMU: %s%u.%u C",
                temp < 0 ? "-" : "", magnitude / 10, magnitude % 10);
        }
        const char* details[] = { temperature, "PMU die temperature",
            info.usb_present ? "USB power: Present" : "USB power: Absent",
            "Low battery alert: 15%" };
        twatch_info_page("Power Diagnostics", details, 4, false);
    }
#else
    char power_status[32] = "NO BAT";
#ifdef CONFIG_HAS_AXP
    const int ret = snprintf(power_status, sizeof(power_status), "%umv", power_get_vbat());
    JADE_ASSERT(ret > 0 && ret < sizeof(power_status));
#elif defined(CONFIG_BOARD_TYPE_M5_STICKC_PLUS_2)
    const uint16_t vbat = power_get_vbat();
    if (vbat > 0) {
        const int ret = snprintf(power_status, sizeof(power_status), "%umv", vbat);
        JADE_ASSERT(ret > 0 && ret < sizeof(power_status));
    }
#elif defined(CONFIG_BOARD_TYPE_WS_TOUCH_LCD2)
    const uint16_t vbat = power_get_vbat() * 3; // applying voltage divider
    if (vbat > 0) {
        const int ret = snprintf(power_status, sizeof(power_status), "%umv", vbat);
        JADE_ASSERT(ret > 0 && ret < sizeof(power_status));
    }
#elif defined(CONFIG_BOARD_TYPE_WS_TOUCH_LCD35)
    const uint16_t vbat = power_get_vbat(); // pmu adc value already in mv
    if (vbat > 0) {
        const int ret = snprintf(power_status, sizeof(power_status), "%umv", vbat);
        JADE_ASSERT(ret > 0 && ret < sizeof(power_status));
    }
#elif defined(CONFIG_HAS_IP5306)
    const float approx_voltage = power_get_vbat() / 1000.0;
    const int ret = snprintf(power_status, sizeof(power_status), "Approx %.1fv", approx_voltage);
    JADE_ASSERT(ret > 0 && ret < sizeof(power_status));
#endif

    handle_info_detail_screen("Battery Volts", power_status);
#endif
}
#endif // CONFIG_HAS_BATTERY

static void update_network_menu_label(gui_view_node_t* network_type_item)
{
    JADE_ASSERT(network_type_item);
    const network_type_t type = keychain_get_network_type_restriction();
    const char* label = type == NETWORK_TYPE_TEST ? "Network: Testnet" : "Network: Mainnet";
    gui_update_text(network_type_item, label);
}

static void update_network_carousel_item(gui_view_node_t* network_type_item, const network_type_t type)
{
    JADE_ASSERT(network_type_item);
    const char* label = type == NETWORK_TYPE_TEST ? "Testnet" : "Mainnet";
    gui_update_text(network_type_item, label);
}

static void handle_network_type(gui_view_node_t* network_type_item)
{
    JADE_ASSERT(network_type_item);

    // Only expected for QR Mode atm
    JADE_ASSERT(keychain_get() && keychain_get_userdata() == SOURCE_INTERNAL);

    network_type_t type = keychain_get_network_type_restriction();

    gui_view_node_t* network_textbox = NULL;
    gui_activity_t* const act_network = make_settings_carousel_activity("Network Type", NULL, &network_textbox);
    update_network_carousel_item(network_textbox, type);

    // Show, and await button click
    gui_twatch_home_enable(act_network);
    gui_set_current_activity(act_network);

    int32_t ev_id;
    while (true) {
        if (gui_activity_wait_event(act_network, GUI_EVENT, ESP_EVENT_ANY_ID, NULL, &ev_id, NULL, 0)) {
            if (gui_twatch_home_pending() || ev_id == GUI_TWATCH_BACK_EVENT) {
                return;
            }
            if (ev_id == GUI_WHEEL_LEFT_EVENT || ev_id == GUI_WHEEL_RIGHT_EVENT) {
                type = type == NETWORK_TYPE_TEST ? NETWORK_TYPE_MAIN
                                                 : NETWORK_TYPE_TEST; // Just toggle label at this point
                update_network_carousel_item(network_textbox, type);
            } else if (ev_id == gui_get_click_event()) {
                // Done - apply network change
                break;
            }
        }
    }

    keychain_clear_network_type_restriction();
    keychain_set_network_type_restriction(type);
    update_network_menu_label(network_type_item);
}

// Create the appropriate 'Settings' menu
static gui_activity_t* create_settings_menu(const bool startup_menu)
{
    gui_activity_t* act = NULL;
    if (startup_menu) {
        // Startup (click on splash screen) menu
        act = make_startup_options_activity();
    } else if (keychain_get()) {
        // Unlocked Jade - main settings
        act = make_unlocked_settings_activity();
    } else if (keychain_has_pin()) {
        // Locked Jade - before pin entry when saved wallet exists
        act = make_locked_settings_activity();
    } else {
        // Uninitialised Jade - no wallet set
        act = make_uninitialised_settings_activity();
    }
    return act;
}

#ifdef CONFIG_BOARD_TYPE_TTGO_TWATCHS3
static void twatch_format_utc(uint64_t epoch, char* out, size_t size)
{
    const time_t t = (time_t)epoch;
    struct tm utc;
    if (twatch_time_valid(epoch) && t >= 0 && (uint64_t)t == epoch && gmtime_r(&t, &utc)) {
        (void)strftime(out, size, "%Y-%m-%d %H:%M", &utc);
    } else {
        snprintf(out, size, "Not synchronized");
    }
}

static void handle_twatch_manual_time(void)
{
    // Do not change clock state while decrypted wallet keys are loaded.
    if (keychain_get()) {
        await_message_2("Lock wallet first", "Then set UTC time");
        return;
    }
    unsigned values[] = {2020, 1, 1, 0, 0};
    const char* names[] = { "Year", "Month", "Day", "Hour", "Minute" };
    time_t now = time(NULL);
    if (now < 0 || !twatch_time_valid((uint64_t)now)) {
        now = (time_t)storage_get_twatch_rtc_sync();
    }
    struct tm utc;
    if (now >= 0 && twatch_time_valid((uint64_t)now) && gmtime_r(&now, &utc)) {
        values[0] = utc.tm_year + 1900; values[1] = utc.tm_mon + 1;
        values[2] = utc.tm_mday; values[3] = utc.tm_hour; values[4] = utc.tm_min;
    }
    unsigned field = 0;
    gui_view_node_t *date = NULL, *adjust = NULL;
    gui_make_text(&date, "", TFT_WHITE);
    gui_make_text(&adjust, "", TFT_WHITE);
    gui_set_align(date, GUI_ALIGN_CENTER, GUI_ALIGN_MIDDLE);
    gui_set_align(adjust, GUI_ALIGN_CENTER, GUI_ALIGN_MIDDLE);
    btn_data_t hdr[] = {
        { .txt = "=", .font = JADE_SYMBOLS_16x16_FONT, .ev_id = BTN_BACK },
        { .txt = "OK", .font = GUI_DEFAULT_FONT, .ev_id = BTN_YES }
    };
    btn_data_t rows[] = {
        { .content = date, .ev_id = BTN_TWATCH_TIME_FIELD },
        { .content = adjust, .ev_id = BTN_TWATCH_TIME_FIELD },
        { .txt = "- Decrease", .font = GUI_DEFAULT_FONT, .ev_id = BTN_TWATCH_TIME_MINUS },
        { .txt = "+ Increase", .font = GUI_DEFAULT_FONT, .ev_id = BTN_TWATCH_TIME_PLUS }
    };
    gui_activity_t* const act = make_menu_activity("Set UTC Time", hdr, 2, rows, 4);
    gui_twatch_scroll_labels(date);
    gui_twatch_scroll_labels(adjust);
    gui_twatch_home_enable(act);
    while (true) {
        char datebuf[32], fieldbuf[32];
        snprintf(datebuf, sizeof(datebuf), "%04u-%02u-%02u %02u:%02u",
            values[0], values[1], values[2], values[3], values[4]);
        snprintf(fieldbuf, sizeof(fieldbuf), "%s: %u (tap)", names[field], values[field]);
        gui_update_text(date, datebuf);
        gui_update_text(adjust, fieldbuf);
        gui_set_current_activity(act);
        int32_t event = BTN_EVENT_TIMEOUT;
        if (!gui_activity_wait_event(act, GUI_BUTTON_EVENT, ESP_EVENT_ANY_ID, NULL, &event, NULL, 0)
            || event == BTN_BACK || gui_twatch_home_pending()) {
            return;
        }
        if (event == BTN_TWATCH_TIME_FIELD) {
            field = (field + 1) % 5;
        } else if (event == BTN_TWATCH_TIME_MINUS || event == BTN_TWATCH_TIME_PLUS) {
            const unsigned min[] = {2020, 1, 1, 0, 0};
            const unsigned max[] = {2099, 12, twatch_time_days(values[0], values[1]), 23, 59};
            if (event == BTN_TWATCH_TIME_PLUS) {
                values[field] = values[field] == max[field] ? min[field] : values[field] + 1;
            } else {
                values[field] = values[field] == min[field] ? max[field] : values[field] - 1;
            }
            const unsigned last_day = twatch_time_days(values[0], values[1]);
            if (values[2] > last_day) { values[2] = last_day; }
        } else if (event == BTN_YES) {
            uint64_t epoch;
            if (!twatch_time_calendar(values[0], values[1], values[2], values[3], values[4], &epoch)) {
                await_error("Invalid UTC date");
                return;
            }
            const char* lines[] = { datebuf, "UTC, seconds: 00", "Hold to set time" };
            // No remote input or synthetic carousel click can satisfy this hold.
            if (await_yesno_activity_critical("Confirm UTC", lines, 3, false, NULL)) {
                if (keychain_get() || !twatch_time_apply(epoch, true)) {
                    await_error("RTC update failed");
                } else {
                    await_message_2("Time synchronized", "UTC calendar verified");
                }
            }
            return;
        }
    }
}

static void handle_twatch_smart_time(void)
{
    uint32_t rtc = 0;
    const uint32_t marker = storage_get_twatch_rtc_sync();
    const bool valid = twatch_rtc_read_epoch(&rtc) && twatch_time_valid(marker) && rtc >= marker;
    const time_t now = time(NULL);
    char current[32], anchor[32];
    twatch_format_utc(now < 0 ? 0 : (uint64_t)now, current, sizeof(current));
    twatch_format_utc(marker, anchor, sizeof(anchor));
    gui_view_node_t *clock = NULL, *last = NULL;
    gui_make_text(&clock, current, TFT_WHITE);
    gui_make_text(&last, anchor, TFT_WHITE);
    gui_set_align(clock, GUI_ALIGN_CENTER, GUI_ALIGN_MIDDLE);
    gui_set_align(last, GUI_ALIGN_CENTER, GUI_ALIGN_MIDDLE);
    btn_data_t hdr[] = {
        { .txt = "=", .font = JADE_SYMBOLS_16x16_FONT, .ev_id = BTN_BACK },
        { .txt = NULL, .font = GUI_DEFAULT_FONT, .ev_id = GUI_BUTTON_EVENT_NONE }
    };
    btn_data_t rows[] = {
        { .txt = valid ? "RTC: Calendar OK" : "RTC: Sync needed", .font = GUI_DEFAULT_FONT, .ev_id = GUI_BUTTON_EVENT_NONE },
        { .content = clock, .ev_id = GUI_BUTTON_EVENT_NONE },
        { .txt = "Last RTC set (UTC)", .font = GUI_DEFAULT_FONT, .ev_id = GUI_BUTTON_EVENT_NONE },
        { .content = last, .ev_id = GUI_BUTTON_EVENT_NONE },
        { .txt = "Set UTC manually", .font = GUI_DEFAULT_FONT, .ev_id = BTN_TWATCH_TIME_MANUAL }
    };
    gui_activity_t* const act = make_menu_activity("Time & RTC", hdr, 2, rows, 5);
    gui_twatch_scroll_labels(clock);
    gui_twatch_scroll_labels(last);
    gui_twatch_home_enable(act);
    gui_set_current_activity(act);
    while (!gui_twatch_home_pending()) {
        int32_t event = BTN_EVENT_TIMEOUT;
        if (!gui_activity_wait_event(act, GUI_BUTTON_EVENT, ESP_EVENT_ANY_ID, NULL, &event, NULL, 0)
            || event == BTN_BACK) {
            return;
        }
        if (event == BTN_TWATCH_TIME_MANUAL) {
            handle_twatch_manual_time();
            return;
        }
    }
}

static void handle_twatch_watch_prefs(void)
{
    const uint8_t initial = storage_get_twatch_prefs();
    uint8_t prefs = initial;
    gui_view_node_t *haptic = NULL, *zone = NULL, *boot = NULL, *display_policy = NULL;
    gui_make_text(&haptic, "", TFT_WHITE);
    gui_make_text(&zone, "", TFT_WHITE);
    gui_make_text(&boot, "", TFT_WHITE);
    gui_make_text(&display_policy, "", TFT_WHITE);
    gui_set_align(haptic, GUI_ALIGN_CENTER, GUI_ALIGN_MIDDLE);
    gui_set_align(zone, GUI_ALIGN_CENTER, GUI_ALIGN_MIDDLE);
    gui_set_align(boot, GUI_ALIGN_CENTER, GUI_ALIGN_MIDDLE);
    gui_set_align(display_policy, GUI_ALIGN_CENTER, GUI_ALIGN_MIDDLE);
    btn_data_t hdr[] = {
        { .txt = "=", .font = JADE_SYMBOLS_16x16_FONT, .ev_id = BTN_BACK },
        { .txt = "Save", .font = GUI_DEFAULT_FONT, .ev_id = BTN_YES }
    };
    btn_data_t rows[] = {
        { .content = haptic, .ev_id = BTN_TWATCH_HAPTIC_LEVEL },
        { .content = zone, .ev_id = BTN_TWATCH_TIME_ZONE },
        { .content = boot, .ev_id = BTN_TWATCH_BOOT_VIEW },
        { .content = display_policy, .ev_id = BTN_TWATCH_DISPLAY_POLICY },
        { .txt = "Time & RTC", .font = GUI_DEFAULT_FONT, .ev_id = BTN_TWATCH_SMART_TIME }
    };
    gui_activity_t* const act = make_menu_activity("Watch Settings", hdr, 2, rows, 5);
    gui_twatch_scroll_labels(haptic);
    gui_twatch_scroll_labels(zone);
    gui_twatch_scroll_labels(boot);
    gui_twatch_scroll_labels(display_policy);
    gui_twatch_home_enable(act);
    while (true) {
        const uint8_t level = prefs & TWATCH_PREF_HAPTIC_MASK;
        gui_update_text(haptic, level == TWATCH_PREF_HAPTIC_OFF ? "Vibration: Off"
            : level == TWATCH_PREF_HAPTIC_SOFT ? "Vibration: Soft" : "Vibration: Normal");
        gui_update_text(zone, (prefs & TWATCH_PREF_BRUSSELS) ? "Time: Brussels" : "Time: UTC");
        gui_update_text(boot, (prefs & TWATCH_PREF_AUTO_WATCH) ? "On boot: Watch" : "On boot: Menu");
        const uint8_t screen_policy = prefs & TWATCH_PREF_DISPLAY_MASK;
        gui_update_text(display_policy, screen_policy == TWATCH_PREF_DISPLAY_OFF ? "Screen: Tap to wake"
            : screen_policy == TWATCH_PREF_DISPLAY_NORMAL ? "Screen: Normal" : "Screen: Eco dim");
        gui_set_current_activity(act);
        int32_t event = BTN_EVENT_TIMEOUT;
        if (!gui_activity_wait_event(act, GUI_BUTTON_EVENT, ESP_EVENT_ANY_ID, NULL, &event, NULL, 0)
            || event == BTN_BACK || gui_twatch_home_pending()) {
            twatch_haptic_set_level(initial & TWATCH_PREF_HAPTIC_MASK);
            return;
        }
        if (event == BTN_TWATCH_HAPTIC_LEVEL) {
            prefs = (prefs & ~TWATCH_PREF_HAPTIC_MASK) | ((level + 1) % 3);
            twatch_haptic_set_level(prefs & TWATCH_PREF_HAPTIC_MASK);
            twatch_haptic_click(); // finite optional preview
        } else if (event == BTN_TWATCH_TIME_ZONE) {
            prefs ^= TWATCH_PREF_BRUSSELS;
        } else if (event == BTN_TWATCH_BOOT_VIEW) {
            prefs ^= TWATCH_PREF_AUTO_WATCH;
        } else if (event == BTN_TWATCH_SMART_TIME) {
            // Return to parent settings after the nested activity: no stale
            // pointers if a critical confirmation frees managed activities.
            twatch_haptic_set_level(initial & TWATCH_PREF_HAPTIC_MASK);
            handle_twatch_smart_time();
            return;
        } else if (event == BTN_TWATCH_DISPLAY_POLICY) {
            const uint8_t next_policy = screen_policy == TWATCH_PREF_DISPLAY_DIM ? TWATCH_PREF_DISPLAY_OFF
                : screen_policy == TWATCH_PREF_DISPLAY_OFF ? TWATCH_PREF_DISPLAY_NORMAL : TWATCH_PREF_DISPLAY_DIM;
            prefs = (prefs & ~TWATCH_PREF_DISPLAY_MASK) | next_policy;
        } else if (event == BTN_YES) {
            if (prefs != initial && !storage_set_twatch_prefs(prefs)) {
                twatch_haptic_set_level(initial & TWATCH_PREF_HAPTIC_MASK);
                twatch_haptic_warning();
                await_error("Settings not saved");
            } else {
                twatch_haptic_set_level(prefs & TWATCH_PREF_HAPTIC_MASK);
            }
            return;
        }
    }
}

static void handle_twatch_power_off(void)
{
    if (!twatch_power_off_available()) {
        await_message_3("Battery power only", "Disconnect USB", "or use Lock / Restart");
        return;
    }
    const char* lines[] = { "Lock and power off?", "Hold to confirm",
        keychain_has_temporary() ? "Temporary keys cleared" : "Press crown to restart" };
    if (!await_yesno_activity_critical("Power Off", lines, 3, false, NULL)) {
        return;
    }
    if (!twatch_power_off_available()) {
        await_message("Disconnect USB first");
        return;
    }
    // Never call a PMU shutdown with decrypted keys still in memory.
    keychain_clear();
    (void)power_backlight_off();
    (void)power_shutdown();
    // A real PMU power-off never reaches here. If the board stays powered,
    // a secure restart is the fail-safe, even if USB was inserted concurrently.
    vTaskDelay(pdMS_TO_TICKS(700));
    esp_restart();
}

// Brussels uses the current EU last-Sunday rule; UTC remains selectable.
// The stored/system epoch is always UTC and is never changed for display.
static bool twatch_brussels_dst(const struct tm* utc)
{
    const bool after_transition = utc->tm_mday - utc->tm_wday >= 25
        && (utc->tm_wday != 0 || utc->tm_hour >= 1);
    if (utc->tm_mon == 2) {
        return after_transition;
    }
    if (utc->tm_mon == 9) {
        return !after_transition;
    }
    return utc->tm_mon > 2 && utc->tm_mon < 9;
}

static void twatch_face_update_text(gui_view_node_t* node, char* cache, size_t cache_len, const char* value)
{
    if (strcmp(cache, value)) {
        snprintf(cache, cache_len, "%s", value);
        gui_update_text(node, cache);
    }
}

static bool twatch_watch_can_enter(void)
{
    return twatch_crown_available()
        && (watch_crown_confirmed || gui_twatch_crown_seen() || (storage_get_twatch_prefs() & TWATCH_PREF_CROWN_TESTED));
}

static void twatch_watch_note_crown(void)
{
    watch_crown_confirmed = true;
    const uint8_t prefs = storage_get_twatch_prefs();
    if (!(prefs & TWATCH_PREF_CROWN_TESTED)) {
        (void)storage_set_twatch_prefs(prefs | TWATCH_PREF_CROWN_TESTED);
    }
}

static void twatch_face_reset(void)
{
    watch_face_prefs = storage_get_twatch_prefs();
    watch_power_sampled = watch_refreshed = false;
    watch_last_time[0] = watch_last_date[0] = watch_last_power[0] = watch_last_battery[0] = '\0';
}

static void twatch_face_refresh(void)
{
    const TickType_t tick = xTaskGetTickCount();
    if (watch_refreshed && tick - watch_refresh_tick < pdMS_TO_TICKS(1000)) {
        return;
    }
    watch_refreshed = true;
    watch_refresh_tick = tick;
    const bool dark = idletimer_twatch_watch_tick();
    const time_t now = time(NULL);
    char time_text[16] = "--:--", date[32] = "-- --- ----";
    struct tm utc;
    if (now >= (time_t)1577836800 && (uint64_t)now <= UINT64_C(4102444799) && gmtime_r(&now, &utc)) {
        const bool brussels = (watch_face_prefs & TWATCH_PREF_BRUSSELS) != 0;
        const bool dst = brussels && twatch_brussels_dst(&utc);
        const time_t local = now + (brussels ? (dst ? 7200 : 3600) : 0);
        struct tm shown;
        if (gmtime_r(&local, &shown)) {
            (void)strftime(time_text, sizeof(time_text), "%H:%M", &shown);
            (void)strftime(date, sizeof(date), "%a, %d %b %Y", &shown);
        }
    }
    twatch_face_update_text(watch_face.time_text, watch_last_time, sizeof(watch_last_time), time_text);
    twatch_face_update_text(watch_face.date_text, watch_last_date, sizeof(watch_last_date), date);

    if (dark) {
        // Keep the RTC/time text current while black, but do not poll PMU
        // telemetry until a real wake. Refresh percentage promptly on wake.
        watch_power_sampled = false;
        return;
    }
    const TickType_t battery_period = pdMS_TO_TICKS(
        (watch_face_prefs & TWATCH_PREF_DISPLAY_MASK) == TWATCH_PREF_DISPLAY_NORMAL ? 10000 : 30000);
    if (!watch_power_sampled || tick - watch_power_tick >= battery_period) {
        watch_power_sampled = true;
        watch_power_tick = tick;
        twatch_power_info_t info;
        twatch_get_power_info(&info);
        char power[8] = "--%";
        char icon[2] = { '0', '\0' };
        if (info.status_valid && info.battery_present && info.percent <= 100) {
            snprintf(power, sizeof(power), "%u%%", (unsigned)info.percent);
            // Existing Jade horizontal battery glyphs: 0..5 and +12 charging.
            icon[0] = '0' + (info.percent + 19) / 20 + (info.charging ? 12 : 0);
        }
        twatch_face_update_text(watch_face.power_text, watch_last_power, sizeof(watch_last_power), power);
        twatch_face_update_text(watch_face.battery_icon, watch_last_battery, sizeof(watch_last_battery), icon);
    }
}
#endif

static void handle_settings(const bool startup_menu)
{
    // Create the appropriate 'Settings' menu
    gui_activity_t* act = create_settings_menu(startup_menu);

    // hw initialised but not unlocked/no wallet loaded
    const bool hw_locked_initialised = !keychain_get() && keychain_has_pin();

    // hw uninitialised and not unlocked/no wallet loaded (ie. no temporary signer)
    const bool hw_locked_uninitialised = !keychain_get() && !keychain_has_pin();

    // hw initialised and that wallet has been unlocked with PIN (ie not a temporary signer)
    const bool hw_pin_unlocked = keychain_get() && keychain_has_pin() && !keychain_has_temporary();

    // hw initialised with internal message source (ie. QR-mode)
    const bool hw_qr_mode = keychain_get() && keychain_get_userdata() == SOURCE_INTERNAL;
    gui_view_node_t* network_type_item = NULL;

    // NOTE: menu navigation frees prior screens, as the navigation is
    // potentially unbound with all the back and forward buttons.
    bool done = false;
    while (!done && !gui_twatch_home_pending()) {
        gui_twatch_home_enable(act);
        gui_set_current_activity_ex(act, true);

        int32_t ev_id = BTN_EVENT_TIMEOUT;
        gui_activity_wait_event(act, GUI_BUTTON_EVENT, ESP_EVENT_ANY_ID, NULL, &ev_id, NULL, 0);
        if (gui_twatch_home_pending()) {
            break;
        }

        switch (ev_id) {

        case BTN_SETTINGS_EXIT:
            done = true;
            break;

        case BTN_SETTINGS_DEVICE_EXIT:
        case BTN_SETTINGS_WALLET_EXIT:
        case BTN_SETTINGS_AUTHENTICATION_EXIT:
        case BTN_SETTINGS_PINSERVER_EXIT:
#if defined(CONFIG_IDF_TARGET_ESP32S3) && defined(CONFIG_HAS_BATTERY)
        case BTN_SETTINGS_USBSTORAGE_EXIT:
#endif
            // Change to base 'Settings' menu
            act = create_settings_menu(startup_menu);
            break;
        case BTN_SETTINGS_WALLET:
            // Change to 'Wallet' menu
            act = make_wallet_settings_activity();
            break;

        case BTN_SETTINGS_DEVICE:
        case BTN_SETTINGS_INFO_EXIT:
#ifdef CONFIG_BOARD_TYPE_TTGO_TWATCHS3
        case BTN_SETTINGS_PREFS_EXIT:
            act = hw_locked_uninitialised ? make_twatch_uninitialised_device_settings_activity()
                                          : make_device_settings_activity();
            break;
#else
            // Change to 'Device' menu
            act = make_device_settings_activity();
            break;

        case BTN_SETTINGS_PREFS_EXIT:
            // Change to 'Device' menu (or 'uninitialised options' menu)
            act = hw_locked_uninitialised ? make_uninitialised_settings_activity() : make_device_settings_activity();
            break;
#endif

        case BTN_SETTINGS_INFO:
        case BTN_SETTINGS_DEVICE_INFO_EXIT:
            // Change to 'Info' menu
            act = make_info_activity(running_app_info.version);
            break;

#ifdef CONFIG_BOARD_TYPE_TTGO_TWATCHS3
        case BTN_TWATCH_BOOT_BRIGHTNESS:
            handle_screen_brightness();
            act = create_settings_menu(startup_menu);
            break;
        case BTN_TWATCH_BOOT_SECURITY:
            twatch_show_security_center();
            act = create_settings_menu(startup_menu);
            break;
        case BTN_TWATCH_PREFS_SECURITY:
            twatch_show_security_center();
            act = make_prefs_settings_activity(hw_locked_initialised, hw_qr_mode ? &network_type_item : NULL);
            if (hw_qr_mode && network_type_item) {
                update_network_menu_label(network_type_item);
            }
            break;
        case BTN_TWATCH_INFO_SECURITY:
            twatch_show_security_center();
            act = make_info_activity(running_app_info.version);
            break;
        case BTN_TWATCH_DIAGNOSTICS:
            twatch_show_diagnostics();
            act = make_info_activity(running_app_info.version);
            break;
        case BTN_TWATCH_WATCH_PREFS:
            handle_twatch_watch_prefs();
            break;
        case BTN_TWATCH_POWER_OFF:
            handle_twatch_power_off();
            break;
#endif

        case BTN_SETTINGS_DEVICE_INFO:
            // Change to 'Device' menu
            act = make_device_info_activity();
            break;

        case BTN_SETTINGS_PREFS:
        case BTN_SETTINGS_DISPLAY_EXIT:
            // Change to 'Preferences' menu (Settings)
            // Only pass the qr_mode_network_item if we're in QR mode
            act = make_prefs_settings_activity(hw_locked_initialised, hw_qr_mode ? &network_type_item : NULL);
            if (network_type_item) {
                update_network_menu_label(network_type_item);
            }
            break;

        case BTN_SETTINGS_DISPLAY:
            // Change to 'Device' menu
            act = make_display_settings_activity();
            break;

        case BTN_SETTINGS_AUTHENTICATION:
        case BTN_SETTINGS_OTP_EXIT:
            // Change to 'Authentication' menu
            act = make_authentication_activity(hw_pin_unlocked);
            break;

        case BTN_SETTINGS_OTP:
        case BTN_SETTINGS_OTP_NEW_EXIT:
            // Change to 'OTP' menu
            act = make_otp_activity();
            break;

        case BTN_SETTINGS_OTP_NEW:
            // Change to 'New OTP' menu
            act = make_new_otp_activity();
            break;

        case BTN_SETTINGS_PINSERVER:
            // Change to 'PinServer' menu
            act = make_pinserver_activity();
            break;

        // Screen handling
        case BTN_SETTINGS_INFO_FWVERSION:
            handle_display_fwversion();
            break;

        case BTN_SETTINGS_DEVICE_INFO_MAC:
            handle_display_mac_address();
            break;

#ifdef CONFIG_HAS_BATTERY
        case BTN_SETTINGS_DEVICE_INFO_BATTERY:
            handle_display_battery_volts();
#ifdef CONFIG_BOARD_TYPE_TTGO_TWATCHS3
            // The read-only power page frees the old menu.
            act = make_device_info_activity();
#endif
            break;
#endif

        case BTN_SETTINGS_DEVICE_INFO_STORAGE:
            handle_storage();
            break;

        case BTN_SETTINGS_IDLE_TIMEOUT:
            handle_idle_timeout();
            break;

        case BTN_SETTINGS_NETWORK_TYPE:
            handle_network_type(network_type_item);
            break;

        case BTN_SETTINGS_BLE:
            handle_ble();
            break;

        case BTN_SETTINGS_CHANGE_PIN:
            handle_change_pin();
            break;

#ifdef CONFIG_HAS_CAMERA
        case BTN_SETTINGS_CHANGE_PIN_QR:
            done = handle_change_pin_qr();
            break;
#endif

// NOTE: Only boards listed here have brightness controls
#if defined(CONFIG_BOARD_TYPE_JADE_V1_1) || defined(CONFIG_BOARD_TYPE_JADE_V2_ANY)                                     \
    || defined(CONFIG_BOARD_TYPE_WS_TOUCH_LCD2) || defined(CONFIG_BOARD_TYPE_WS_TOUCH_LCD35)                           \
    || defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAY) || defined(CONFIG_BOARD_TYPE_M5_STICKC_PLUS_2)                         \
    || defined(CONFIG_BOARD_TYPE_TTGO_TWATCHS3)
        case BTN_SETTINGS_DISPLAY_BRIGHTNESS:
            handle_screen_brightness();
#ifdef CONFIG_BOARD_TYPE_TTGO_TWATCHS3
            act = make_display_settings_activity();
#endif
            break;
#endif

        case BTN_SETTINGS_DISPLAY_ORIENTATION:
            handle_flip_orientation();
            break;

#if defined(CONFIG_HAS_CAMERA) && !defined(CONFIG_BOARD_TYPE_JADE_ANY)
        case BTN_SETTINGS_DISPLAY_CAMERA_ROTATE:
            handle_camera_rotate();
            // remake parent screen to update the menu item label
            act = make_display_settings_activity();
            break;
#endif

        case BTN_SETTINGS_DISPLAY_THEME:
            handle_display_theme();
            // remake parent screen to update colours
            act = make_display_settings_activity();
            break;

        case BTN_SETTINGS_BIP39_PASSPHRASE:
            // persist settings in storage
            handle_passphrase_prefs();
            break;

        case BTN_SETTINGS_REGISTERED_WALLETS:
            // Potentially shows so many screens, menu screen will have been freed
            handle_registered_wallets();
            act = make_wallet_settings_activity();
            break;

        case BTN_SETTINGS_WALLET_ERASE_PIN:
            handle_wallet_erase_pin();
            break;

        case BTN_SETTINGS_RESET:
            offer_jade_reset();
            break;

        case BTN_SETTINGS_XPUB_EXPORT:
            display_xpub_qr();
            break;

        case BTN_SETTINGS_BIP85:
            handle_bip85_mnemonic();
            break;

        case BTN_SETTINGS_QR_PINSERVER:
            // If the user starts the process of interacting with the pinserver via QR codes we must break out
            // here and not go back to the menu, as a) the 'auth_user' and pinserver messages need to be handled
            // asap, and b) the process may have invalidated the menu screens/activities we are using here.
            // ofc if the user declines starting the process, staying in the loop is fine/correct.
            done = offer_pinserver_qr_unlock();
            break;

        case BTN_SETTINGS_TEMPORARY_WALLET_LOGIN:
            // If the user starts the process of creating a temporary wallet, we must break out here and not
            // go back to the menu, as a) the 'auth_user' message probably needs to be handled asap, and b) the
            // setup process may have invalidated the menu screens/activities we are using in this loop.
            // ofc if the user declines starting the process, staying in the loop is fine/correct.
            done = offer_temporary_wallet_login();
            break;

#if defined(CONFIG_IDF_TARGET_ESP32S3) && defined(CONFIG_HAS_BATTERY)
        case BTN_SETTINGS_USBSTORAGE:
            act = make_usbstorage_settings_activity(keychain_get()); // create menu
            break;

        case BTN_SETTINGS_USBSTORAGE_FW:
            // If the ota is initiated, we need to return to the main dispatcher loop
            // to handle the OTA messages - ie. set 'done' flag to exit this loop.
            if (ota_allowed(SOURCE_INTERNAL)) {
                // Set flag that allows usb to be disconnected temporarily
                // (reset after the next message is processed).
                tolerate_usb_disconnection = true;
                done = usbstorage_firmware_ota(NULL);
            } else {
                await_error_2("Unlock with PIN before", "initiating firmware update");
            }
            break;

        case BTN_SETTINGS_USBSTORAGE_SIGN:
            JADE_ASSERT(keychain_get());
            usbstorage_sign_psbt(NULL);
            act = make_usbstorage_settings_activity(keychain_get()); // re-create menu
            break;

        case BTN_SETTINGS_USBSTORAGE_EXPORT_XPUB:
            JADE_ASSERT(keychain_get());
            usbstorage_export_xpub(NULL);
            act = make_usbstorage_settings_activity(keychain_get()); // re-create menu
            break;
#endif
        case BTN_SETTINGS_OTP_VIEW:
            handle_view_otps();
            break;

#ifdef CONFIG_HAS_CAMERA
        case BTN_SETTINGS_OTP_NEW_QR:
            register_otp_qr();
            break;
#endif

        case BTN_SETTINGS_OTP_NEW_KB:
            register_otp_kb_entry();
            break;

        case BTN_SETTINGS_PINSERVER_SHOW:
            show_pinserver_details();
            break;

#ifdef CONFIG_HAS_CAMERA
        case BTN_SETTINGS_PINSERVER_SCAN_QR:
            handle_pinserver_scan();
            break;
#endif

        case BTN_SETTINGS_PINSERVER_RESET:
            handle_pinserver_reset();
            break;

#ifdef CONFIG_BOARD_TYPE_JADE_ANY
        case BTN_SETTINGS_LEGAL:
            handle_legal();
            break;
#endif

        // Help screens
        case BTN_SETTINGS_PINSERVER_HELP:
            await_qr_help_activity("blkstrm.com/oracle");
            break;

        case BTN_SETTINGS_OTP_HELP:
            await_qr_help_activity("blkstrm.com/otp");
            break;

        default:
            // Unexpected event, just ignore
            break;
        }
    }
    // Nested HOME-enabled screens unwind here, not to their immediate parent.
    (void)gui_twatch_take_home();
}

void offer_startup_options(void)
{
    const bool is_startup_menu = true;
    handle_settings(is_startup_menu);
}

// Session logout or sleep/power-off
static void handle_session(void)
{
    gui_activity_t* const act = make_session_activity();
    int32_t ev_id;
    gui_twatch_home_enable(act);

    while (true) {
        gui_set_current_activity(act);
        if (gui_activity_wait_event(act, GUI_BUTTON_EVENT, ESP_EVENT_ANY_ID, NULL, &ev_id, NULL, 0)) {
            if (gui_twatch_take_home()) {
                return;
            }
            switch (ev_id) {
            case BTN_SESSION_LOGOUT:
                // Logout of current wallet, delete keychain
                keychain_clear();
                return;

            case BTN_SESSION_SLEEP:
#ifdef CONFIG_BOARD_TYPE_TTGO_TWATCHS3
                // Until physical wake is verified, use an explicit secure restart.
                keychain_clear();
                esp_restart();
#else
                // Shutdown Jade
                power_shutdown();
#endif
                return;

#ifdef CONFIG_BOARD_TYPE_TTGO_TWATCHS3
            case BTN_TWATCH_POWER_OFF:
                handle_twatch_power_off();
                break;
#endif
            case BTN_SESSION_EXIT:
                return;

            default:
                break;
            }
        }
    }
}

// Scan seedqr and log in for qr (only) mode
static bool qr_mode_scan_seedqr(void)
{
    const bool temporary_restore = true;
    const bool force_qr_scan = true;
    bool offer_qr_temporary = false; // unused - already flagged as temporary wallet
    initialise_with_mnemonic(temporary_restore, force_qr_scan, &offer_qr_temporary);
    if (!keychain_get()) {
        return false;
    }

    JADE_ASSERT(keychain_has_temporary());
    return auth_qr_mode();
}

static void handle_qr_mode(void)
{
    gui_activity_t* const act = make_connect_qrmode_activity(device_name);
    int32_t ev_id;

    bool done = false;
    while (!done) {
        gui_set_current_activity(act);
        if (gui_activity_wait_event(act, GUI_BUTTON_EVENT, ESP_EVENT_ANY_ID, NULL, &ev_id, NULL, 0)) {
            switch (ev_id) {
            case BTN_CONNECT_QR_PIN:
                done = offer_pinserver_qr_unlock();
                break;

            case BTN_CONNECT_QR_SCAN:
                done = qr_mode_scan_seedqr();
                break;

            case BTN_CONNECT_QR_HELP:
                await_qr_help_activity("blkstrm.com/qrmode");
                break;

            case BTN_CONNECT_QR_BACK:
                done = true;
                break;
            }
        }
    }
}

// Process buttons on the dashboard screen
static void handle_btn(const int32_t btn)
{
    switch (btn) {
    case BTN_INITIALIZE:
        initialise_wallet(false);
        break;

    case BTN_SCAN_SEEDQR:
        qr_mode_scan_seedqr();
        break;

    case BTN_CONNECT_TO_BACK:
        select_initial_connection(false);
        break;

    case BTN_QR_MODE:
        handle_qr_mode();
        break;

    case BTN_SESSION:
        handle_session();
        break;

    case BTN_SETTINGS:
        handle_settings(false);
        break;

    case BTN_SCAN_QR:
        handle_scan_qr();
        break;

    // The 'connect' screen
#ifdef CONFIG_BOARD_TYPE_TTGO_TWATCHS3
#ifdef TWATCH_FLUID_ENABLED
    case BTN_TWATCH_INFO_SECURITY:
        twatch_show_security_center();
        break;
#endif
    case BTN_TWATCH_WATCH:
        if (!keychain_get() && !show_connect_screen) {
            if (twatch_watch_can_enter()) {
                show_watch_screen = true;
            } else {
                await_message_2(twatch_crown_available() ? "Test crown first" : "Crown unavailable",
                    "Press crown in Options");
            }
        }
        break;
    case BTN_TWATCH_LOCK_WATCH:
        if (keychain_get() && !show_connect_screen) {
            if (!twatch_watch_can_enter()) {
                await_message_2("Test crown first", "Press crown in Options");
                break;
            }
            const char* lines[] = { "Lock and show watch?", "Hold to confirm",
                keychain_has_temporary() ? "Temporary keys cleared" : "Wallet will be locked" };
            if (await_yesno_activity_critical("Lock & Watch", lines, 3, false, NULL)) {
                keychain_clear();
                show_watch_screen = true;
            }
        }
        break;
#endif
    case BTN_CONNECT:
        show_connect_screen = true;
        break;

    case BTN_CONNECT_BACK:
        show_connect_screen = false;
        break;

    case BTN_CONNECT_HELP:
        await_qr_help_activity("blkstrm.com/jadewallets");
        break;

    default:
        break;
    }
}

// Display the passed dashboard screen
static void display_screen(jade_process_t* process, gui_activity_t* act)
{
    JADE_ASSERT(process);
    JADE_ASSERT(act);

    // Print the main stack usage (high water mark), and the DRAM usage
    JADE_LOGI("Main task stack HWM: %u free", uxTaskGetStackHighWaterMark(NULL));
    JADE_LOGI("DRAM block / free: %u / %u", heap_caps_get_largest_free_block(MALLOC_CAP_DEFAULT | MALLOC_CAP_INTERNAL),
        heap_caps_get_free_size(MALLOC_CAP_DEFAULT | MALLOC_CAP_INTERNAL));

    // Switch to passed screen, and at that point free all other managed activities
    // Should be no-op if we didn't switch away from this screen
    gui_set_current_activity_ex(act, true);

#ifdef CONFIG_HEAP_TRACING
    // Stop the trace started when the dashboard was last shown, then dump the
    // internal DRAM heap layout and report allocations which were not freed
    heap_trace_stop();
    heap_caps_dump(MALLOC_CAP_DEFAULT | MALLOC_CAP_INTERNAL);
    dump_mem_report();
    heap_trace_start(HEAP_TRACE_ALL);
#endif

    // Refeed sensor entropy every time we return to dashboard screen
    const TickType_t tick_count = xTaskGetTickCount();
    refeed_entropy(&tick_count, sizeof(tick_count));

    // Ensure the correct/expected connection interface(s) are enabled
    // depending on whether the user is authenticated and on which interface.
    enable_connection_interfaces(keychain_get_userdata());
}

// Display the dashboard ready or welcome screen.  Await messages or user GUI input.
static void do_dashboard(jade_process_t* process, const keychain_t* const initial_keychain, const bool initial_has_pin,
    gui_activity_t* act_dashboard, wait_event_data_t* event_data)
{
    JADE_ASSERT(process);
    JADE_ASSERT(act_dashboard);
    JADE_ASSERT(event_data);

    // Loop all the time the keychain is unchanged, awaiting either a message
    // from companion app or a GUI interaction from the user
    bool acted = true;
    const uint8_t initial_userdata = keychain_get_userdata();
    const jade_msg_source_t initial_connection_selection = initialisation_source;
    const bool initial_show_connect_screen = show_connect_screen;
#ifdef CONFIG_BOARD_TYPE_TTGO_TWATCHS3
    const bool initial_show_watch_screen = show_watch_screen;
#endif

    while (keychain_get() == initial_keychain && keychain_has_pin() == initial_has_pin
        && keychain_get_userdata() == initial_userdata && initial_show_connect_screen == show_connect_screen
        && initialisation_source == initial_connection_selection
#ifdef CONFIG_BOARD_TYPE_TTGO_TWATCHS3
        && initial_show_watch_screen == show_watch_screen
#endif
    ) {
        // If the last loop did something, ensure the current dashboard screen
        // is displayed. (Doing this too eagerly can either cause unnecessary
        // screen flicker or can cause the dashboard to overwrite other screens
        // eg. BLE pairing/bonding confirm screen.)
        if (acted) {
            display_screen(process, act_dashboard);
        }

        // Fresh iteration
        acted = false;

#if defined(CONFIG_BOARD_TYPE_TTGO_TWATCHS3) && defined(CONFIG_DISPLAY_TOUCH_DIRECT)
        // A validated physical press in ANY opt-in menu also proves the key
        // works; persist this once the main task is back at the dashboard.
        if (gui_twatch_crown_seen() && !watch_crown_confirmed) {
            twatch_watch_note_crown();
        }
        const unsigned crown_home = gui_twatch_take_home_mode();
        if (crown_home) {
            if (show_watch_screen) {
                show_watch_screen = false;
                break;
            }
            if (crown_home == 2 && !show_connect_screen) {
                twatch_watch_note_crown();
                if (twatch_watch_can_enter()) {
                    // A crown press on the actual root is a lock request.
                    // A temporary signer must still explicitly confirm loss
                    // of its in-memory keys; a persisted wallet can relock.
                    if (initial_keychain && keychain_has_temporary()) {
                        main_thread_action = MAIN_THREAD_ACTIVITY_UI_MENU;
                        handle_btn(BTN_TWATCH_LOCK_WATCH);
                        cleanup_jade_process(process);
                        sensitive_assert_empty();
                        main_thread_action = MAIN_THREAD_ACTIVITY_NONE;
                        if (!show_watch_screen) {
                            acted = true;
                            continue;
                        }
                    } else {
                        if (initial_keychain) {
                            keychain_clear();
                        }
                        show_watch_screen = true;
                    }
                    break;
                }
            }
#else
        if (gui_twatch_take_home()) {
#endif
            if (show_connect_screen && !initial_keychain) {
                show_connect_screen = false;
            } else if (!show_connect_screen) {
                home_screen_menu_item = 0;
                update_home_screen_menu();
            }
            continue;
        }

#ifdef CONFIG_BOARD_TYPE_TTGO_TWATCHS3
        if (show_watch_screen && !keychain_get() && gui_current_activity() == act_dashboard) {
            twatch_face_refresh();
        }
#endif
#ifdef TWATCH_FLUID_ENABLED
        // Dedicated root-only selection, never forwarded to the GUI event bus.
        if (!show_watch_screen && !show_connect_screen && !gui_twatch_home_pending()
            && gui_current_activity() == act_dashboard) {
            const int index = gui_twatch_fluid_take_open();
            if (index >= 0 && index < NUM_HOME_SCREEN_MENU_ENTRIES) {
                home_screen_menu_item = (uint8_t)index;
                main_thread_action = MAIN_THREAD_ACTIVITY_UI_MENU;
                handle_btn(home_menu_items[home_screen_type][index].btn_id);
                acted = true;
            }
        }
#endif
        // 1. Process any message if available (do not block if no message available)
        if (!acted) {
            jade_process_load_in_message(process, false);
        }
        if (!acted && process->ctx.cbor) {
            main_thread_action = MAIN_THREAD_ACTIVITY_MESSAGE;
            dispatch_message(process);
            acted = true;
        }

        // 2. Process any outstanding GUI event if we didn't process a message (again, don't block)
        const char* ev_base;
        int32_t ev_id;
        if (!acted) {
            if (sync_wait_event(event_data, &ev_base, &ev_id, NULL, 100 / portTICK_PERIOD_MS) == ESP_OK) {
#if defined(CONFIG_BOARD_TYPE_TTGO_TWATCHS3) && defined(CONFIG_DISPLAY_TOUCH_DIRECT)
                if (show_watch_screen) {
                    // Only the out-of-band crown HOME request exits Watch Mode.
                } else
#endif
                if (show_connect_screen && ev_base == GUI_BUTTON_EVENT) {
                    // Normal button press from some other home-like screen
                    // (eg. connect/connect-to screens etc)
                    main_thread_action = MAIN_THREAD_ACTIVITY_UI_MENU;
                    handle_btn(ev_id);
                    acted = true;
#ifndef TWATCH_FLUID_ENABLED
                } else if (ev_base == GUI_EVENT) {
                    // Low-level gui event from the generic home screen
                    const size_t nbtns = sizeof(home_menu_items[0]) / sizeof(home_menu_items[0][0]);
                    const home_menu_item_t* menu_item = NULL;
                    if (ev_id == GUI_WHEEL_LEFT_EVENT) {
                        // Back, but skip over any unused menu-item entries (null text)
                        do {
                            home_screen_menu_item = (home_screen_menu_item + nbtns - 1) % nbtns;
                            menu_item = get_selected_home_screen_menu_item(NULL);
                        } while (!menu_item->text);
                        update_home_screen_menu();
                    } else if (ev_id == GUI_WHEEL_RIGHT_EVENT) {
                        // Next, but skip over any unused menu-item entries (null text)
                        do {
                            home_screen_menu_item = (home_screen_menu_item + 1) % nbtns;
                            menu_item = get_selected_home_screen_menu_item(NULL);
                        } while (!menu_item->text);
                        update_home_screen_menu();
                    } else if (ev_id == gui_get_click_event()) {
                        // Click - handle the current button's event
                        main_thread_action = MAIN_THREAD_ACTIVITY_UI_MENU;
                        menu_item = get_selected_home_screen_menu_item(NULL);
                        handle_btn(menu_item->btn_id);
                        acted = true;
                    }
#endif // !TWATCH_FLUID_ENABLED
                }
            }
        }

        if (acted) {
            // Cleanup anything attached to the dashboard process
            cleanup_jade_process(process);

            // Assert all sensitive memory was zero'd
            sensitive_assert_empty();

            // Set activity flag back to idle
            main_thread_action = MAIN_THREAD_ACTIVITY_NONE;
        }

        // Ensure to clear any decrypted keychain if in-use ble- or usb- connection lost.
        // Allow serial to be plugged even if we're not unlocked over serial for eg. charging.
        // NOTE: if this clears a populated keychain then this loop will complete
        // and cause this function to return.
        // NOTE: only applies to a *persisted* keychain - ie if we have a pin set, and *NOT*
        // if this is a temporary/emergency-restore wallet.
        if (initial_has_pin && initial_keychain && !keychain_has_temporary()) {
            if ((initial_userdata == SOURCE_SERIAL && !tolerate_usb_disconnection && !usb_is_powered())
                || (initial_userdata == SOURCE_BLE && !ble_connected())) {
                JADE_LOGI("Connection lost - clearing keychain");
                keychain_clear();
            }
        }
    }
}

#define UPDATE_HOME_SCREEN(screen_type)                                                                                \
    do {                                                                                                               \
        home_screen_type = screen_type;                                                                                \
        home_screen_menu_item = 0;                                                                                     \
        update_home_screen(status_light, status_text, label);                                                          \
        update_home_screen_menu();                                                                                     \
    } while (false)

// Main/default screen/process when ready for user interaction
void dashboard_process(void* process_ptr)
{
    JADE_LOGI("Starting: %d", xPortGetFreeHeapSize());

    jade_process_t* process = process_ptr;
    ASSERT_NO_CURRENT_MESSAGE(process);

    // At startup we expect no keychain
    JADE_ASSERT(!keychain_get());

    // Populate the static fields about the unit/fw
    device_name = get_jade_id();
    JADE_ASSERT(device_name);

    // Migrate to an empty activity, to free the splash screen
    gui_set_current_activity_ex(gui_make_activity(), true);

    // NOTE: Create 'Ready' screen for when Jade is unlocked and ready to use early, so that
    // it does not fragment the RAM (since it is long-lived).
    // NOTE: The main home screen is created as an 'unmanaged' activity, so it is not placed
    // in the list of activities to be freed by 'set_current_activity_ex()' calls.
    // This is desirable as this screen is never freed and lives as long as the application.

    // NOTE: the menu nodes are static, so we can update the menu displayed when the user scrolls
    gui_view_node_t* status_light = NULL;
    gui_view_node_t* status_text = NULL;
    gui_view_node_t* label = NULL;
    gui_activity_t* const act_home = make_home_screen_activity(device_name, running_app_info.version,
        &home_screen_selected_entry, &home_screen_next_entry, &status_light, &status_text, &label);
#ifndef TWATCH_FLUID_ENABLED
    JADE_ASSERT(home_screen_selected_entry.symbol);
    JADE_ASSERT(home_screen_selected_entry.text);
    JADE_ASSERT(home_screen_next_entry.symbol);
    JADE_ASSERT(home_screen_next_entry.text);
#endif
    JADE_ASSERT(status_light);
    JADE_ASSERT(status_text);
    JADE_ASSERT(label);

    // We may as well associate the long-lived event data with this activity also
    wait_event_data_t* const event_data = gui_activity_make_wait_event_data(act_home);
    JADE_ASSERT(event_data);

#if defined(CONFIG_BOARD_TYPE_TTGO_TWATCHS3) && defined(CONFIG_DISPLAY_TOUCH_DIRECT)
    gui_activity_register_event(act_home, GUI_EVENT, ESP_EVENT_ANY_ID, sync_wait_event_handler, event_data);
    // V2's existing auto-watch preference is honored only after a crown test.
    show_watch_screen = twatch_watch_can_enter()
        && (storage_get_twatch_prefs() & TWATCH_PREF_AUTO_WATCH) != 0;
#else
    gui_twatch_home_enable(act_home);
    gui_activity_register_event(act_home, GUI_EVENT, ESP_EVENT_ANY_ID, sync_wait_event_handler, event_data);
#endif
    while (true) {
        // Create/set current 'dashboard' screen, then process all events until that
        // dashboard is no longer appropriate - ie. until the keychain is set (or unset).
        // We have six cases:
        // 1. Ready - has keys already associated with a message source
        //    - ready screen  (created early and persistent, see above)
        // 2. Awaiting QR initialisation - this is a special case of either 3. or 4. below
        //    - just show 'Processing...' screen while we await QR client task
        // 3. Unused keys - has keys in memory, but not yet connected to an app
        //    - connect-to screen
        // 4. Locked - has persisted/encrypted keys, but no keys in memory
        //    - welcome-back screen
        // 5. Connect - as above, but user has clicked into the explanatory 'connect' screen
        //    - connect screen
        // 6. Uninitialised - has no persisted/encrypted keys and no keys in memory
        //    - setup screen
        gui_activity_t* act_dashboard = NULL;
        const bool has_pin = keychain_has_pin();
        const keychain_t* initial_keychain = keychain_get();

        wait_event_data_t* dashboard_events = event_data;
#ifdef CONFIG_BOARD_TYPE_TTGO_TWATCHS3
        if (initial_keychain || show_connect_screen || awaiting_attestation_data()) {
            show_watch_screen = false;
        }
#if defined(CONFIG_DISPLAY_TOUCH_DIRECT)
        // Set the asynchronous pairing gate before stopping NimBLE. Stop
        // before creating/displaying the managed clock to avoid a late pairing
        // screen replacing it. The pairing wait also observes this gate.
        gui_twatch_set_stealth_gate(show_watch_screen);
        if (show_watch_screen) {
            ble_stop();
        }
#endif
        if (show_watch_screen) {
            twatch_face_reset();
        }
        idletimer_twatch_set_watch_mode(show_watch_screen, watch_face_prefs & TWATCH_PREF_DISPLAY_MASK);
        if (show_watch_screen) {
            act_dashboard = make_twatch_face_activity(&watch_face, has_pin);
            dashboard_events = gui_activity_make_wait_event_data(act_dashboard);
            JADE_ASSERT(dashboard_events);
            gui_activity_register_event(
                act_dashboard, GUI_EVENT, ESP_EVENT_ANY_ID, sync_wait_event_handler, dashboard_events);
        } else
#endif
        if (awaiting_attestation_data()) {
            // Blank screen while awaiting attestation data upload
            act_dashboard = gui_make_activity();
        } else if (show_connect_screen) {
            // Some sort of connection is in progress
            if (initialisation_source == SOURCE_INTERNAL) {
                JADE_LOGI("Awaiting QR initialisation");
                act_dashboard = display_processing_message_activity();
            } else if (initial_keychain) {
                JADE_LOGI("Wallet/keys initialised but not yet saved/authed - showing Connect-To screen");
                act_dashboard = make_connect_to_activity(device_name, initialisation_source);
                gui_activity_register_event(
                    act_dashboard, GUI_BUTTON_EVENT, ESP_EVENT_ANY_ID, sync_wait_event_handler, event_data);
            } else {
                JADE_LOGI("User navigated to 'connect' screen");
                act_dashboard = make_connect_activity();
                gui_twatch_home_enable(act_dashboard);
                gui_activity_register_event(
                    act_dashboard, GUI_BUTTON_EVENT, ESP_EVENT_ANY_ID, sync_wait_event_handler, event_data);
            }
        } else {
            // Show home screen
            initialisation_source = SOURCE_NONE; // Not mid-initialisation
            if (initial_keychain) {
                JADE_ASSERT(keychain_get_userdata() != SOURCE_NONE);
                JADE_LOGI("Connected and have wallet/keys - showing home screen/Active");
                UPDATE_HOME_SCREEN(HOME_SCREEN_TYPE_ACTIVE);
            } else if (has_pin) {
                JADE_LOGI("Wallet/keys pin set but not yet loaded - showing home screen/Initialised");
                UPDATE_HOME_SCREEN(HOME_SCREEN_TYPE_LOCKED);
            } else {
                JADE_LOGI("No wallet/keys and no pin set - showing home screen/Uninitialised");
                UPDATE_HOME_SCREEN(HOME_SCREEN_TYPE_UNINIT);
            }
            act_dashboard = act_home;
        }

        // This call loops/blocks all the time the user keychain (and related details)
        // remains unchanged.  When it changes we go back round this loop setting
        // a new 'dashboard' screen and re-running the dashboard processing loop.
        // NOTE: connecting or disconnecting serial or ble will cause any keys to
        // be cleared (and bzero'd).
        do_dashboard(process, initial_keychain, has_pin, act_dashboard, dashboard_events);
    }
}
#endif // AMALGAMATED_BUILD
