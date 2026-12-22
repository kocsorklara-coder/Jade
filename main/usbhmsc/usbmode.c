#ifndef AMALGAMATED_BUILD
#include "../button_events.h"
#include "../gui.h"
#include "../jade_assert.h"
#include "../jade_tasks.h"
#include "../jade_wally_verify.h"
#include "../keychain.h"
#include "../power.h"
#include "../process.h"
#include "../process/ota_defines.h"
#include "../qrmode.h"
#include "../serial.h"
#include "../storage.h"
#include "../ui.h"
#include "../utils/malloc_ext.h"
#include "../utils/network.h"
#include "../utils/util.h"
#include "../wallet.h"
#include "usbhmsc.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <wally_descriptor.h>
#include <wally_psbt.h>
#include <wally_psbt_members.h>
#include <strings.h>

#if defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA)
#include "../multisig.h"
#include "driver/sdspi_host.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#include "ff.h"
#include "diskio_impl.h"
#include "diskio_sdmmc.h"
#include "esp_heap_caps.h"
int register_multisig_file_sd(const char* multisig_file, size_t multisig_file_len, const char** errmsg);
#endif

gui_activity_t* make_usb_connect_activity(const char* title);
void await_qr_help_activity(const char* url);

// PSBT serialisation functions
bool deserialise_psbt(const uint8_t* bytes, size_t bytes_len, struct wally_psbt** psbt_out);
bool serialise_psbt(const struct wally_psbt* psbt, uint8_t** output, size_t* output_len);
network_t network_from_psbt_type(struct wally_psbt* psbt);
int sign_psbt(jade_process_t* process, CborValue* params, network_t network_id, struct wally_psbt* psbt, bool is_qr,
    const char** errmsg);

// xpub helpers
script_variant_t xpub_script_variant_from_flags(uint32_t qr_flags);
bool handle_xpub_options(uint32_t* qr_flags, bool for_descriptor);

#define MAX_FILENAME_SIZE 256
#define MAX_FILE_ENTRIES 64

#define MIN_PSBT_FILE_SIZE 32
#define MAX_PSBT_FILE_SIZE MAX_INPUT_MSG_SIZE

// Use a short, dedicated mount point. Do not mount arbitrary subdirectories.
#define S3PRO_SD_MOUNT_POINT "/sd"
#define S3PRO_SD_NAME_MAX 48
#define S3PRO_SD_SCAN_MAX 256

static const char FW_SUFFIX[] = "_fw.bin";
static const char HASH_SUFFIX[] = ".hash";

static const char PSBT_SUFFIX[] = ".psbt";
static const char SIGNED_PSBT_SUFFIX[] = "_signed.psbt";

#define STR_ENDSWITH(str, str_len, suffix, suffix_len)                                                                 \
    (str && str_len > suffix_len && str[str_len] == '\0' && !memcmp(str + str_len - suffix_len, suffix, suffix_len))

// Function predicate to filter filenames available for a particular action
typedef bool (*filename_filter_fn_t)(const char* path, const char* filename, const size_t filename_len);

// Context object passed through to action callbacks
typedef struct {
    const char* extra_path;
    void* ctx;
    bool sdcard; // only the explicit SD menu sets this flag
    char* saved_name; // optional MAX_FILENAME_SIZE buffer, controlled by SD caller
} usbstorage_action_context_t;

static const char* s3pro_storage_mount_point(const usbstorage_action_context_t* ctx)
{
    return ctx->sdcard ? S3PRO_SD_MOUNT_POINT : USBSTORAGE_MOUNT_POINT;
}

// Restrict SD filenames to visible ASCII and a single root-directory component.
// No controls, path separators, leading dots, or ambiguous trailing whitespace.
static bool s3pro_sd_safe_name(const char* name, size_t len)
{
    if (!len || len > S3PRO_SD_NAME_MAX || name[0] == '.' || name[0] == ' '
        || name[len - 1] == '.' || name[len - 1] == ' ') {
        return false;
    }
    for (size_t i = 0; i < len; ++i) {
        const unsigned char c = (unsigned char)name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
                || c == '.' || c == '_' || c == '-' || c == ' ')) {
            return false;
        }
    }
    return true;
}

// Function/action to call on a usb-storage directory
typedef bool (*usbstorage_action_fn_t)(const usbstorage_action_context_t* ctx);

static bool file_exists(const char* file_path)
{
    JADE_ASSERT(file_path);

    struct stat buffer;
    return !stat(file_path, &buffer);
}

static size_t get_file_size(const char* filename)
{
    JADE_ASSERT(filename);

    struct stat st;
    return !stat(filename, &st) ? st.st_size : 0;
}

static WARN_UNUSED_RESULT size_t read_file_to_buffer(const char* filename, uint8_t* buffer, size_t buf_len)
{
    JADE_ASSERT(filename);
    JADE_ASSERT(buffer);
    JADE_ASSERT(buf_len);

    const size_t file_size = get_file_size(filename);
    JADE_ASSERT(buf_len >= file_size);

    FILE* const fp = fopen(filename, "rb");
    if (!fp) {
        return 0;
    }

    size_t bytes_read = 0;
    while (bytes_read < file_size) {
        const size_t n = fread(buffer + bytes_read, 1, buf_len - bytes_read, fp);
        if (!n) {
            break; // Failed: return partial read
        }
        bytes_read += n;
    }
    fclose(fp); // Note we ignore fclose failure on reading

    return bytes_read;
}

static WARN_UNUSED_RESULT size_t write_buffer_to_file(const char* filename, const uint8_t* buffer, size_t buf_len)
{
    JADE_ASSERT(filename);
    JADE_ASSERT(buffer);
    JADE_ASSERT(buf_len);

    FILE* const fp = fopen(filename, "wb");
    if (!fp) {
        return 0;
    }

    size_t bytes_written = 0;
    while (bytes_written < buf_len) {
        const size_t n = fwrite(buffer + bytes_written, 1, buf_len - bytes_written, fp);
        if (!n) {
            break; // Failed: return partial write
        }
        bytes_written += n;
    }
    if (fclose(fp) != 0) {
        bytes_written = 0; // Failed: assume a partial write
    }
    return bytes_written;
}

// Exclusive SD write: never overwrite the input transaction or an earlier export.
// Flush the data to the card, and only report success if both sync and close succeed.
static size_t s3pro_sd_write_new(const char* filename, const uint8_t* buffer, size_t len)
{
    const int fd = open(filename, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) {
        return 0;
    }
    size_t written = 0;
    while (written < len) {
        const ssize_t n = write(fd, buffer + written, len - written);
        if (n <= 0) {
            break;
        }
        written += (size_t)n;
    }
    const bool synced = written == len && fsync(fd) == 0;
    const bool closed = close(fd) == 0;
    if (!synced || !closed) {
        // Best effort cleanup; do not silently claim success if media was removed.
        if (unlink(filename) != 0) {
            JADE_LOGW("Could not remove incomplete SD export");
        }
        return 0;
    }
    return written;
}

static size_t s3pro_storage_write_file(const usbstorage_action_context_t* ctx, const char* filename,
    const uint8_t* buffer, size_t len)
{
    return ctx->sdcard ? s3pro_sd_write_new(filename, buffer, len) : write_buffer_to_file(filename, buffer, len);
}

// Keep the familiar name for the first export; subsequent exports use a bounded
// numeric suffix. O_EXCL in s3pro_sd_write_new still enforces no overwrite.
static bool s3pro_sd_output_name(char* output, const char* stem, const char* suffix, const char* extension)
{
    const size_t ext_len = strlen(extension);
    const size_t suffix_len = strlen(suffix);
    for (unsigned i = 0; i <= 99; ++i) {
        char number[4] = "";
        if (i) {
            snprintf(number, sizeof(number), "-%02u", i);
        }
        const size_t stem_max = S3PRO_SD_NAME_MAX - ext_len - suffix_len - strlen(number);
        const int n = snprintf(output, MAX_FILENAME_SIZE, "%s/%.*s%s%s%s", S3PRO_SD_MOUNT_POINT,
            (int)stem_max, stem, suffix, number, extension);
        if (n <= 0 || n >= MAX_FILENAME_SIZE) {
            return false;
        }
        struct stat st;
        if (stat(output, &st) != 0) {
            return errno == ENOENT;
        }
    }
    return false;
}

static void s3pro_sd_show_saved(const char* heading, const char* filename)
{
    const char* name = strrchr(filename, '/');
    name = name ? name + 1 : filename;
    char lines[3][17] = { { 0 } };
    const size_t len = strlen(name);
    if (!len || len > S3PRO_SD_NAME_MAX) {
        await_message_2(heading, "Power off to remove.");
        return;
    }
    for (size_t i = 0; i < len; ++i) {
        lines[i / 16][i % 16] = name[i];
    }
    await_message_4(heading, lines[0], lines[1], lines[2]);
}

// Read only exactly the expected number of bytes, using the opened file's size.
// No assert on a changed/truncated file or unexpected EOF.
static size_t s3pro_sd_read_exact(const char* filename, uint8_t* buffer, size_t len)
{
    const int fd = open(filename, O_RDONLY);
    if (fd < 0) {
        return 0;
    }
    struct stat st;
    size_t received = 0;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 && (size_t)st.st_size == len) {
        while (received < len) {
            const ssize_t n = read(fd, buffer + received, len - received);
            if (n <= 0) {
                break;
            }
            received += (size_t)n;
        }
        uint8_t extra;
        if (received == len && read(fd, &extra, 1) != 0) {
            received = 0;
        }
    }
    if (close(fd) != 0) {
        received = 0;
    }
    return received;
}

// Display list of files, and return if user selects one
// Must be passed predicate to filter filenames
// NOTE: 'extra_path' (input) is relative to the mount point, but 'filename' (output) will be the full path including
// the path to the mount point.  eg. path: "/fws" -> filename: "/usb/fws/1.0.31-beta2_ble_1356784_fw.bin"
static bool select_file_from_filtered_list(const char* title, const usbstorage_action_context_t* ctx,
    filename_filter_fn_t filter, char* filename, const size_t filename_len)
{
    JADE_ASSERT(title);
    // extra_path is optional
    JADE_ASSERT(filter);
    JADE_ASSERT(filename);
    JADE_ASSERT(filename_len == MAX_FILENAME_SIZE);

    char path[MAX_FILENAME_SIZE];
    JADE_ASSERT(ctx);
    const char* extra_path = ctx->extra_path;
    int ret = snprintf(path, sizeof(path), "%s%s", s3pro_storage_mount_point(ctx), extra_path ? extra_path : "");
    JADE_ASSERT(ret > 0 && ret < sizeof(path));
    const size_t path_len = strlen(path);

    DIR* const dir = opendir(path);
    if (!dir) {
        await_message(ctx->sdcard ? "Error opening microSD" : "Error opening USB storage");
        return false;
    }

    char* filenames[MAX_FILE_ENTRIES] = {};
    size_t num_files = 0;
    size_t scanned = 0;
    bool scan_failed = false;

    while (num_files < MAX_FILE_ENTRIES) {
        if (ctx->sdcard && scanned++ >= S3PRO_SD_SCAN_MAX) {
            scan_failed = true;
            break;
        }
        errno = 0;
        const struct dirent* const entry = readdir(dir);
        if (errno || !entry) {
            scan_failed = errno != 0;
            break;
        }

        // DT_REG: regular file
        if (entry->d_type == DT_REG) {
            JADE_ASSERT(entry->d_name);
            const size_t d_name_len = strlen(entry->d_name);
            if (path_len + 1 + d_name_len + 1 > MAX_FILENAME_SIZE) {
                // We don't support overlong filenames - skip
                continue;
            }

            // Skip files where the name begins with a '.'
            if (entry->d_name[0] == '.') {
                // Treat as a hidden file and do not show
                continue;
            }

            if (ctx->sdcard && !s3pro_sd_safe_name(entry->d_name, d_name_len)) {
                continue;
            }

            // Offer to filter function
            if (!filter(path, entry->d_name, d_name_len)) {
                // Does not pass filter - skip
                continue;
            }

            // Add to list of candidate files
            filenames[num_files] = strdup(entry->d_name);
            if (ctx->sdcard && !filenames[num_files]) {
                scan_failed = true;
                break;
            }
            JADE_ASSERT(filenames[num_files]);
            ++num_files;
        }
    }

    if (closedir(dir)) {
        JADE_LOGE("Error closing directory");
        scan_failed = true;
    }

    if (ctx->sdcard && scan_failed) {
        for (size_t i = 0; i < num_files; ++i) {
            free(filenames[i]);
        }
        await_error_2("Card read error or", "too many files");
        return false;
    }

    if (!num_files) {
        // No candidate files
        if (ctx->sdcard) {
            await_message_3("No matching files", "Use a short filename", "in the card root.");
        } else {
            await_message("No matching files found");
        }
        return false;
    }

    // Display as carousel
    gui_view_node_t* label_item = NULL;
    gui_view_node_t* filename_item = NULL;
    gui_activity_t* const act = make_carousel_activity(title, &label_item, &filename_item);
    JADE_ASSERT(filename_item);
    JADE_ASSERT(label_item);

    uint8_t selected = 0;
    gui_update_text(filename_item, filenames[selected]);
    gui_set_current_activity(act);
    int32_t ev_id;

    char label[32];
    const size_t limit = num_files + 1;
    bool done = false;
    while (!done) {
        JADE_ASSERT(selected <= num_files);
        if (selected < num_files) {
            // File item
            ret = snprintf(label, sizeof(label), ctx->sdcard ? "File %u/%u" : "Candidate file %u/%u :",
                selected + 1, num_files);
            JADE_ASSERT(ret > 0 && ret < sizeof(label));
            gui_update_text(label_item, label);
            gui_update_text(filename_item, filenames[selected]);
        } else {
            // 'Cancel' sentinel
            gui_update_text(label_item, "");
            gui_update_text(filename_item, "[Cancel]");
        }

        if (gui_activity_wait_event(act, GUI_EVENT, ESP_EVENT_ANY_ID, NULL, &ev_id, NULL, 0)) {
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

            if (!ctx->sdcard && ev_id == BTN_SETTINGS_USBSTORAGE_HELP) {
                await_qr_help_activity("blkstrm.com/jadeusbstorage");
                gui_set_current_activity(act);
            }
        }
    }

    if (selected < num_files) {
        // Copy the selected filename (including fullpath) to output
        JADE_ASSERT(filenames[selected]);
        ret = snprintf(filename, filename_len, "%s/%s", path, filenames[selected]);
        JADE_ASSERT(ret > 0 && ret < filename_len);
    } else {
        done = false; // ie. cancelled, no filename copied
    }

    if (done && ctx->sdcard) {
        // The carousel may clip long names. Show every character before opening.
        char lines[3][17] = { { 0 } };
        const char* const name = filenames[selected];
        const size_t len = strlen(name);
        const char* message[4] = { "Open this file?" };
        size_t rows = 1;
        for (size_t offset = 0; offset < len; offset += 16) {
            const size_t n = len - offset < 16 ? len - offset : 16;
            memcpy(lines[rows - 1], name + offset, n);
            message[rows] = lines[rows - 1];
            ++rows;
        }
        done = await_continueback_activity("Select File", message, rows, false, NULL);
    }

    // Free the duplicated filename strings
    for (size_t i = 0; i < num_files; ++i) {
        free(filenames[i]);
    }

    return done;
}

// Generic handler to run usb storage actions
static bool handle_usbstorage_action(const char* title, usbstorage_action_fn_t usbstorage_action,
    const usbstorage_action_context_t* ctx, const bool async_action)
{
    JADE_ASSERT(title);
    JADE_ASSERT(usbstorage_action);
    JADE_ASSERT(ctx);

    while (usb_is_powered()) {
        const char* message[] = { "Disconnect USB power and", "connect a storage device" };
        if (!await_continueback_activity(title, message, 2, true, "blkstrm.com/jadeusbstorage")) {
            return false;
        }
    }

    // Stop normal serial usb and start usbstorage
    display_processing_message_activity();
    serial_stop();

    EventGroupHandle_t usbstorage_handle = usbstorage_start();
    if (!usbstorage_handle) {
        JADE_LOGE("Failed to start USB storage!");
        await_error_2("Failed to start", "usb storage!");
        // Jade may require restart to use usb storage or serial at this point ...
        return false;
    }

    // We should only do this if within 0.4 seconds or so we don't detect a usb device already plugged

    // Now wait for either the state to change or for back button on the activity
    gui_activity_t* const prior_activity = gui_current_activity();
    gui_activity_t* act_prompt = NULL;
    int counter = 0;
    bool action_initiated = false;
    EventBits_t usbstorage_events;

    while (true) {
        // Fetch the current state set by handle_usbstorage_event()
        usbstorage_events = xEventGroupWaitBits(
            usbstorage_handle, USBSTORAGE_AVAILABLE | USBSTORAGE_ERROR, pdFALSE, pdFALSE, 100 / portTICK_PERIOD_MS);

        if (usbstorage_events & USBSTORAGE_ERROR) {
            // Error accessing USB storage: Show error and exit
            await_error_3("Error accessing usb", "storage. Note: only", "FAT32 is supported.");
            break;
        } else if (usbstorage_events == USBSTORAGE_AVAILABLE) {
            // USB storage is mounted: run the action
            if (act_prompt) {
                gui_set_current_activity(prior_activity);
            }
            JADE_LOGI("starting usbstorage_action");
            action_initiated = usbstorage_action(ctx);
            break;
        }
        // At this point, USB storage is not yet mounted

        if (!act_prompt) {
            if (++counter < 50) {
                // Wait up to 50x100 ms = ~5s before prompting user
                vTaskDelay(100 / portTICK_PERIOD_MS);
                continue;
            }

            // Prompt user to connect USB storage
            act_prompt = make_usb_connect_activity(title);
            gui_set_current_activity(act_prompt);
        }

        if (act_prompt) {
            // Handle any events from connect USB storage screen
            int32_t ev_id;
            if (gui_activity_wait_event(
                    act_prompt, GUI_BUTTON_EVENT, ESP_EVENT_ANY_ID, NULL, &ev_id, NULL, 100 / portTICK_PERIOD_MS)) {

                if (ev_id == BTN_SETTINGS_USBSTORAGE_BACK) {
                    // when the user goes back we go through here
                    // then the device hasn't started any action, but has disk detected
                    break;
                }
                if (ev_id == BTN_SETTINGS_USBSTORAGE_HELP) {
                    await_qr_help_activity("blkstrm.com/jadeusbstorage");
                    gui_set_current_activity(act_prompt);
                }
            }
        }
    }

    // If the action was not an async action (ie. it has already completed) or
    // the action was never properly started, we stop/unmount usbstorage now.
    if (!async_action || !action_initiated) {
        JADE_LOGI("stopping usb");
        usbstorage_stop();
        serial_start();
    }

    return action_initiated;
}

// OTA

static void prepare_common_msg(CborEncoder* root_map_encoder, CborEncoder* root_encoder, const jade_msg_source_t source,
    const char* method, uint8_t* buffer, const size_t buffer_len, const bool has_params, const int msg_id)
{
    JADE_ASSERT(root_map_encoder);
    JADE_ASSERT(root_encoder);
    JADE_ASSERT(method);
    JADE_ASSERT(buffer);
    JADE_ASSERT(buffer_len);

    cbor_encoder_init(root_encoder, buffer, buffer_len, 0);
    const CborError cberr = cbor_encoder_create_map(root_encoder, root_map_encoder, has_params ? 3 : 2);
    JADE_ASSERT(cberr == CborNoError);

    {
        char buf[8];
        int rc = snprintf(buf, sizeof(buf), "%d", msg_id);
        JADE_ASSERT(rc > 0 && rc < sizeof(buf));
        add_string_to_map(root_map_encoder, "id", buf);
    }
    add_string_to_map(root_map_encoder, "method", method);
}

static bool post_ota_message(const jade_msg_source_t source, const size_t fwsize, const size_t cmpsize,
    const uint8_t* hash, const size_t hash_len)
{
    JADE_ASSERT(hash);
    JADE_ASSERT(hash_len == SHA256_LEN);

    CborEncoder root_encoder;
    CborEncoder root_map_encoder;

    uint8_t buf[256]; // sufficient
    uint8_t* cbor_buf = buf + 1;
    const bool has_params = true;
    prepare_common_msg(&root_map_encoder, &root_encoder, source, "ota", cbor_buf, sizeof(buf) - 1, has_params, 0);

    CborError cberr = cbor_encode_text_stringz(&root_map_encoder, "params");
    JADE_ASSERT(cberr == CborNoError);

    CborEncoder params_encoder; // fwsize/cmpsize/fwhash
    cberr = cbor_encoder_create_map(&root_map_encoder, &params_encoder, 3);
    JADE_ASSERT(cberr == CborNoError);
    add_uint_to_map(&params_encoder, "fwsize", fwsize);
    add_uint_to_map(&params_encoder, "cmpsize", cmpsize);
    add_bytes_to_map(&params_encoder, "fwhash", hash, hash_len);

    cberr = cbor_encoder_close_container(&root_map_encoder, &params_encoder);
    JADE_ASSERT(cberr == CborNoError);

    cberr = cbor_encoder_close_container(&root_encoder, &root_map_encoder);
    JADE_ASSERT(cberr == CborNoError);

    buf[0] = source;
    const size_t cbor_len = cbor_encoder_get_buffer_size(&root_encoder, cbor_buf);
    JADE_ASSERT(cbor_len + 1 <= sizeof(buf));

    return jade_process_push_in_message(buf, cbor_len + 1);
}

static bool post_ota_data_message(const jade_msg_source_t source, uint8_t* data, size_t data_len, const int msg_id)
{
    JADE_ASSERT(data);
    JADE_ASSERT(data_len);

    uint8_t buf[JADE_OTA_BUF_SIZE + 128]; // sufficient
    uint8_t* cbor_buf = buf + 1;
    CborEncoder root_encoder;
    CborEncoder root_map_encoder;

    const bool has_params = true;
    prepare_common_msg(
        &root_map_encoder, &root_encoder, source, "ota_data", cbor_buf, sizeof(buf) - 1, has_params, msg_id);
    add_bytes_to_map(&root_map_encoder, "params", data, data_len);

    const CborError cberr = cbor_encoder_close_container(&root_encoder, &root_map_encoder);
    JADE_ASSERT(cberr == CborNoError);

    buf[0] = source;
    const size_t cbor_len = cbor_encoder_get_buffer_size(&root_encoder, cbor_buf);
    JADE_ASSERT(cbor_len + 1 <= sizeof(buf));
    return jade_process_push_in_message(buf, cbor_len + 1);
}

static bool post_ota_complete_message(const jade_msg_source_t source)
{
    uint8_t buf[64]; // sufficient
    uint8_t* cbor_buf = buf + 1;
    CborEncoder root_encoder;
    CborEncoder root_map_encoder; // id, method
    const bool has_params = false;
    prepare_common_msg(
        &root_map_encoder, &root_encoder, source, "ota_complete", cbor_buf, sizeof(buf) - 1, has_params, 0);
    const CborError cberr = cbor_encoder_close_container(&root_encoder, &root_map_encoder);
    JADE_ASSERT(cberr == CborNoError);

    buf[0] = source;
    const size_t cbor_len = cbor_encoder_get_buffer_size(&root_encoder, cbor_buf);
    JADE_ASSERT(cbor_len + 1 <= sizeof(buf));
    return jade_process_push_in_message(buf, cbor_len + 1);
}

static size_t read_fwsize(const char* str)
{
    JADE_ASSERT(str);

    const char* last_underscore = strrchr(str, '_');
    if (!last_underscore || *(last_underscore + 1) == '\0') {
        return 0;
    }

    const char* second_last_underscore = last_underscore - 1;
    while (second_last_underscore >= str) {
        if (*second_last_underscore == '_') {
            break;
        }
        --second_last_underscore;
    }

    if (second_last_underscore < str) {
        return 0;
    }

    const uint64_t MAX_FW_SIZE = 9999999;
    const char* start = second_last_underscore + 1;
    const char* end = last_underscore;
    uint32_t fwsize;
    if (!parse_uint32(start, end - start, &fwsize) || fwsize > MAX_FW_SIZE) {
        return 0;
    }
    return fwsize;
}

static bool read_hash_file_to_buffer(const char* filename, uint8_t* buffer, size_t buf_size)
{
    JADE_ASSERT(filename);
    JADE_ASSERT(buffer);
    JADE_ASSERT(buf_size == SHA256_LEN);

    char hash_hex[SHA256_LEN * 2];
    struct stat st;
    if (stat(filename, &st) != 0 || st.st_size != 64) {
        return false;
    }

    const size_t bytes_read = read_file_to_buffer(filename, (uint8_t*)hash_hex, sizeof(hash_hex));
    if (bytes_read != sizeof(hash_hex)) {
        return false;
    }

    size_t written = 0;
    const int wally_res = wally_hex_n_to_bytes(hash_hex, sizeof(hash_hex), buffer, buf_size, &written);
    JADE_ASSERT(written == SHA256_LEN);
    JADE_ASSERT(wally_res == WALLY_OK);
    return true;
}

bool handle_ota_reply(const uint8_t* msg, const size_t len, void* ctx)
{
    JADE_ASSERT(msg);
    JADE_ASSERT(len);
    JADE_ASSERT(ctx);

    bool* const ok = (bool*)ctx;
    *ok = false;

    CborParser parser;
    CborValue message;
    const CborError cberr = cbor_parser_init(msg, len, 0, &parser, &message);
    if (cberr != CborNoError || !rpc_message_valid(&message)) {
        JADE_LOGE("Invalid cbor message");
    } else {
        // Optional field, but we expect it to be present and true for a positive response
        *ok = rpc_get_bool_or("result", &message, false);
    }

    // We return true in all cases to indicate that a message was received
    // and we should stop waiting - whether the message was processed 'successfully'
    // is indicated by the 'ok' flag in the passed context object.
    return true;
}

static bool wait_for_ota_replies(size_t num_replies, const bool wait_forever, bool* is_ok)
{
    JADE_ASSERT(is_ok);
    bool any_failed = false;
    *is_ok = false;
    for (size_t i = 0; i < num_replies; ++i) {
        // Wait for a reply message from the OTA process
        int num_waits = 0;
        while (!jade_process_get_out_message(handle_ota_reply, SOURCE_INTERNAL, is_ok)) {
            // No reply yet: Keep waiting for our message to be processed.
            // Wait forever while waiting for user confirmation, and 10
            // seconds once data has begun being transferred.
            // Note jade_process_get_out_message() waits up to 20ms for messages.
            const int max_waits = 10000 / 20;
            if (!wait_forever && ++num_waits > max_waits) {
                JADE_LOGE("wait_for_ota_replies timeout");
                return false; // Timed out waiting
            }
        }
        any_failed |= !*is_ok;
    }
    if (any_failed) {
        *is_ok = false;
    }
    JADE_LOGD("wait_for_ota_replies: %d replies, OK=%d", (int)num_replies, *is_ok ? 1 : 0);
    return true; // Successfully waited for all messages
}

struct usbmode_ota_worker_data {
    char* file_to_flash;
    size_t data_to_send;
};

static void usbmode_ota_worker(void* ctx)
{
    struct usbmode_ota_worker_data* ctx_data = (struct usbmode_ota_worker_data*)ctx;
    JADE_ASSERT(ctx_data && ctx_data->file_to_flash && ctx_data->data_to_send != 0);

    uint8_t buffer[JADE_OTA_BUF_SIZE];
    int msgs_sent = 1; // Initially just an "ota" message sent
    int msgs_waited = 0;
    const int fd = open(ctx_data->file_to_flash, O_RDONLY, 0);
    free(ctx_data->file_to_flash);
    ctx_data->file_to_flash = NULL;

    // Loop passing our ota data to the ota task
    while (ctx_data->data_to_send) {
        if (msgs_sent > 1) {
            // Wait for the n-1th message that we sent. This allows this task to stay
            // ahead of the ota task so that both can work in parallel.
            const bool wait_forever = msgs_sent <= 4;
            bool ok = false;
            if (!wait_for_ota_replies(1, wait_forever, &ok)) {
                // Failed to get a reply: The ota task is dead/not responding
                break;
            }
            ++msgs_waited;
            if (!ok) {
                // Either: the user rejected the ota (msgs_waited == 1), or
                // one of our data packets was invalid and the ota failed.
                break;
            }
        }

        // Read, encode and send a chunk of data to the ota task
        const ssize_t bytes_read = fd < 0 ? 0 : read(fd, buffer, sizeof(buffer));
        if (bytes_read <= 0) {
            // Failed to read from the USB storage file.
            // e.g. the device was unplugged or is unreliable.
            break;
        }
        const bool res = post_ota_data_message(SOURCE_INTERNAL, buffer, bytes_read, msgs_sent);
        JADE_ASSERT(res);
        JADE_LOGD("posted ota_data message %d", msgs_sent);
        ++msgs_sent;
        ctx_data->data_to_send -= bytes_read;
    }

    if (fd >= 0) {
        close(fd);
    }

    /* const bool all_data_sent = ctx_data->data_to_send == 0; */
    free(ctx_data);

    // Send "ota_complete" in all cases, so ota_process() does not get stuck
    // in its message read loop. ota_process() will detect incomplete and/or
    // corrupted data and allow the user to re-try.
    //
    // TODO: add support for "ota_cancel" for the failure case.
    post_ota_complete_message(SOURCE_INTERNAL);
    ++msgs_sent;
    {
        // Wait for any outstanding ota replies
        bool ok = false;
        const bool wait_forever = false;
        wait_for_ota_replies(msgs_sent - msgs_waited, wait_forever, &ok);
    }

    // If the ota succeeded the device will be rebooted soon.
    // If the ota failed, the user can try again.

    // After ota try to unmount usbstorage and restart normal serial comms
    JADE_LOGI("OTA complete: stopping usb");
    usbstorage_stop();
    serial_start();
    vTaskDelete(NULL);
}

static void start_usb_ota_task(char* str, size_t fwsize, size_t cmpsize, uint8_t* hash, const size_t hash_len)
{
    JADE_ASSERT(str);
    JADE_ASSERT(fwsize);
    JADE_ASSERT(cmpsize);
    JADE_ASSERT(hash);
    JADE_ASSERT(hash_len == SHA256_LEN);

    const bool res = post_ota_message(SOURCE_INTERNAL, fwsize, cmpsize, hash, hash_len);
    JADE_ASSERT(res);

    // FIXME: check stack size better
    char* copy = strdup(str);
    JADE_ASSERT(copy);
    struct usbmode_ota_worker_data* ctx_data = JADE_MALLOC(sizeof(struct usbmode_ota_worker_data));
    JADE_ASSERT(ctx_data);

    ctx_data->file_to_flash = copy;
    ctx_data->data_to_send = cmpsize;

    const BaseType_t retval = xTaskCreatePinnedToCore(
        usbmode_ota_worker, "usb_ota_task", 10 * 1024, ctx_data, JADE_TASK_PRIO_USB, NULL, JADE_CORE_SECONDARY);
    JADE_ASSERT_MSG(retval == pdPASS, "Failed to create usb_ota_task, xTaskCreatePinnedToCore() returned %d", retval);
}

static bool is_full_fw_file(const char* path, const char* filename, const size_t filename_len)
{
    // Must look like a fw file (name)
    if (!STR_ENDSWITH(filename, filename_len, FW_SUFFIX, strlen(FW_SUFFIX))) {
        return false;
    }

    // Must have corresponding hash file
    char hash_filename[MAX_FILENAME_SIZE];
    if (strlen(path) + 1 + filename_len + strlen(HASH_SUFFIX) + 1 > sizeof(hash_filename)) {
        return false;
    }
    const int ret = snprintf(hash_filename, sizeof(hash_filename), "%s/%s%s", path, filename, HASH_SUFFIX);
    JADE_ASSERT(ret > 0 && ret < sizeof(hash_filename));

    return file_exists(hash_filename);
}

static bool initiate_usb_ota(const usbstorage_action_context_t* ctx)
{
    JADE_ASSERT(ctx);

    // extra_path is optional
    JADE_ASSERT(!ctx->ctx);

    char filename[MAX_FILENAME_SIZE];
    if (!select_file_from_filtered_list(
            "Select Firmware", ctx, is_full_fw_file, filename, sizeof(filename))) {
        // User abandoned
        return false;
    }

    uint8_t hash[SHA256_LEN];
    {
        char hash_filename[MAX_FILENAME_SIZE];
        const int ret = snprintf(hash_filename, sizeof(hash_filename), "%s%s", filename, HASH_SUFFIX);
        JADE_ASSERT(ret > 0 && ret < sizeof(hash_filename));

        if (!read_hash_file_to_buffer(hash_filename, hash, sizeof(hash))) {
            await_error_2("Failed to read", "hash file");
            return false;
        }
    }

    const size_t cmpsize = get_file_size(filename);
    const size_t fwsize = read_fwsize(filename);
    if (!cmpsize || !fwsize) {
        await_error_2("Failed to parse", "firmware filename");
        return false;
    }

    start_usb_ota_task(filename, fwsize, cmpsize, hash, sizeof(hash));
    return true;
}

// Initiate an OTA fw upgrade from compressed fw and hash file
// NOTE: this function starts a separate task to read the file and provide the fw chunks.
// It must return and pass control back to the main dispatcher loop to process the OTA.
bool usbstorage_firmware_ota(const char* extra_path)
{
    // extra_path is optional
    const bool is_async = true;
    const usbstorage_action_context_t ctx = { .extra_path = extra_path };
    return handle_usbstorage_action("Firmware Upgrade", initiate_usb_ota, &ctx, is_async);
}

// Sign PSBT

static bool is_psbt_file(const char* path, const char* filename, const size_t filename_len)
{
    return STR_ENDSWITH(filename, filename_len, PSBT_SUFFIX, strlen(PSBT_SUFFIX));
}

static bool is_sd_psbt_file(const char* path, const char* filename, const size_t filename_len)
{
    (void)path;
    return filename_len > strlen(PSBT_SUFFIX)
        && !strcasecmp(filename + filename_len - strlen(PSBT_SUFFIX), PSBT_SUFFIX);
}

// New signatures (not just a successful return from the signing engine).
// Include legacy/segwit ECDSA signatures, Taproot key signatures and leaf sigs.
static bool s3pro_sd_signature_count(const struct wally_psbt* psbt, size_t* count)
{
    *count = 0;
    for (size_t i = 0; i < psbt->num_inputs; ++i) {
        size_t taproot_len = 0;
        if (wally_psbt_get_input_taproot_signature_len(psbt, i, &taproot_len) != WALLY_OK) {
            return false;
        }
        *count += psbt->inputs[i].signatures.num_items + psbt->inputs[i].taproot_leaf_signatures.num_items
            + (taproot_len != 0);
    }
    return true;
}

static bool sign_usb_psbt(const usbstorage_action_context_t* ctx)
{
    JADE_ASSERT(ctx);

    // extra_path is optional
    JADE_ASSERT(!ctx->ctx);

    char filename[MAX_FILENAME_SIZE];
    if (!select_file_from_filtered_list("Select PSBT", ctx, ctx->sdcard ? is_sd_psbt_file : is_psbt_file, filename, sizeof(filename))) {
        return false;
    }

    // Sanity check file size
    size_t psbt_len = get_file_size(filename);
    if (psbt_len < MIN_PSBT_FILE_SIZE) {
        await_error("Invalid PSBT file");
        return false;
    }
    if (psbt_len > MAX_PSBT_FILE_SIZE) {
        await_error("PSBT file too large");
        return false;
    }

    bool retval = false;
    struct wally_psbt* psbt = NULL;
    const size_t filename_len = strlen(filename);

    bool b64 = false;
    size_t psbt_capacity = psbt_len;
    uint8_t* psbt_bytes = ctx->sdcard ? malloc(psbt_len) : JADE_MALLOC_PREFER_SPIRAM(psbt_len);
    if (!psbt_bytes) {
        await_error("Not enough memory");
        return false;
    }

    // Try to read as binary psbt first
    const size_t bytes_read = ctx->sdcard ? s3pro_sd_read_exact(filename, psbt_bytes, psbt_len)
                                        : read_file_to_buffer(filename, psbt_bytes, psbt_len);
    if (bytes_read != psbt_len) {
        wally_bzero(psbt_bytes, psbt_capacity);
        free(psbt_bytes);
        await_error("PSBT file read failed");
        return false;
    }
    if ((ctx->sdcard && memcmp(psbt_bytes, "psbt\xff", 5))
        || !deserialise_psbt(psbt_bytes, psbt_len, &psbt) || !psbt) {
        // A malformed binary SD PSBT is not base64.
        if (ctx->sdcard && !memcmp(psbt_bytes, "psbt\xff", 5)) {
            await_error("Invalid binary PSBT");
            goto cleanup;
        }
        // Failed ...
        // Try to interpret as base64 text file

        // Reduce length if file includes trailing whitespace
        while (psbt_len && safe_isspace(psbt_bytes[psbt_len - 1])) {
            --psbt_len;
        }

        size_t written = 0;
        char* const psbt64 = (char*)psbt_bytes;
        if (ctx->sdcard && !psbt_len) {
            await_error("Invalid PSBT file");
            goto cleanup;
        }
        psbt_bytes = ctx->sdcard ? malloc(psbt_len) : JADE_MALLOC_PREFER_SPIRAM(psbt_len); // sufficient
        if (!psbt_bytes) {
            wally_bzero(psbt64, psbt_capacity);
            free(psbt64);
            await_error("Not enough memory");
            goto cleanup;
        }
        const int wret = wally_base64_n_to_bytes(psbt64, psbt_len, 0, psbt_bytes, psbt_len, &written);
        wally_bzero(psbt64, psbt_capacity);
        free(psbt64);
        psbt_capacity = psbt_len;

        if (wret != WALLY_OK || !written || written > psbt_len) {
            await_error("Failed to load PSBT");
            goto cleanup;
        }
        psbt_len = written;
        b64 = true;

        // Deserialise bytes
        if ((ctx->sdcard && (psbt_len < 5 || memcmp(psbt_bytes, "psbt\xff", 5)))
            || !deserialise_psbt(psbt_bytes, psbt_len, &psbt) || !psbt) {
            await_error("Failed to load PSBT");
            goto cleanup;
        }
    }

    // Free bytes loaded from file
    wally_bzero(psbt_bytes, psbt_capacity);
    free(psbt_bytes);
    psbt_bytes = NULL;
    psbt_len = 0;
    psbt_capacity = 0;

    // Sign PSBT through the existing Jade engine. The SD feature is Bitcoin-only.
    size_t signatures_before = 0;
    if (ctx->sdcard) {
        size_t is_elements = 0;
        if (!keychain_get() || wally_psbt_is_elements(psbt, &is_elements) != WALLY_OK || is_elements) {
            await_error("Bitcoin PSBT required");
            goto cleanup;
        }
        if (!s3pro_sd_signature_count(psbt, &signatures_before)) {
            await_error("Cannot inspect PSBT");
            goto cleanup;
        }
    }
    const char* errmsg = NULL;
    const network_t network_id = network_from_psbt_type(psbt);

    // Note we pass NULL process/params as we don't have any additional info
    const int errcode = sign_psbt(NULL, NULL, network_id, psbt, false, &errmsg);
    if (errcode) {
        if (errcode != CBOR_RPC_USER_CANCELLED) {
            await_error(errmsg);
        }
        goto cleanup;
    }

    if (ctx->sdcard) {
        size_t signatures_after = 0;
        if (!s3pro_sd_signature_count(psbt, &signatures_after) || signatures_after <= signatures_before) {
            await_error_2("No new signatures", "Nothing exported");
            goto cleanup;
        }
    }

    // Write to file
    // Create a new file if name not too long.  If new name would be too long, overwrite existing file.
    char output_filename[MAX_FILENAME_SIZE];
    if (ctx->sdcard) {
        char stem[S3PRO_SD_NAME_MAX + 1];
        const char* name = strrchr(filename, '/') + 1;
        const size_t stem_len = strlen(name) - strlen(PSBT_SUFFIX);
        if (stem_len >= sizeof(stem)) {
            await_error("Filename too long");
            goto cleanup;
        }
        memcpy(stem, name, stem_len);
        stem[stem_len] = '\0';
        if (!s3pro_sd_output_name(output_filename, stem, "_signed", ".psbt")) {
            await_error("No free output filename");
            goto cleanup;
        }
    } else if (filename_len - strlen(PSBT_SUFFIX) + strlen(SIGNED_PSBT_SUFFIX) + 1 > MAX_FILENAME_SIZE) {
        await_error_3("Warning: Long filename", "Overwriting existing", "psbt file");
        strcpy(output_filename, filename);
    } else {
        const int ret = snprintf(output_filename, sizeof(output_filename), "%.*s%s", filename_len - strlen(PSBT_SUFFIX),
            filename, SIGNED_PSBT_SUFFIX);
        JADE_ASSERT(ret > 0 && ret < sizeof(output_filename));
    }

    if (b64) {
        // Encode to base64
        char* psbt64 = NULL;
        if (wally_psbt_to_base64(psbt, 0, &psbt64) != WALLY_OK || !psbt64) {
            await_error_2("Failed to", "serialise PSBT");
            goto cleanup;
        }
        const size_t psbt64_len = strlen(psbt64);
        const size_t written = s3pro_storage_write_file(ctx, output_filename, (const uint8_t*)psbt64, psbt64_len);
        wally_bzero(psbt64, psbt64_len);
        JADE_WALLY_VERIFY(wally_free_string(psbt64));
        if (written != psbt64_len) {
            await_error_2("Failed to", "write PSBT");
            goto cleanup;
        }
    } else {
        // Serialise signed PSBT to bytes
        if (!serialise_psbt(psbt, &psbt_bytes, &psbt_len)) {
            await_error_2("Failed to", "serialise PSBT");
            goto cleanup;
        }
        psbt_capacity = psbt_len;
        const size_t written = s3pro_storage_write_file(ctx, output_filename, psbt_bytes, psbt_len);
        if (written != psbt_len) {
            await_error_2("Failed to", "write PSBT");
            goto cleanup;
        }
    }

    const char* mount_point = s3pro_storage_mount_point(ctx);
    const size_t mount_point_len = strlen(mount_point);
    JADE_ASSERT(strlen(output_filename) > mount_point_len);
    JADE_ASSERT(!memcmp(output_filename, mount_point, mount_point_len));
    if (!ctx->sdcard) {
        await_error_2("PSBT file saved:", output_filename + mount_point_len + 1);
    } else if (ctx->saved_name) {
        strcpy(ctx->saved_name, output_filename);
    }
    retval = true;

cleanup:
    if (psbt) {
        JADE_WALLY_VERIFY(wally_psbt_free(psbt));
    }
    if (psbt_bytes) {
        wally_bzero(psbt_bytes, psbt_capacity);
        free(psbt_bytes);
    }

    return retval;
}

// Sign PSBT file, and write updated file back to the usb-storage directory.
// Accepts binary PSBT or base64-encoded PSBT file as 'xxx.psbt'.
// After any signatures are added, the file is written in the same format.
void usbstorage_sign_psbt(const char* extra_path)
{
    // extra_path is optional
    const bool is_async = false;
    const usbstorage_action_context_t ctx = { .extra_path = extra_path };
    handle_usbstorage_action("Sign PSBT", sign_usb_psbt, &ctx, is_async);
}

static gui_activity_t* make_export_xpub_prompt_activity(const bool sdcard)
{
    const char* message[] = { "Save wallet Xpub to", "connected storage?" };
    const char* sd_message[] = { "Export singlesig Xpub", "to microSD?", "This reveals account", "addresses to readers." };

    btn_data_t hdrbtns[] = { { .txt = "=", .font = JADE_SYMBOLS_16x16_FONT, .ev_id = BTN_SETTINGS_EXPORT_XPUB_BACK },
        { .txt = NULL, .font = GUI_DEFAULT_FONT, .ev_id = GUI_BUTTON_EVENT_NONE } };

    btn_data_t ftrbtns[] = { { .txt = "Options",
                                 .font = GUI_DEFAULT_FONT,
                                 .ev_id = BTN_SETTINGS_USBSTORAGE_EXPORT_XPUB_OPTIONS,
                                 .borders = GUI_BORDER_TOPRIGHT },
        { .txt = "Export",
            .font = GUI_DEFAULT_FONT,
            .ev_id = BTN_SETTINGS_USBSTORAGE_EXPORT_XPUB_ACTION,
            .borders = GUI_BORDER_TOPLEFT } };
    return make_show_message_activity(sdcard ? sd_message : message, sdcard ? 4 : 2,
        "Export Xpub", hdrbtns, 2, ftrbtns, 2);
}

static bool export_usb_xpub_fn(const usbstorage_action_context_t* ctx)
{
    uint32_t qr_flags = storage_get_qr_flags();
    qr_flags &= ~QR_XPUB_MULTISIG; // Disallow multisig

    gui_activity_t* act = make_export_xpub_prompt_activity(ctx->sdcard);
    gui_set_current_activity(act);

    while (true) {
        const int32_t ev_id = gui_activity_wait_button(act, BTN_EVENT_TIMEOUT);

        if (ev_id == BTN_SETTINGS_USBSTORAGE_EXPORT_XPUB_OPTIONS) {
            const bool for_descriptor = true;
            handle_xpub_options(&qr_flags, for_descriptor);
            gui_set_current_activity(act);
        } else if (ev_id == BTN_SETTINGS_USBSTORAGE_EXPORT_XPUB_ACTION) {
            break; // Fall through to perform the export
        } else if (ev_id == BTN_SETTINGS_EXPORT_XPUB_BACK) {
            return !ctx->sdcard;
        } else if (ev_id != BTN_EVENT_TIMEOUT) {
            return false;
        }
    }

    JADE_ASSERT(!(qr_flags & QR_XPUB_MULTISIG));
    char descriptor[512], *p = descriptor; // sufficient
    const script_variant_t script_variant = xpub_script_variant_from_flags(qr_flags);
    bool is_wrapped = false;

    // Descriptor type
    switch (script_variant) {
    case P2PKH:
        memcpy(p, "pkh([", sizeof("pkh(["));
        p += sizeof("pkh([") - 1;
        break;
    case P2WPKH_P2SH:
        memcpy(p, "sh(", sizeof("sh("));
        p += sizeof("sh(") - 1;
        is_wrapped = true;
        goto p2wpkh;
        break;
    case P2WPKH:
    p2wpkh:
        memcpy(p, "wpkh([", sizeof("wpkh(["));
        p += sizeof("wpkh([") - 1;
        break;
    case P2TR:
        memcpy(p, "tr([", sizeof("tr(["));
        p += sizeof("tr([") - 1;
        break;
    default:
        JADE_ASSERT(false);
    }

    // Fingerprint
    {
        uint8_t user_fingerprint[BIP32_KEY_FINGERPRINT_LEN];
        wallet_get_fingerprint(user_fingerprint, sizeof(user_fingerprint));
        char* fphex = NULL;
        JADE_WALLY_VERIFY(wally_hex_from_bytes(user_fingerprint, sizeof(user_fingerprint), &fphex));
        JADE_ASSERT(fphex && strlen(fphex) == BIP32_KEY_FINGERPRINT_LEN * 2);
        memcpy(p, fphex, BIP32_KEY_FINGERPRINT_LEN * 2);
        wally_free_string(fphex);
        p += BIP32_KEY_FINGERPRINT_LEN * 2;
        *p++ = '/';
        *p = '\0';
    }

    // Path
    const uint16_t account_index = qr_flags >> ACCOUNT_INDEX_FLAGS_SHIFT;
    uint32_t path[EXPORT_XPUB_PATH_LEN];
    size_t path_len = 0;
    wallet_get_default_xpub_export_path(script_variant, account_index, path, EXPORT_XPUB_PATH_LEN, &path_len);
    const bool path_only = true;
    const size_t remaining_len = sizeof(descriptor) - (p - descriptor);
    const bool ret = wallet_bip32_path_as_str(path, path_len, p, remaining_len, path_only);
    JADE_ASSERT(ret);
    p += strlen(p);
    *p++ = ']';
    *p = '\0';

    network_t network_id;
    if (keychain_get_network_type_restriction() == NETWORK_TYPE_TEST) {
        network_id = NETWORK_BITCOIN_TESTNET;
    } else {
        network_id = NETWORK_BITCOIN;
    }

    // xpub
    {
        char* xpub = NULL;
        if (!wallet_get_xpub(network_id, path, path_len, &xpub) || !xpub) {
            await_error_2("unable to get", "xpub from path");
            return false;
        }
        const size_t xpub_len = strlen(xpub);
        // Ensure enough space remains to close the descriptor and add checksum
        JADE_ASSERT(p + xpub_len < descriptor + (sizeof(descriptor) - 32));
        strncpy(p, xpub, xpub_len);
        p += xpub_len;
        wally_free_string(xpub);
        const char* suffix = ctx->sdcard ? "/<0;1>/*)" : "/0/*)";
        const size_t suffix_len = strlen(suffix);
        memcpy(p, suffix, suffix_len);
        p += suffix_len;
        if (is_wrapped) {
            *p++ = ')';
        }
        *p++ = '\0';
    }

    // Checksum
    const uint32_t flags = 16 << WALLY_MINISCRIPT_DEPTH_SHIFT;
    struct wally_descriptor* d = NULL;
    if (wally_descriptor_parse(descriptor, NULL, network_id, flags, &d) != WALLY_OK
        || !d || !d->src || d->src_len >= sizeof(descriptor)) {
        if (d) {
            JADE_WALLY_VERIFY(wally_descriptor_free(d));
        }
        await_error("Descriptor unavailable");
        return false;
    }
    // Use the canonical form with checksum from the parsed descriptor
    const size_t descriptor_len = d->src_len;
    memcpy(descriptor, d->src, descriptor_len);
    descriptor[descriptor_len] = '\0';
    JADE_WALLY_VERIFY(wally_descriptor_free(d));

    char output_filename[MAX_FILENAME_SIZE];
    if (ctx->sdcard) {
        const char* checksum = strrchr(descriptor, '#');
        if (!checksum || strlen(checksum) != 9 || !strstr(descriptor, "/<0;1>/*")
            || !s3pro_sd_output_name(output_filename, "jade-xpub", "", ".txt")) {
            await_error("Cannot export descriptor");
            return false;
        }
    } else {
        const int output_len = snprintf(output_filename, sizeof(output_filename), "%s/jade-xpub.txt", s3pro_storage_mount_point(ctx));
        JADE_ASSERT(output_len > 0 && output_len < sizeof(output_filename));
    }
    const size_t written = s3pro_storage_write_file(ctx, output_filename, (const uint8_t*)descriptor, descriptor_len);

    if (written != descriptor_len) {
        await_error_2("Failed to save", "xpub file");
        return false;
    }

    if (!ctx->sdcard) {
        await_message_2("xpub saved to", "jade-xpub.txt");
    } else if (ctx->saved_name) {
        strcpy(ctx->saved_name, output_filename);
    }
    return true;
}

void usbstorage_export_xpub(const char* extra_path)
{
    const bool is_async = false;
    usbstorage_action_context_t ctx = { .extra_path = NULL, .ctx = NULL };
    handle_usbstorage_action("Export Xpub", export_usb_xpub_fn, &ctx, is_async);
}

#if defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA)
// The LilyGO schematic assigns SD_CS to GPIO14 and shares SPI2 with the LCD.
// Only this board's explicit storage menu is permitted to use the slot.
#define S3PRO_SD_CS GPIO_NUM_14
#define S3PRO_SD_FREQ_KHZ 10000

static bool s3pro_sd_prepared;
static uint32_t s3pro_sd_serial;
static uint64_t s3pro_sd_capacity_bytes;

static void s3pro_sd_idle_cs(void)
{
    // Keep an unmounted card deselected while the screen carries SPI traffic.
    ESP_ERROR_CHECK(gpio_set_level(S3PRO_SD_CS, 1));
    ESP_ERROR_CHECK(gpio_set_direction(S3PRO_SD_CS, GPIO_MODE_OUTPUT));
}

static sdspi_device_config_t s3pro_sd_slot(void)
{
    sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot.host_id = CONFIG_DISPLAY_SPI_HOST;
    slot.gpio_cs = S3PRO_SD_CS;
    return slot;
}

static sdmmc_host_t s3pro_sd_host(void)
{
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = CONFIG_DISPLAY_SPI_HOST;
    // Moderate frequency for a shared bus. LCD retains its existing clock.
    host.max_freq_khz = S3PRO_SD_FREQ_KHZ;
    return host;
}

void s3pro_sd_prepare(void)
{
    // Before LCD IO creation: drive both chip-selects high. Only negotiate
    // the card's transport mode, not its partition table or filesystem.
    ESP_ERROR_CHECK(gpio_set_level(CONFIG_DISPLAY_PIN_CS, 1));
    ESP_ERROR_CHECK(gpio_set_direction(CONFIG_DISPLAY_PIN_CS, GPIO_MODE_OUTPUT));
    s3pro_sd_idle_cs();

    s3pro_sd_prepared = false;
    sdspi_device_config_t slot = s3pro_sd_slot();
    sdmmc_host_t host = s3pro_sd_host();
    sdspi_dev_handle_t handle;
    if (sdspi_host_init() != ESP_OK || sdspi_host_init_device(&slot, &handle) != ESP_OK) {
        s3pro_sd_idle_cs();
        return;
    }
    host.slot = handle;
    sdmmc_card_t* card = calloc(1, sizeof(*card));
    if (card && sdmmc_card_init(&host, card) == ESP_OK && card->is_mem && !card->is_sdio && !card->is_mmc) {
        s3pro_sd_prepared = true;
        s3pro_sd_serial = card->cid.serial;
        s3pro_sd_capacity_bytes = (uint64_t)card->csd.capacity * card->csd.sector_size;
    }
    free(card);

    if (sdspi_host_remove_device(handle) != ESP_OK) {
        s3pro_sd_prepared = false;
    }
    s3pro_sd_idle_cs();
}

static sdmmc_card_t* s3pro_sd_mount(void)
{
    if (!s3pro_sd_prepared) {
        await_error_3("No card prepared.", "Insert FAT32 card", "before powering on.");
        return NULL;
    }

    display_processing_message_activity();
    sdmmc_card_t* card = NULL;
    const sdmmc_host_t host = s3pro_sd_host();
    const sdspi_device_config_t slot = s3pro_sd_slot();
    const esp_vfs_fat_mount_config_t config = {
        .format_if_mount_failed = false, // Never format an untrusted card.
        .max_files = 2,
        .allocation_unit_size = 0,
    };
    const esp_err_t err = esp_vfs_fat_sdspi_mount(S3PRO_SD_MOUNT_POINT, &host, &slot, &config, &card);
    if (err != ESP_OK || !card) {
        s3pro_sd_idle_cs();
        // A non-FAT card can still be explicitly formatted after raw CID checking.
        await_error_3("Cannot mount card.", "Use FAT32 or Format", "in Card Tools.");
        return NULL;
    }
    // This is a consistency check, not an authentication mechanism.
    if (!card->is_mem || card->is_sdio || card->is_mmc || card->cid.serial != s3pro_sd_serial
        || (uint64_t)card->csd.capacity * card->csd.sector_size != s3pro_sd_capacity_bytes) {
        const esp_err_t unmount_err = esp_vfs_fat_sdcard_unmount(S3PRO_SD_MOUNT_POINT, card);
        if (unmount_err != ESP_OK) {
            JADE_LOGW("microSD unmount failed");
        }
        s3pro_sd_idle_cs();
        s3pro_sd_prepared = false;
        await_error_2("Card changed", "Restart with card");
        return NULL;
    }
    return card;
}

static bool s3pro_sd_unmount(sdmmc_card_t* card)
{
    const esp_err_t err = esp_vfs_fat_sdcard_unmount(S3PRO_SD_MOUNT_POINT, card);
    // Do not free the SPI bus: it belongs to the display.
    s3pro_sd_idle_cs();
    if (err != ESP_OK) {
        s3pro_sd_prepared = false;
        await_error_2("Card unmount failed", "Power off device");
        return false;
    }
    return true;
}

// Export only a standard BIP48 sorted multisig registration. The variable
// receive/change paths match the usual Jade signing path convention.
// Never export a blinding key, private key, or guess a non-standard path.
static bool s3pro_build_multisig_descriptor(const multisig_data_t* data, const signer_t* signers,
    size_t count, char* output, size_t capacity, network_t* network)
{
    const bool wrapped = data->variant == MULTI_P2WSH_P2SH;
    if ((!wrapped && data->variant != MULTI_P2WSH) || !data->sorted || data->master_blinding_key_len
        || count != data->num_xpubs || count < 2 || count > MAX_ALLOWED_SIGNERS
        || !data->threshold || data->threshold > count) {
        return false;
    }

    int n = snprintf(output, capacity, "%swsh(sortedmulti(%u", wrapped ? "sh(" : "", (unsigned)data->threshold);
    if (n < 0 || (size_t)n >= capacity) {
        return false;
    }
    size_t used = (size_t)n;
    *network = NETWORK_NONE;
    for (size_t i = 0; i < count; ++i) {
        const signer_t* signer = signers + i;
        if (signer->path_is_string || signer->path_len || signer->derivation_len != 4
            || signer->derivation[0] != 0x80000030u
            || (signer->derivation[1] != 0x80000000u && signer->derivation[1] != 0x80000001u)
            || !(signer->derivation[2] & 0x80000000u)
            || signer->derivation[3] != (wrapped ? 0x80000001u : 0x80000002u)
            || signer->xpub_len < 5 || signer->xpub_len >= sizeof(signer->xpub)
            || strnlen(signer->xpub, sizeof(signer->xpub)) != signer->xpub_len) {
            return false;
        }
        const network_t net = signer->derivation[1] == 0x80000000u ? NETWORK_BITCOIN : NETWORK_BITCOIN_TESTNET;
        if ((*network != NETWORK_NONE && *network != net)
            || strncmp(signer->xpub, net == NETWORK_BITCOIN ? "xpub" : "tpub", 4)
            || strspn(signer->xpub, "123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz")
                != signer->xpub_len) {
            return false;
        }
        *network = net;
        char path[64];
        if (!wallet_bip32_path_as_str(signer->derivation, signer->derivation_len, path, sizeof(path), true)) {
            return false;
        }
        n = snprintf(output + used, capacity - used, ",[%02x%02x%02x%02x/%s]%s/<0;1>/*",
            (unsigned)signer->fingerprint[0], (unsigned)signer->fingerprint[1],
            (unsigned)signer->fingerprint[2], (unsigned)signer->fingerprint[3], path, signer->xpub);
        if (n < 0 || (size_t)n >= capacity - used) {
            return false;
        }
        used += (size_t)n;
    }
    n = snprintf(output + used, capacity - used, "%s", wrapped ? ")))" : "))");
    return n >= 0 && (size_t)n < capacity - used;
}

void s3pro_sd_export_multisig(const char* wallet_name)
{
    if (!keychain_get()) {
        await_error("Unlock wallet first");
        return;
    }
    const size_t capacity = 4096;
    char* output = malloc(capacity);
    signer_t* signers = calloc(MAX_ALLOWED_SIGNERS, sizeof(*signers));
    multisig_data_t* data = calloc(1, sizeof(*data));
    struct wally_descriptor* d = NULL;
    const char* errmsg = NULL;
    size_t count = 0;
    network_t network = NETWORK_NONE;
    bool valid = output && signers && data
        && multisig_load_from_storage(wallet_name, data, signers, MAX_ALLOWED_SIGNERS, &count, &errmsg)
        && s3pro_build_multisig_descriptor(data, signers, count, output, capacity, &network);
    // The record may have contained a Liquid blinding key even if we reject it.
    if (data) {
        wally_bzero(data, sizeof(*data));
    }
    free(data);
    free(signers);
    const network_type_t restriction = keychain_get_network_type_restriction();
    valid = valid && (restriction == NETWORK_TYPE_NONE || restriction == network_to_type(network));
    if (valid) {
        const uint32_t flags = 16 << WALLY_MINISCRIPT_DEPTH_SHIFT;
        valid = wally_descriptor_parse(output, NULL, network, flags, &d) == WALLY_OK
            && d && d->src && d->src_len < capacity;
    }
    if (valid) {
        // Match Jade's native xpub descriptor exporter: use the parser's
        // checksummed source, not a separately implemented checksum.
        memcpy(output, d->src, d->src_len);
        output[d->src_len] = '\0';
        const char* checksum = strrchr(output, '#');
        valid = checksum && strlen(checksum) == 9 && strstr(output, "/<0;1>/*");
    }
    if (d) {
        JADE_WALLY_VERIFY(wally_descriptor_free(d));
    }
    if (!valid) {
        free(output);
        await_error_3("Descriptor unavailable", "Standard sorted BIP48", "Bitcoin wallets only");
        return;
    }
    const char* message[] = { "Watch-only wallet data", "File reveals wallet addresses", "Export to microSD?" };
    if (!await_continueback_activity("Export Descriptor", message, 3, false, NULL) || !keychain_get()) {
        free(output);
        return;
    }

    sdmmc_card_t* card = s3pro_sd_mount();
    if (!card) {
        free(output);
        return;
    }
    char filename[MAX_FILENAME_SIZE];
    const size_t len = strlen(output);
    const bool saved = s3pro_sd_output_name(filename, "jade-multisig", "", ".txt")
        && s3pro_sd_write_new(filename, (const uint8_t*)output, len) == len;
    free(output);
    if (s3pro_sd_unmount(card)) {
        if (saved) {
            s3pro_sd_show_saved("Descriptor saved", filename);
        } else {
            await_error("Descriptor export failed");
        }
    }
}

static void s3pro_sd_run(usbstorage_action_fn_t action, const bool sign)
{
    if (!keychain_get()) {
        await_error("Unlock wallet first");
        return;
    }
    // No serial stop, USB host, OTG, radio toggle, or pinserver calls.
    // The existing signing engine still performs all user confirmations.
    sdmmc_card_t* card = s3pro_sd_mount();
    if (!card) {
        return;
    }
    char filename[MAX_FILENAME_SIZE] = "";
    const usbstorage_action_context_t ctx = { .extra_path = NULL, .sdcard = true, .saved_name = filename };
    const bool success = action(&ctx);
    if (s3pro_sd_unmount(card) && success) {
        s3pro_sd_show_saved(sign ? "PSBT saved" : "Descriptor saved", filename);
    }
}

void s3pro_sd_sign_psbt(void)
{
    s3pro_sd_run(sign_usb_psbt, true);
}

void s3pro_sd_export_xpub(void)
{
    s3pro_sd_run(export_usb_xpub_fn, false);
}

// The SD card has exactly one registered FAT drive. Never use a default drive.
static bool s3pro_sd_space(sdmmc_card_t* card, uint64_t* total, uint64_t* free_bytes)
{
    const BYTE drive = ff_diskio_get_pdrv_card(card);
    if (drive == FF_DRV_NOT_USED || drive > 9) {
        return false;
    }
    const char path[] = { (char)('0' + drive), ':', 0 };
    DWORD free_clusters = 0;
    FATFS* fs = NULL;
    if (f_getfree(path, &free_clusters, &fs) != FR_OK || !fs || fs->fs_type != FS_FAT32
        || fs->n_fatent < 2 || free_clusters > fs->n_fatent - 2 || !fs->csize) {
        return false;
    }
    const uint64_t cluster_bytes = (uint64_t)fs->csize * card->csd.sector_size;
    *total = (uint64_t)(fs->n_fatent - 2) * cluster_bytes;
    *free_bytes = (uint64_t)free_clusters * cluster_bytes;
    return *total <= s3pro_sd_capacity_bytes;
}

void s3pro_sd_card_info(void)
{
    sdmmc_card_t* card = s3pro_sd_mount();
    if (!card) {
        return;
    }
    char capacity[32], free_text[32], used_text[32];
    const unsigned long mib = (unsigned long)(((uint64_t)card->csd.capacity * card->csd.sector_size) / (1024 * 1024));
    snprintf(capacity, sizeof(capacity), "Capacity: %lu MiB", mib);
    uint64_t total = 0, free_bytes = 0;
    const bool space_ok = s3pro_sd_space(card, &total, &free_bytes);
    if (s3pro_sd_unmount(card)) {
        if (space_ok) {
            snprintf(free_text, sizeof(free_text), "Free: %lu MiB", (unsigned long)(free_bytes / (1024 * 1024)));
            snprintf(used_text, sizeof(used_text), "Used: %lu MiB", (unsigned long)((total - free_bytes) / (1024 * 1024)));
            await_message_4("microSD ready - FAT32", capacity, free_text, used_text);
        } else {
            await_message_3("microSD mounted", capacity, "FAT32 space unavailable");
        }
    }
}

// Explicit format path, independent of FAT mount. Only the already prepared
// physical SD card is passed to the FatFs disk driver. No SPI flash/NVS APIs.
static bool s3pro_sd_format_raw(void)
{
    bool ok = false;
    bool attached = false;
    bool disk_registered = false;
    BYTE drive = FF_DRV_NOT_USED;
    sdspi_dev_handle_t handle;
    sdmmc_card_t* card = calloc(1, sizeof(*card));
    void* work = heap_caps_malloc(4096, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!card || !work || sdspi_host_init() != ESP_OK) {
        goto cleanup;
    }
    const sdspi_device_config_t slot = s3pro_sd_slot();
    sdmmc_host_t host = s3pro_sd_host();
    if (sdspi_host_init_device(&slot, &handle) != ESP_OK) {
        goto cleanup;
    }
    attached = true;
    host.slot = handle;
    if (sdmmc_card_init(&host, card) != ESP_OK || !card->is_mem || card->is_sdio || card->is_mmc
        || card->cid.serial != s3pro_sd_serial || card->csd.sector_size != 512
        || (uint64_t)card->csd.capacity * card->csd.sector_size != s3pro_sd_capacity_bytes
        || card->csd.capacity < 131072 || s3pro_sd_capacity_bytes / 512 > UINT32_MAX) {
        goto cleanup;
    }
    if (ff_diskio_get_drive(&drive) != ESP_OK || drive == FF_DRV_NOT_USED || drive > 9) {
        goto cleanup;
    }
    ff_diskio_register_sdmmc(drive, card);
    disk_registered = true;
    ff_sdmmc_set_disk_status_check(drive, true);
    const char path[] = { (char)('0' + drive), ':', 0 };
    const LBA_t partitions[] = { 100, 0, 0, 0 };
    const MKFS_PARM options = { .fmt = FM_FAT32, .n_fat = 2 };
    // First destructive operation occurs only after the explicit hold and
    // raw identity/capacity checks above. Repartition the card as one volume.
    ok = f_fdisk(drive, partitions, work) == FR_OK
        && f_mkfs(path, &options, work, 4096) == FR_OK
        && disk_ioctl(drive, CTRL_SYNC, NULL) == RES_OK;

cleanup:
    if (disk_registered) {
        ff_diskio_unregister(drive);
    }
    if (attached && sdspi_host_remove_device(handle) != ESP_OK) {
        ok = false;
    }
    free(work);
    free(card);
    s3pro_sd_idle_cs();
    return ok;
}

void s3pro_sd_format(void)
{
    if (!s3pro_sd_prepared) {
        await_error_2("Insert microSD before", "powering on Jade.");
        return;
    }
    char capacity[32];
    snprintf(capacity, sizeof(capacity), "Card: %lu MiB",
        (unsigned long)(s3pro_sd_capacity_bytes / (1024 * 1024)));
    const char* message[] = { capacity, "All card files erased!", "Wallet is unaffected.", "Keep power connected." };
    btn_data_t hdr[] = {
        { .txt = "=", .font = JADE_SYMBOLS_16x16_FONT, .ev_id = BTN_NO },
        { .txt = NULL, .font = GUI_DEFAULT_FONT, .ev_id = GUI_BUTTON_EVENT_NONE },
    };
    btn_data_t footer[] = {
        { .txt = "Cancel", .font = GUI_DEFAULT_FONT, .ev_id = BTN_NO },
        { .txt = "Hold 3s", .font = GUI_DEFAULT_FONT, .ev_id = BTN_SETTINGS_SDCARD_FORMAT_CONFIRM /**/ BTN_IS_CRITICAL },
    };
    gui_activity_t* act = make_show_message_activity(message, 4, "Format microSD", hdr, 2, footer, 2);
    gui_set_activity_initial_selection(footer[0].btn);
    gui_set_current_activity(act);
    // Default is cancel in unattended builds, never automatically approve.
    if (gui_activity_wait_button(act, BTN_NO) != BTN_SETTINGS_SDCARD_FORMAT_CONFIRM
        || !s3pro_sd_prepared) {
        return;
    }
    display_processing_message_activity();
    if (!s3pro_sd_format_raw()) {
        s3pro_sd_prepared = false;
        await_error_3("Format failed", "Card may be incomplete", "Restart with card");
        return;
    }
    sdmmc_card_t* card = s3pro_sd_mount();
    if (!card) {
        return;
    }
    uint64_t total = 0, free_bytes = 0;
    const bool verified = s3pro_sd_space(card, &total, &free_bytes);
    if (s3pro_sd_unmount(card)) {
        if (verified) {
            await_message_3("Format complete", "FAT32 verified", "Power off to remove.");
        } else {
            await_error("FAT32 verification failed");
        }
    }
}

static bool is_sd_multisig_file(const char* path, const char* filename, const size_t len)
{
    (void)path;
    return (len > 4 && !strcasecmp(filename + len - 4, ".txt"))
        || (len > 4 && !strcasecmp(filename + len - 4, ".cfg"));
}

static bool s3pro_sd_normalize_multisig(char* bytes, size_t len, size_t* out_len)
{
    // Normalize UTF-8 BOM, CRLF and trailing line whitespace, reject embedded
    // NUL and non-printable bytes before calling the existing line parser.
    size_t offset = len >= 3 && !memcmp(bytes, "\xef\xbb\xbf", 3) ? 3 : 0;
    size_t written = 0;
    bool valid = true;
    for (; offset < len; ++offset) {
        const unsigned char c = (unsigned char)bytes[offset];
        if (c == '\r' && offset + 1 < len && bytes[offset + 1] == '\n') {
            continue;
        }
        if (c == '\n') {
            while (written && (bytes[written - 1] == ' ' || bytes[written - 1] == '\t')) {
                --written;
            }
        } else if (c != '\t' && (c < 32 || c > 126)) {
            valid = false;
            break;
        }
        bytes[written++] = (char)c;
    }
    while (written && (bytes[written - 1] == ' ' || bytes[written - 1] == '\t')) {
        --written;
    }
    bytes[written] = 0;
    *out_len = written;
    return valid && written != 0;
}

void s3pro_sd_import_multisig(void)
{
    if (!keychain_get()) {
        await_error("Unlock wallet first");
        return;
    }
    sdmmc_card_t* card = s3pro_sd_mount();
    if (!card) {
        return;
    }
    const usbstorage_action_context_t ctx = { .sdcard = true };
    char filename[MAX_FILENAME_SIZE];
    const bool selected = select_file_from_filtered_list("Multisig TXT", &ctx, is_sd_multisig_file,
        filename, sizeof(filename));
    char* bytes = NULL;
    size_t len = selected ? get_file_size(filename) : 0;
    const size_t capacity = len;
    if (selected && len && len <= 8192) {
        bytes = malloc(len + 1);
        if (bytes && s3pro_sd_read_exact(filename, (uint8_t*)bytes, len) != len) {
            wally_bzero(bytes, capacity + 1);
            free(bytes);
            bytes = NULL;
        }
    }
    const bool unmounted = s3pro_sd_unmount(card);
    if (!unmounted || !selected || !bytes) {
        if (bytes) {
            wally_bzero(bytes, capacity + 1);
            free(bytes);
        }
        if (unmounted && selected) {
            await_error("Invalid multisig file");
        }
        return;
    }

    size_t written = 0;
    const bool valid = s3pro_sd_normalize_multisig(bytes, len, &written);
    const char* errmsg = NULL;
    if (!valid || !written || !keychain_get()) {
        await_error("Invalid multisig text");
    } else {
        const int ret = register_multisig_file_sd(bytes, written, &errmsg);
        if (!ret) {
            await_message_3("Multisig registered", "Verify receive address", "against Sparrow.");
        } else if (ret != CBOR_RPC_USER_CANCELLED) {
            await_error(errmsg ? errmsg : "Multisig import failed");
        }
    }
    wally_bzero(bytes, capacity + 1);
    free(bytes);
}
#endif // CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA

#endif // AMALGAMATED_BUILD
