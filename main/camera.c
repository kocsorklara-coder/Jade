#ifndef AMALGAMATED_BUILD
#include <esp_camera.h>
#include <esp_attr.h>
#if defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA) && defined(CONFIG_CAMERA_AF_SUPPORT)
#include <esp_camera_af.h>
#endif
#include <freertos/idf_additions.h>
#include <string.h>

#include "button_events.h"
#include "camera.h"
#include "idletimer.h"
#include "jade_assert.h"
#include "jade_tasks.h"
#include "power.h"
#include "sensitive.h"
#include "storage.h"
#include "ui.h"
#include "utils/event.h"
#include "utils/malloc_ext.h"

#if defined(CONFIG_DISPLAY_TOUCHSCREEN)
void touchscreen_init(void);
void touchscreen_deinit(void);
#endif

#ifdef CONFIG_DEBUG_MODE
// Debug/testing function to cache an image - the next time the camera is called
// a frame is captured but is ignored/discarded and this image presented instead.
// Call with NULL/0 to remove debug image.
// NOTE: the image is not owned here.
static const uint8_t* debug_image_data = NULL;
void camera_set_debug_image(const uint8_t* data, const size_t len)
{
    JADE_ASSERT(!data == !len);
    JADE_ASSERT(!len || len == CAMERA_IMAGE_WIDTH * CAMERA_IMAGE_HEIGHT);
    debug_image_data = data;
}
#endif

#ifdef CONFIG_HAS_CAMERA
#if defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA)
#define S3PRO_CAMERA_RESTARTS 2
#define S3PRO_CAMERA_FRAME_WAIT_MS 2000
#define S3PRO_TRACE_MAGIC 0x53335035u
// RTC trace contains only numeric checkpoints and a hash of a static source
// filename/line passed by JADE_ASSERT. Never store memory, images or QR data.
static RTC_NOINIT_ATTR volatile uint32_t s3pro_trace_magic;
static RTC_NOINIT_ATTR volatile uint32_t s3pro_trace_stage;
static RTC_NOINIT_ATTR volatile uint32_t s3pro_trace_gui;
static RTC_NOINIT_ATTR volatile uint32_t s3pro_trace_abort_file;
static RTC_NOINIT_ATTR volatile uint32_t s3pro_trace_abort_line;
static RTC_NOINIT_ATTR volatile uint32_t s3pro_trace_lcd_error;
static uint32_t s3pro_prior_stage;
static uint32_t s3pro_prior_gui;
static uint32_t s3pro_prior_abort_file;
static uint32_t s3pro_prior_abort_line;
static uint32_t s3pro_prior_lcd_error;
// Cache only a non-sensitive sensor identifier from a successful interactive session.
static uint32_t s3pro_interactive_model;
const char* s3pro_last_camera_model(void)
{
    switch (__atomic_load_n(&s3pro_interactive_model, __ATOMIC_RELAXED)) {
    case 1: return "GC0308";
    case 2: return "OV5640";
    case 3: return "Other sensor";
    default: return "Not checked";
    }
}

// Sparse read-only sampling, no frame copies or image data retention.
static const char* s3pro_scan_quality_hint(const uint8_t* pixels, size_t width, size_t height)
{
    unsigned sum = 0, count = 0, lo = 255, hi = 0;
    for (size_t y = 8; y < height; y += 16) {
        for (size_t x = 8; x < width; x += 16) {
            const unsigned v = pixels[y * width + x];
            sum += v;
            ++count;
            if (v < lo) {
                lo = v;
            }
            if (v > hi) {
                hi = v;
            }
        }
    }
    if (!count) {
        return "Align QR";
    }
    if (sum / count < 35) {
        return "Low light";
    }
    if (sum / count > 225) {
        return "Too bright";
    }
    return hi - lo < 25 ? "Low contrast" : "Align QR";
}

void s3pro_camera_trace_boot(void)
{
    const bool valid = s3pro_trace_magic == S3PRO_TRACE_MAGIC;
    s3pro_prior_stage = valid && s3pro_trace_stage <= 17 ? s3pro_trace_stage : 0;
    s3pro_prior_gui = valid && s3pro_trace_gui <= 9 ? s3pro_trace_gui : 0;
    s3pro_prior_abort_file = valid ? s3pro_trace_abort_file : 0;
    s3pro_prior_abort_line = valid ? s3pro_trace_abort_line : 0;
    s3pro_prior_lcd_error = valid ? s3pro_trace_lcd_error : 0;
    s3pro_trace_magic = S3PRO_TRACE_MAGIC;
    s3pro_trace_stage = 0;
    s3pro_trace_gui = 0;
    s3pro_trace_abort_file = 0;
    s3pro_trace_abort_line = 0;
    s3pro_trace_lcd_error = 0;
}
uint32_t s3pro_camera_last_stage(void) { return s3pro_prior_stage; }
uint32_t s3pro_gui_last_stage(void) { return s3pro_prior_gui; }
uint32_t s3pro_abort_last_file(void) { return s3pro_prior_abort_file; }
uint32_t s3pro_abort_last_line(void) { return s3pro_prior_abort_line; }
uint32_t s3pro_lcd_last_error(void) { return s3pro_prior_lcd_error; }
void s3pro_gui_trace(uint32_t stage) { s3pro_trace_gui = stage; }
void s3pro_lcd_trace_error(uint32_t error) { s3pro_trace_lcd_error = error; }
void s3pro_trace_abort(const char* file, int line)
{
    // Called only with a static source filename or the literal WRAPPED.
    // Keep the first cause when cleanup encounters another assertion.
    if (!file || s3pro_trace_abort_file) {
        return;
    }
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < 128 && file[i]; ++i) {
        hash = (hash ^ (uint8_t)file[i]) * 16777619u;
    }
    s3pro_trace_abort_line = line > 0 ? (uint32_t)line : 0;
    s3pro_trace_abort_file = hash;
}
#define S3PRO_TRACE(stage) (s3pro_trace_stage = (stage))
bool s3pro_camera_bus_lock(void);
void s3pro_camera_bus_unlock(void);
#ifdef CONFIG_DISPLAY_TOUCH_DIRECT
bool s3pro_touch_pause(void);
#endif
#else
#define S3PRO_TRACE(stage) ((void)0)
#endif
// When the camera is running we ensure the timeout is at least this value
// as we don't want the unit to shut down because of apparent inactivity.
#define CAMERA_MIN_TIMEOUT_SECS 300

// Flag set to false to request the camera task exits its loop cleanly.
static bool camera_task_should_run = false;
// Set once the camera task has finished and returned.
static bool camera_task_running = false;
#if defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA)
bool s3pro_camera_is_active(void) { return __atomic_load_n(&camera_task_running, __ATOMIC_ACQUIRE); }
#endif

// Size of the image as provided by the camera
#define CAMERA_IMAGE_RESOLUTION FRAMESIZE_QVGA
#if (CAMERA_IMAGE_WIDTH != 320) || (CAMERA_IMAGE_HEIGHT != 240)
#error CAMERA_IMAGE_WIDTH/HEIGHT inconsistent with CAMERA_IMAGE_RESOLUTION!
#endif

#define CAM_MIN(a, b) (a < b ? a : b)
#define CAM_MAX(a, b) (a > b ? a : b)

// The image from the camera framebuffer is scaled and cropped to fit the display image
// (Based on Jade screen dimensions and the fact that the image is half the screen.)

// Width and height of camera image aligned to screen orientation
#if defined(CONFIG_CAMERA_ROTATE_90) || (CONFIG_CAMERA_ROTATE_270)
// Camera image height and width directions flipped
#define UI_CAMERA_IMAGE_WIDTH CAMERA_IMAGE_HEIGHT
#define UI_CAMERA_IMAGE_HEIGHT CAMERA_IMAGE_WIDTH
#else
// Height and width directions match
#define UI_CAMERA_IMAGE_WIDTH CAMERA_IMAGE_WIDTH
#define UI_CAMERA_IMAGE_HEIGHT CAMERA_IMAGE_HEIGHT
#endif

// Screen area used to display camera image - full screen on portrait displays,
// where the image is narrower than the screen, otherwise 70% of screen width
#if CONFIG_DISPLAY_HEIGHT > CONFIG_DISPLAY_WIDTH
#define UI_DISPLAY_WIDTH CONFIG_DISPLAY_WIDTH
#else
#define UI_DISPLAY_WIDTH (CONFIG_DISPLAY_WIDTH * 70 / 100) // 70% of screen width
#endif
#define UI_DISPLAY_HEIGHT CONFIG_DISPLAY_HEIGHT

// The scale is chosen as if the image were limited to the central 70% of the
// screen width, so that widening the displayed area on portrait displays does
// not also zoom in.
#define UI_SCALE_REF_WIDTH (CONFIG_DISPLAY_WIDTH * 70 / 100)

// Scale down if image much larger than screen area in both dimensions
// The numerator is fixed at 2, allowing half-integer scaling
#define SCALE_NUMERATOR 2
#define CALC_SCALE_DENOMINATOR(img, ui) CAM_MAX(SCALE_NUMERATOR, (((SCALE_NUMERATOR * img) + (ui / 2)) / ui))
#define SCALE_DENOMINATOR                                                                                              \
    CAM_MIN(CALC_SCALE_DENOMINATOR(UI_CAMERA_IMAGE_WIDTH, UI_SCALE_REF_WIDTH),                                         \
        CALC_SCALE_DENOMINATOR(UI_CAMERA_IMAGE_HEIGHT, UI_DISPLAY_HEIGHT))
#define CAM2UI(x) ((x * SCALE_NUMERATOR) / SCALE_DENOMINATOR)
#define UI2CAM(x) ((x * SCALE_DENOMINATOR) / SCALE_NUMERATOR)

// Dimensions of image to display
#define DISPLAY_IMAGE_WIDTH CAM_MIN(UI_DISPLAY_WIDTH, CAM2UI(UI_CAMERA_IMAGE_WIDTH))
#define DISPLAY_IMAGE_HEIGHT CAM_MIN(UI_DISPLAY_HEIGHT, CAM2UI(UI_CAMERA_IMAGE_HEIGHT))

// Crop central area of camera frame if scaled image still larger
#define XOFFSET CAM_MAX(0, ((UI_CAMERA_IMAGE_WIDTH - UI2CAM(DISPLAY_IMAGE_WIDTH)) / 2))
#define YOFFSET CAM_MAX(0, ((UI_CAMERA_IMAGE_HEIGHT - UI2CAM(DISPLAY_IMAGE_HEIGHT)) / 2))

static inline void copy_pixel(uint8_t dest[DISPLAY_IMAGE_HEIGHT][DISPLAY_IMAGE_WIDTH], const uint16_t destx,
    const uint16_t desty, const uint8_t src[CAMERA_IMAGE_HEIGHT][CAMERA_IMAGE_WIDTH], const uint16_t srcx,
    const uint16_t srcy)
{
#ifdef CONFIG_DEBUG_MODE
    JADE_ASSERT(destx < DISPLAY_IMAGE_WIDTH);
    JADE_ASSERT(desty < DISPLAY_IMAGE_HEIGHT);
    JADE_ASSERT(srcx < CAMERA_IMAGE_WIDTH);
    JADE_ASSERT(srcy < CAMERA_IMAGE_HEIGHT);
#endif

    // For a front-facing camera, write the image from right-to-left, so it 'moves' the way
    // the user would expect, ie. behaves like a mirror.  In the final image any writing would be backwards...
    // NOTE: this is only done here for the image going to the screen - the source data remains as
    // presented by the camera, so in the source frame-buffer (ie. as passed to the processing callback)
    // any writing would be 'correct'.  This is important for text *and QR codes* (and is why we can't use
    // sensor->set_hmirror(i) which would reverse what the hw places in the framebuffer).
#ifdef CONFIG_CAMERA_FRONT_FACING
    dest[desty][(DISPLAY_IMAGE_WIDTH - 1) - destx] = src[srcy][srcx];
#else
    dest[desty][destx] = src[srcy][srcx];
#endif
}

// Loops to copy the camera image
// Avoids any 'ifs' or function calls during the image copy loop
#if defined(CONFIG_CAMERA_ROTATE_90) || defined(CONFIG_CAMERA_ROTATE_270)
static void copy_camera_image_90(
    uint8_t dest[DISPLAY_IMAGE_HEIGHT][DISPLAY_IMAGE_WIDTH], const uint8_t src[CAMERA_IMAGE_HEIGHT][CAMERA_IMAGE_WIDTH])
{
    for (uint16_t desty = 0; desty < DISPLAY_IMAGE_HEIGHT; ++desty) {
        for (uint16_t destx = 0; destx < DISPLAY_IMAGE_WIDTH; ++destx) {
            const uint16_t srcy = (CAMERA_IMAGE_HEIGHT - 1) - XOFFSET - UI2CAM(destx);
            const uint16_t srcx = YOFFSET + UI2CAM(desty);
            copy_pixel(dest, destx, desty, src, srcx, srcy);
        }
    }
}

static void copy_camera_image_270(
    uint8_t dest[DISPLAY_IMAGE_HEIGHT][DISPLAY_IMAGE_WIDTH], const uint8_t src[CAMERA_IMAGE_HEIGHT][CAMERA_IMAGE_WIDTH])
{
    for (uint16_t desty = 0; desty < DISPLAY_IMAGE_HEIGHT; ++desty) {
        for (uint16_t destx = 0; destx < DISPLAY_IMAGE_WIDTH; ++destx) {
            const uint16_t srcy = XOFFSET + UI2CAM(destx);
            const uint16_t srcx = (CAMERA_IMAGE_WIDTH - 1) - YOFFSET - UI2CAM(desty);
            copy_pixel(dest, destx, desty, src, srcx, srcy);
        }
    }
}
#else
static void copy_camera_image_0(
    uint8_t dest[DISPLAY_IMAGE_HEIGHT][DISPLAY_IMAGE_WIDTH], const uint8_t src[CAMERA_IMAGE_HEIGHT][CAMERA_IMAGE_WIDTH])
{
    for (uint16_t desty = 0; desty < DISPLAY_IMAGE_HEIGHT; ++desty) {
        for (uint16_t destx = 0; destx < DISPLAY_IMAGE_WIDTH; ++destx) {
            const uint16_t srcy = YOFFSET + UI2CAM(desty);
            const uint16_t srcx = XOFFSET + UI2CAM(destx);
            copy_pixel(dest, destx, desty, src, srcx, srcy);
        }
    }
}

static void copy_camera_image_180(
    uint8_t dest[DISPLAY_IMAGE_HEIGHT][DISPLAY_IMAGE_WIDTH], const uint8_t src[CAMERA_IMAGE_HEIGHT][CAMERA_IMAGE_WIDTH])
{
    for (uint16_t desty = 0; desty < DISPLAY_IMAGE_HEIGHT; ++desty) {
        for (uint16_t destx = 0; destx < DISPLAY_IMAGE_WIDTH; ++destx) {
            const uint16_t srcy = (CAMERA_IMAGE_HEIGHT - 1) - YOFFSET - UI2CAM(desty);
            const uint16_t srcx = (CAMERA_IMAGE_WIDTH - 1) - XOFFSET - UI2CAM(destx);
            copy_pixel(dest, destx, desty, src, srcx, srcy);
        }
    }
}
#endif

#if defined(CONFIG_CAMERA_ROTATE_90)
#define COPY_CAMERA_IMAGE_STRAIGHT copy_camera_image_90
#define COPY_CAMERA_IMAGE_FLIPPED copy_camera_image_270
#elif defined(CONFIG_CAMERA_ROTATE_180)
#define COPY_CAMERA_IMAGE_STRAIGHT copy_camera_image_180
#define COPY_CAMERA_IMAGE_FLIPPED copy_camera_image_0
#elif defined(CONFIG_CAMERA_ROTATE_270)
#define COPY_CAMERA_IMAGE_STRAIGHT copy_camera_image_270
#define COPY_CAMERA_IMAGE_FLIPPED copy_camera_image_90
#else
#define COPY_CAMERA_IMAGE_STRAIGHT copy_camera_image_0
#define COPY_CAMERA_IMAGE_FLIPPED copy_camera_image_180
#endif

void await_qr_help_activity(const char* url);

gui_activity_t* make_camera_activity(gui_view_node_t** image_node, gui_view_node_t** label_node, bool show_click_btn,
    qr_guide_type_t qr_guide_type, progress_bar_t* progress_bar, bool show_help_btn, gui_view_node_t** light_label_node,
    gui_view_node_t** scan_status_node);

#if defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA)
void s3pro_update_camera_light_icon(gui_view_node_t* node, s3pro_light_status_t status);
#endif

// Camera-task config data
typedef struct {
    // Whether to show a ui or silently collect image data
    const bool show_ui;

    // Text to display on camera screen - only valid if 'show_ui' is set.
    const char* text_label;

    // NOTE: help_url is optional, and only valid if a 'show_ui' is passed
    const char* help_url;

    // NOTE: no click button implies all images are processed
    // NOTE: atm show_click_btn and help_url are mutually exclusive
    bool show_click_button;

    // Whether to show guides for ideal QR code placement
    // NOTE: qr_guide_type is only valid if 'show_ui' is set.
    qr_guide_type_t qr_guide_type;

    // Any progress bar (feedback for multi-frame scanning)
    // NOTE: progress_bar is optional, and only valid if 'show_ui' is set.
    progress_bar_t* progress_bar;

    // Function to call to process captured image
    camera_process_fn_t fn_process;

    // Context info passed to that function
    void* ctx;

    // Output: the camera activity created (if show_ui)
    gui_activity_t* camera_act;
} camera_task_config_t;

// Signal to the caller that we are done, and await our death
static void camera_post_exit_event_and_await_death(void)
{
    // Ensure we have cleaned up sensitive data
    sensitive_assert_empty();

    // Log the task stack HWM so we can estimate ideal stack size
    JADE_LOGI("Camera task complete - task stack HWM: %u free", uxTaskGetStackHighWaterMark(NULL));

    // Post 'camera-exit' event
    esp_event_post(JADE_EVENT, CAMERA_EXIT, NULL, 0, portMAX_DELAY);

    // wait to be killed
    for (;;) {
        vTaskDelay(portMAX_DELAY);
    }
}

static esp_err_t jade_camera_init(const bool interactive)
{
    (void)interactive;
    JADE_LOGI("CAMERA_IMAGE_WIDTH: %u", CAMERA_IMAGE_WIDTH);
    JADE_LOGI("CAMERA_IMAGE_HEIGHT: %u", CAMERA_IMAGE_HEIGHT);
    JADE_LOGI("UI_CAMERA_IMAGE_WIDTH: %u", UI_CAMERA_IMAGE_WIDTH);
    JADE_LOGI("UI_CAMERA_IMAGE_HEIGHT: %u", UI_CAMERA_IMAGE_HEIGHT);
    JADE_LOGI("UI_DISPLAY_WIDTH: %u", UI_DISPLAY_WIDTH);
    JADE_LOGI("UI_DISPLAY_HEIGHT: %u", UI_DISPLAY_HEIGHT);
    JADE_LOGI("DISPLAY_IMAGE_SCALE_FACTOR: %u%%", CAM2UI(100)); // percent
    JADE_LOGI("DISPLAY_IMAGE_WIDTH: %u", DISPLAY_IMAGE_WIDTH);
    JADE_LOGI("DISPLAY_IMAGE_HEIGHT: %u", DISPLAY_IMAGE_HEIGHT);
    JADE_LOGI("XOFFSET: %u", XOFFSET);
    JADE_LOGI("YOFFSET: %u", YOFFSET);

    const esp_err_t ret = power_camera_on();
    if (ret != ESP_OK) {
        JADE_LOGE("Failed to inititialise/power camera on: %u", ret);
    }

    const camera_config_t camera_config = {
#if !defined(CONFIG_ETH_USE_OPENETH) && defined(ESP_PLATFORM)
        .pin_d0 = CONFIG_CAMERA_D0,
        .pin_d1 = CONFIG_CAMERA_D1,
        .pin_d2 = CONFIG_CAMERA_D2,
        .pin_d3 = CONFIG_CAMERA_D3,
        .pin_d4 = CONFIG_CAMERA_D4,
        .pin_d5 = CONFIG_CAMERA_D5,
        .pin_d6 = CONFIG_CAMERA_D6,
        .pin_d7 = CONFIG_CAMERA_D7,
        .pin_xclk = CONFIG_CAMERA_XCLK,
        .pin_pclk = CONFIG_CAMERA_PCLK,
        .pin_vsync = CONFIG_CAMERA_VSYNC,
        .pin_href = CONFIG_CAMERA_HREF,
#if defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA)
        // The SY6970 PMU and OV5640 SCCB share GPIO5/GPIO6 on I2C0.
        // Setting SCCB pins to -1 makes esp-camera reuse that existing bus
        // rather than initializing a separate SCCB bus.
        .pin_sccb_sda = -1,
        .pin_sccb_scl = -1,
        .sccb_i2c_port = 0,
#elif defined(CONFIG_BOARD_TYPE_WS_TOUCH_LCD35)
        // The touch controller, the pmu and the OV5640 SCCB share the same pins,
        // so reuse the bus the touchscreen already owns
        .pin_sccb_sda = -1,
        .pin_sccb_scl = -1,
        .sccb_i2c_port = CONFIG_DISPLAY_TOUCHSCREEN_I2C,
#else
        .pin_sccb_sda = CONFIG_CAMERA_SDA,
        .pin_sccb_scl = CONFIG_CAMERA_SCL,
#endif
        .pin_reset = CONFIG_CAMERA_RESET,
        .pin_pwdn = CONFIG_CAMERA_PWDN,

        .ledc_channel = LEDC_CHANNEL_0,
        .ledc_timer = LEDC_TIMER_0,
        .xclk_freq_hz = CONFIG_CAMERA_XCLK_FREQ,

#if defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA)
        // Avoid continuous two-buffer capture under BLE/display load.
        .fb_count = 1,
        .grab_mode = CAMERA_GRAB_WHEN_EMPTY,
#else
        .fb_count = 2,
        .grab_mode = CAMERA_GRAB_LATEST,
#endif
        .fb_location = CAMERA_FB_IN_PSRAM,
#endif
        .pixel_format = PIXFORMAT_GRAYSCALE,
        .frame_size = CAMERA_IMAGE_RESOLUTION,

        .jpeg_quality = 0
    };
    const esp_err_t err = esp_camera_init(&camera_config);
    JADE_LOGI("Camera init done");
    if (err != ESP_OK) {
        JADE_LOGE("Camera init failed with error 0x%x", err);
        power_camera_off();
        return err;
    }

#if !defined(CONFIG_ETH_USE_OPENETH) && defined(ESP_PLATFORM)
    sensor_t* camera_sensor = esp_camera_sensor_get();
    JADE_ASSERT(camera_sensor);

    camera_sensor_info_t* camera_info = esp_camera_sensor_get_info(&camera_sensor->id);
    JADE_ASSERT(camera_info);
    JADE_ASSERT(camera_info->name);
    JADE_ASSERT(camera_info->model);

    JADE_LOGI("The camera in use is: %s (%u)", camera_info->name, camera_info->model);

    // OV3660 needs a vertical flip for the ESP32 Wrover Cam
    // OV5640 needs vertical flip for T-Display S3 PRO
    if (camera_info->model == CAMERA_OV3660 || camera_info->model == CAMERA_OV5640) {
        JADE_ASSERT(camera_sensor->set_vflip);
        const int vret = camera_sensor->set_vflip(camera_sensor, 1);
        if (vret) {
            JADE_LOGE("Failed to set camera vflip, returned: %d", vret);
        }
    }

    if (camera_info->model == CAMERA_OV5640
#if defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA)
        && interactive
#endif
    ) {
        // Restore Jade upstream's faster OV5640 preset (2.5x the default QVGA
        // system clock). On S3 Pro only use this for interactive QR/preview;
        // the boot-time camera entropy feed retains the previous sensor timing.
        JADE_ASSERT(camera_sensor->set_pll);
        const int pret = camera_sensor->set_pll(camera_sensor, 0, 20, 1, 0, 1, 1, 1, 8);
        if (pret) {
            JADE_LOGE("Failed to set camera pll, returned: %d", pret);
        }
    }
#endif // !defined(CONFIG_ETH_USE_OPENETH) && defined(ESP_PLATFORM)
#if defined(CONFIG_DISPLAY_TOUCHSCREEN) && !defined(CONFIG_BOARD_TYPE_WS_TOUCH_LCD35) \
    && !defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA)
    touchscreen_deinit();
    touchscreen_init();
#endif
    return ESP_OK;
}

// Stop the camera
static void jade_camera_stop(void)
{
    esp_camera_deinit();
#if defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA)
    JADE_ZERO_VERIFY(power_camera_off());
#else
    power_camera_off();
#endif
#if defined(CONFIG_DISPLAY_TOUCHSCREEN) && !defined(CONFIG_BOARD_TYPE_WS_TOUCH_LCD35) \
    && !defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA)
    touchscreen_deinit();
    touchscreen_init();
#endif
}

#if defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA)
static esp_err_t s3pro_camera_open(
    const bool use_touch, const bool interactive, bool* autofocus_allowed, bool* autofocus_started)
{
    *autofocus_started = false;
#ifdef CONFIG_DISPLAY_TOUCH_DIRECT
    if (!s3pro_touch_pause()) {
        if (use_touch) {
            touchscreen_init();
        }
        return ESP_ERR_TIMEOUT;
    }
#endif
    if (!s3pro_camera_bus_lock()) {
#ifdef CONFIG_DISPLAY_TOUCH_DIRECT
        if (use_touch) {
            touchscreen_init();
        }
#endif
        return ESP_ERR_TIMEOUT;
    }
    S3PRO_TRACE(1);
    esp_err_t err = jade_camera_init(interactive);
    if (interactive && err == ESP_OK) {
        sensor_t* sensor = esp_camera_sensor_get();
        const camera_sensor_info_t* info = sensor ? esp_camera_sensor_get_info(&sensor->id) : NULL;
        const uint32_t model = info && info->model == CAMERA_GC0308 ? 1
            : info && info->model == CAMERA_OV5640 ? 2 : 3;
        __atomic_store_n(&s3pro_interactive_model, model, __ATOMIC_RELAXED);
    }
#if defined(CONFIG_CAMERA_AF_SUPPORT)
    // Only interactive sessions may change focus. In particular do not load
    // the AF controller firmware or alter sensor behavior during entropy collection.
    // The existing bus mutex and touch pause cover all SCCB register operations.
    if (err == ESP_OK && interactive && *autofocus_allowed) {
        sensor_t* sensor = esp_camera_sensor_get();
        const camera_sensor_info_t* info = sensor ? esp_camera_sensor_get_info(&sensor->id) : NULL;
        if (info && info->model == CAMERA_OV5640 && esp_camera_af_is_supported(sensor)) {
            const esp_camera_af_config_t af_config = {
                .mode = ESP_CAMERA_AF_MODE_AUTO,
                .timeout_ms = CONFIG_CAMERA_AF_DEFAULT_TIMEOUT_MS,
            };
            // The camera controller handles continuous focusing. Do not poll
            // or wait for focus on each captured frame.
            const esp_err_t af_err = esp_camera_af_init(sensor, &af_config);
            if (af_err != ESP_OK) {
                JADE_LOGW("OV5640 autofocus unavailable: %d; restarting without AF", af_err);
                *autofocus_allowed = false;
                // Reset the sensor after a potentially incomplete AF upload.
                jade_camera_stop();
                err = jade_camera_init(interactive);
            } else {
                *autofocus_started = true;
            }
        }
    }
#else
    (void)autofocus_allowed;
#endif
    S3PRO_TRACE(2);
    s3pro_camera_bus_unlock();
#ifdef CONFIG_DISPLAY_TOUCH_DIRECT
    // Re-enable touch only for interactive scanning, after SCCB setup.
    if (use_touch) {
        touchscreen_init();
    }
#else
    (void)use_touch;
#endif
    return err;
}

static void s3pro_camera_close(void)
{
    // Do not tear down the SCCB device while another task uses the bus.
#ifdef CONFIG_DISPLAY_TOUCH_DIRECT
    JADE_ASSERT(s3pro_touch_pause());
#endif
    JADE_ASSERT(s3pro_camera_bus_lock());
    S3PRO_TRACE(8);
    jade_camera_stop();
    S3PRO_TRACE(9);
    s3pro_camera_bus_unlock();
}

static bool s3pro_frame_valid(const camera_fb_t* fb)
{
    return fb && fb->buf && fb->format == PIXFORMAT_GRAYSCALE
        && fb->width == CAMERA_IMAGE_WIDTH && fb->height == CAMERA_IMAGE_HEIGHT
        && fb->len == CAMERA_IMAGE_WIDTH * CAMERA_IMAGE_HEIGHT;
}
#endif

// Signal the camera task to exit and wait until it has cleared all GUI resources
void camera_stop(void)
{
    __atomic_store_n(&camera_task_should_run, false, __ATOMIC_RELEASE);
    while (__atomic_load_n(&camera_task_running, __ATOMIC_ACQUIRE)) {
        vTaskDelay(10 / portTICK_PERIOD_MS);
    }
}

static inline bool invoke_user_cb_fn(const camera_task_config_t* camera_config, const camera_fb_t* fb)
{
#ifdef CONFIG_DEBUG_MODE
    // If we have a fixed debug image, we call the user callback on that instead of on the actual captured frame.
    // We then return true (to quit the camera task) regardless (no point reprocessing same image).
    if (debug_image_data) {
        if (!camera_config->fn_process(CAMERA_IMAGE_WIDTH, CAMERA_IMAGE_HEIGHT, debug_image_data,
                CAMERA_IMAGE_WIDTH * CAMERA_IMAGE_HEIGHT, camera_config->ctx)) {
            JADE_LOGW("User callback returned false for fixed debug image - exiting camera regardless");
        }
        return true;
    }
#endif
    return camera_config->fn_process(fb->width, fb->height, fb->buf, fb->len, camera_config->ctx);
}

// Task to take picture and pass the image captured to a processing callback
static void jade_camera_task(void* data)
{
    JADE_ASSERT(data);

    JADE_ASSERT(UI2CAM(1000) >= 1000); // UI image should not be larger than camera image
    JADE_ASSERT(XOFFSET >= 0);
    JADE_ASSERT(YOFFSET >= 0);

    typedef void (*copy_camera_image_fn_t)(
        uint8_t[DISPLAY_IMAGE_HEIGHT][DISPLAY_IMAGE_WIDTH], const uint8_t[CAMERA_IMAGE_HEIGHT][CAMERA_IMAGE_WIDTH]);
    // The user may have persisted an extra 180-degree rotation to correct for camera
    // modules which can be physically mounted either way up (eg. on some DIY units).
    // This composes with any flipped display orientation, hence the inequality.
    const bool camera_rotated = storage_get_gui_flags() & GUI_FLAGS_CAMERA_ROTATED;
    copy_camera_image_fn_t copy_camera_image
        = (gui_get_flipped_orientation() != camera_rotated) ? COPY_CAMERA_IMAGE_FLIPPED : COPY_CAMERA_IMAGE_STRAIGHT;

    camera_task_config_t* const camera_config = (camera_task_config_t*)data;
    JADE_ASSERT(camera_config->fn_process);
    if (!camera_config->show_ui) {
        JADE_ASSERT(!camera_config->text_label);
        JADE_ASSERT(!camera_config->show_click_button);
        JADE_ASSERT(!camera_config->help_url);
        JADE_ASSERT(camera_config->qr_guide_type == QR_GUIDE_HIDE);
        JADE_ASSERT(!camera_config->progress_bar);
    }

    // camera_config->ctx is optional
    // camera_config->show_ui indicates whether to show a ui or collect camera data 'silently'
    // camera_config->text_label is optional
    // camera_config->show_click_button indicates we want the user to select the images presented
    // (otherwise all images are presented) to the given callback function ctx.fn_process()
    // camera_config->help_url is optional - if preset a '?' (and help screen) are shown
    // camera_config->qr_guide_type is optional - if set guides for ideal QR placement are shown
    // camera_config->progress_bar is optional, and is for providing feedback for multi-frame scanning
    // NOTE: not valid to have a label, click button, help_url, qr frame or progress bar if no ui shown
    // NOTE: atm show_click_btn and help_url are mutually exclusive

    gui_activity_t* act = NULL;
    gui_view_node_t* image_node = NULL;
    gui_view_node_t* label_node = NULL;
    gui_view_node_t* light_label_node = NULL;
    gui_view_node_t* scan_status_node = NULL;
#if defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA)
    bool light_visible = false;
#endif
    wait_event_data_t* event_data = NULL;

    if (camera_config->show_ui) {
        // Create camera screen
        act = make_camera_activity(&image_node, &label_node, camera_config->show_click_button,
            camera_config->qr_guide_type, camera_config->progress_bar, camera_config->help_url, &light_label_node, &scan_status_node);
        camera_config->camera_act = act;
#if defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA)
        if (light_label_node) {
            light_visible = s3pro_camera_light_external_power();
            gui_s3pro_camera_set_light_visible(light_label_node, light_visible);
        }
#endif
#if defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA) && defined(CONFIG_DISPLAY_TOUCH_DIRECT)
        act->touch_camera_qr = !camera_config->show_click_button;
#endif
        event_data = gui_activity_make_wait_event_data(act);
        JADE_ASSERT(event_data);
        gui_activity_register_event(act, GUI_BUTTON_EVENT, ESP_EVENT_ANY_ID, sync_wait_event_handler, event_data);
        gui_set_current_activity(act);
    }

    // Initialise the camera
    sensitive_init();
    void* image_buffer = NULL;
    Picture pic = {};
    const size_t image_size = sizeof(uint8_t[DISPLAY_IMAGE_HEIGHT][DISPLAY_IMAGE_WIDTH]);
    const char* const label = camera_config->text_label ? camera_config->text_label : "";

    if (camera_config->show_ui) {
        // Update the text label to indicate readiness
        gui_update_text(label_node, label);

        // Image from camera to display on screen.
        // 50% scale down and rotated - still a 20k image buffer.
        // Keep image in spiram but make sure to zero it after use in case it
        // captures potentially sensitive data eg. a valid mnemonic qrcode.
        image_buffer = JADE_MALLOC_PREFER_SPIRAM(image_size);
        SENSITIVE_PUSH(image_buffer, image_size);
        pic.width = DISPLAY_IMAGE_WIDTH;
        pic.height = DISPLAY_IMAGE_HEIGHT;
        pic.bytes_per_pixel = 1;
        pic.data_8 = image_buffer;
    }

    // Loop periodically refreshes screen image from camera, and waits for button event
    bool done = false;
    uint32_t num_captures = 0;
#if defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA)
    const bool use_touch = camera_config->show_ui && !camera_config->show_click_button;
    unsigned restarts = 0;
    s3pro_light_status_t light_status = S3PRO_LIGHT_OFF;
    TickType_t last_light_poll = xTaskGetTickCount();
    bool camera_ready = false;
    bool autofocus_allowed = true;
    TickType_t last_scan_hint = xTaskGetTickCount();
    const char* previous_scan_hint = NULL;
    TickType_t frame_wait_start = xTaskGetTickCount();
#else
    const bool camera_ready = jade_camera_init(camera_config->show_ui) == ESP_OK;
    vTaskDelay(500 / portTICK_PERIOD_MS);
#endif
    while (!done && __atomic_load_n(&camera_task_should_run, __ATOMIC_ACQUIRE)) {
#if defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA)
        // If a QR frame never arrives, Back must still work. Do not consume
        // unrelated approval events; the activity owns only its camera events.
#ifdef CONFIG_DISPLAY_TOUCH_DIRECT
        if (use_touch && gui_s3pro_home_pending()) {
            break;
        }
#endif
        // Poll power at most once per second during a live interactive scan.
        // Do not introduce PMU transactions into silent entropy collection
        // or compete with the sensor's init/AF register programming.
        if (camera_ready && light_label_node
            && xTaskGetTickCount() - last_light_poll >= pdMS_TO_TICKS(1000)) {
            last_light_poll = xTaskGetTickCount();
            const bool powered = s3pro_camera_light_external_power();
            if (!powered && (light_visible || s3pro_camera_light_status() == S3PRO_LIGHT_ON)) {
                s3pro_camera_light_off();
            }
            if (powered != light_visible) {
                light_visible = powered;
                gui_s3pro_camera_set_light_visible(light_label_node, light_visible);
            }
        }
        int32_t pending_event = 0;
        if (!camera_config->show_click_button && event_data
            && sync_wait_event(event_data, NULL, &pending_event, NULL, 1) == ESP_OK) {
#ifdef CONFIG_DISPLAY_TOUCH_DIRECT
            if (pending_event == BTN_S3PRO_TOUCH_HOME) {
                gui_s3pro_request_home();
                break;
            }
#endif
            if (pending_event == BTN_CAMERA_EXIT) {
                break;
            }
            if (pending_event == BTN_S3PRO_CAMERA_LIGHT && camera_ready && light_visible) {
                s3pro_camera_light_toggle();
            }
            if (pending_event == BTN_CAMERA_HELP && camera_config->help_url) {
                s3pro_camera_light_off();
                await_qr_help_activity(camera_config->help_url);
#ifdef CONFIG_DISPLAY_TOUCH_DIRECT
                if (use_touch && gui_s3pro_home_pending()) {
                    break;
                }
#endif
                gui_set_current_activity(act);
            }
        }
        // Refresh only on state changes, including automatic timeout. No
        // additional repaint for each camera frame or calls from the timer task.
        if (light_label_node) {
            const s3pro_light_status_t status = s3pro_camera_light_status();
            if (status != light_status) {
                s3pro_update_camera_light_icon(light_label_node, status);
                light_status = status;
            }
        }
        if (!camera_ready) {
#if defined(CONFIG_CAMERA_AF_SUPPORT)
            if (label_node && autofocus_allowed) {
                gui_update_text(label_node, "Starting...");
            }
#endif
            bool autofocus_started = false;
            const esp_err_t open_err
                = s3pro_camera_open(use_touch, camera_config->show_ui, &autofocus_allowed, &autofocus_started);
#if defined(CONFIG_CAMERA_AF_SUPPORT)
            if (label_node) {
                gui_update_text(label_node, label);
            }
#endif
            if (open_err != ESP_OK) {
                if (restarts++ >= S3PRO_CAMERA_RESTARTS) {
                    break;
                }
                vTaskDelay(pdMS_TO_TICKS(100));
                continue;
            }
            camera_ready = true;
            if (scan_status_node) {
                gui_update_text(scan_status_node, "Align QR");
                previous_scan_hint = "Align QR";
                last_scan_hint = xTaskGetTickCount();
            }
            // AF uploads and starts the OV5640 controller after camera init.
            // That already allows the sensor to settle. Poll for the first
            // complete frame immediately instead of adding another 500 ms.
            // Preserve the original delay on GC0308, silent entropy collection
            // and any AF failure/restart without autofocus.
            if (!autofocus_started) {
                vTaskDelay(pdMS_TO_TICKS(500));
            }
            frame_wait_start = xTaskGetTickCount();
            continue;
        }
        // Poll the driver queue rather than blocking for its four-second timeout.
        // This is the only consumer of camera frames.
        S3PRO_TRACE(3);
        camera_fb_t* fb = NULL;
        if (esp_camera_available_frames()) {
            S3PRO_TRACE(4);
            fb = esp_camera_fb_get();
        } else if (xTaskGetTickCount() - frame_wait_start < pdMS_TO_TICKS(S3PRO_CAMERA_FRAME_WAIT_MS)) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        if (!s3pro_frame_valid(fb)) {
            if (fb) {
                esp_camera_fb_return(fb);
            }
            // Never hand short/invalid frames to the QR parser or entropy mixer.
            // Fully release the stale camera/DMA state before retrying.
            s3pro_camera_light_off();
            s3pro_camera_close();
            camera_ready = false;
            // Do not repeatedly upload AF firmware if frame delivery fails.
            autofocus_allowed = false;
            if (restarts++ >= S3PRO_CAMERA_RESTARTS) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        frame_wait_start = xTaskGetTickCount();
#else
        if (!camera_ready) {
            break;
        }
        camera_fb_t* const fb = esp_camera_fb_get();
        if (!fb) {
            JADE_LOGW("esp_camera_fb_get() failed");
            continue;
        }
#endif
        JADE_ASSERT(fb->format == PIXFORMAT_GRAYSCALE); // 1BPP/GRAYSCALE
        JADE_ASSERT(fb->width == CAMERA_IMAGE_WIDTH);
        JADE_ASSERT(fb->height == CAMERA_IMAGE_HEIGHT);
        if (!__atomic_load_n(&camera_task_should_run, __ATOMIC_ACQUIRE)) {
            esp_camera_fb_return(fb);
            break;
        }
        ++num_captures;

        bool skip_screen_update = false;
        if (!camera_config->show_click_button) {
            // We have no 'click' button (or no gui at all).
            // Run the processing callback on every frame
            S3PRO_TRACE(5);
            done = invoke_user_cb_fn(camera_config, fb);
            if (num_captures == 2) {
                num_captures = 0;
#if !defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA)
                // Skip every second screen update to scan faster on other boards.
                skip_screen_update = true;
#endif
            }
        }

#if defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA)
        if (!done && scan_status_node && xTaskGetTickCount() - last_scan_hint >= pdMS_TO_TICKS(1000)) {
            last_scan_hint = xTaskGetTickCount();
            const char* hint = s3pro_scan_quality_hint(fb->buf, fb->width, fb->height);
            if (!previous_scan_hint || strcmp(previous_scan_hint, hint) != 0) {
                gui_update_text(scan_status_node, hint);
                previous_scan_hint = hint;
            }
        }
#endif
        if (!done && !skip_screen_update && camera_config->show_ui) {
            // We have a gui. Update the image on screen and check for button events.
            // Copy from camera output to screen image
            // (Ensure source image large enough to be scaled down to display image size)
            JADE_ASSERT(fb->len >= UI2CAM(UI2CAM(image_size))); // x and y scaled
            uint8_t(*image_matrix)[DISPLAY_IMAGE_WIDTH] = image_buffer;
            const uint8_t(*fb_matrix)[CAMERA_IMAGE_WIDTH] = (const uint8_t(*)[CAMERA_IMAGE_WIDTH])fb->buf;
            S3PRO_TRACE(6);
#if defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA)
            // GUI renders the same preview buffer asynchronously under gui_mutex.
            // Protect writes with that lock too; otherwise it can read a partially
            // overwritten image. Do not retain the lock while posting GUI jobs.
            S3PRO_TRACE(11);
            gui_s3pro_preview_lock();
            S3PRO_TRACE(12);
            copy_camera_image(image_matrix, fb_matrix);
            gui_s3pro_preview_unlock();
            S3PRO_TRACE(13);
#else
            copy_camera_image(image_matrix, fb_matrix);
#endif
            gui_update_picture(image_node, &pic, false);
            S3PRO_TRACE(14);

            // Ensure showing camera activity/captured image
            if (gui_current_activity() != act) {
                S3PRO_TRACE(15);
                gui_set_current_activity(act);
            }

            // Check for button events
            S3PRO_TRACE(16);
            int32_t ev_id;
            if (sync_wait_event(event_data, NULL, &ev_id, NULL, 10 / portTICK_PERIOD_MS) == ESP_OK) {
                if (ev_id == BTN_CAMERA_CLICK) {
                    // Button clicked - invoke passed processing callback
                    JADE_ASSERT(camera_config->show_click_button);
                    gui_update_text(label_node, "Processing...");
                    done = invoke_user_cb_fn(camera_config, fb);

                    // If not done, will loop and continue to capture images
                    if (!done) {
                        gui_update_text(label_node, label);
                    }
#if defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA)
                } else if (ev_id == BTN_S3PRO_CAMERA_LIGHT && !camera_config->show_click_button && light_visible) {
                    s3pro_camera_light_toggle();
#endif
                } else if (ev_id == BTN_CAMERA_HELP) {
#if defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA)
                    s3pro_camera_light_off();
#endif
                    await_qr_help_activity(camera_config->help_url);
#if defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA) && defined(CONFIG_DISPLAY_TOUCH_DIRECT)
                } else if (ev_id == BTN_S3PRO_TOUCH_HOME) {
                    gui_s3pro_request_home();
                    done = true;
#endif
                } else if (ev_id == BTN_CAMERA_EXIT) {
                    // Done with camera
                    done = true;
                }
            }
            S3PRO_TRACE(17);
        }

        // Release camera output buffer
        S3PRO_TRACE(7);
        esp_camera_fb_return(fb);
#if defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA)
        // The DMA task now runs on core 1, away from the BLE controller.
        // Leave GUI and transport tasks time to run during an interactive scan.
        // Silent entropy collection is unchanged.
        if (camera_config->show_ui && !done) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
#endif
    }

    S3PRO_TRACE(10);
    // Finished with camera - free everything and kill task
    if (camera_config->show_ui) {
        // Null picture under gui_mutex so the GUI task cannot call display_picture()
        // with our stack-allocated 'pic' after this task's stack is freed.
        const bool repaint_parent = false;
        gui_update_picture(image_node, NULL, repaint_parent);
        SENSITIVE_POP(image_buffer);
        free(image_buffer);
    }
#if defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA)
    s3pro_camera_light_off();
    if (camera_ready) {
        s3pro_camera_close();
    }
#else
    if (camera_ready) {
        jade_camera_stop();
    }
#endif
    S3PRO_TRACE(10);
    __atomic_store_n(&camera_task_running, false, __ATOMIC_RELEASE);
    camera_post_exit_event_and_await_death();
}

void jade_camera_process_images(camera_process_fn_t fn, void* ctx, const bool show_ui, const char* text_label,
    const bool show_click_button, const qr_guide_type_t qr_guide_type, const char* help_url,
    progress_bar_t* progress_bar, gui_activity_t** act_out)
{
    JADE_ASSERT(fn);
    // ctx is optional

    // show_ui indicates whether to show a ui or collect camera data 'silently'
    // text_label is optional
    // text_button is optional - indicates we want the user to select the images presented
    // (otherwise all images are presented) to the given callback function ctx.fn_process()
    // show_qr_frame_guide is optional - if set guides for ideal QR placement are shown
    // help_url is optional - if preset a '?' (and help screen) are shown
    // progress_bar is optional, and is for providing feedback for multi-frame scanning
    // act_out is optional - if provided receives the camera activity created (when show_ui is true)
    // NOTE: not valid to have a label, button[label], help_url, qr frame or progress bar if no ui shown
    // NOTE: atm show_click_btn and help_url are mutually exclusive
    if (!show_ui) {
        JADE_ASSERT(!text_label);
        JADE_ASSERT(!show_click_button);
        JADE_ASSERT(!help_url);
        JADE_ASSERT(qr_guide_type == QR_GUIDE_HIDE);
        JADE_ASSERT(!progress_bar);
    }

    // Config for the camera task
    camera_task_config_t camera_config = { .show_ui = show_ui,
        .text_label = text_label,
        .show_click_button = show_click_button,
        .help_url = help_url,
        .qr_guide_type = qr_guide_type,
        .progress_bar = progress_bar,
        .fn_process = fn,
        .ctx = ctx,
        .camera_act = NULL };

    // When running the camera task we set the minimum idle timeout to keep the hw from sleeping too quickly
    // (If the user has set a longer timeout value that is respected)
    idletimer_set_min_timeout_secs(CAMERA_MIN_TIMEOUT_SECS);

    // Run the camera task
#ifdef CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM
    const UBaseType_t mem_caps = MALLOC_CAP_DEFAULT | MALLOC_CAP_SPIRAM;
#else
    const UBaseType_t mem_caps = MALLOC_CAP_DEFAULT | MALLOC_CAP_INTERNAL;
#endif

    const uint32_t stack_size = 16 * 1024;
    // Subscribe before a fast failure can post the completion event.
    esp_event_handler_instance_t exit_handler;
    wait_event_data_t* const exit_data = make_wait_event_data();
    JADE_ZERO_VERIFY(esp_event_handler_instance_register(
        JADE_EVENT, CAMERA_EXIT, sync_wait_event_handler, exit_data, &exit_handler));
    __atomic_store_n(&camera_task_should_run, true, __ATOMIC_RELEASE);
    __atomic_store_n(&camera_task_running, true, __ATOMIC_RELEASE);
    TaskHandle_t camera_task;
    const BaseType_t retval = xTaskCreatePinnedToCoreWithCaps(&jade_camera_task, "jade_camera", stack_size,
        &camera_config, JADE_TASK_PRIO_CAMERA, &camera_task, JADE_CORE_SECONDARY, mem_caps);
    JADE_ASSERT_MSG(
        retval == pdPASS, "Failed to create jade_camera task, xTaskCreatePinnedToCore() returned %d", retval);

    // Await camera exit event
    JADE_ZERO_VERIFY(sync_wait_event(exit_data, NULL, NULL, NULL, 0));
    JADE_ZERO_VERIFY(esp_event_handler_instance_unregister(JADE_EVENT, CAMERA_EXIT, exit_handler));
    free_wait_event_data(exit_data);
    vTaskDeleteWithCaps(camera_task);
#if defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA) && defined(CONFIG_DISPLAY_TOUCH_DIRECT)
    touchscreen_init(); // Resume only after the camera and its SCCB device have stopped.
#endif

    S3PRO_TRACE(0);
    // Remove the minimum idle timeout
    idletimer_set_min_timeout_secs(0);

    // Return the camera activity pointer if caller requested it
    if (act_out) {
        *act_out = camera_config.camera_act;
    }
}

#else // CONFIG_HAS_CAMERA

void jade_camera_process_images(camera_process_fn_t fn, void* ctx, const bool show_ui, const char* text_label,
    const bool show_click_button, const qr_guide_type_t qr_guide_type, const char* help_url,
    progress_bar_t* progress_bar, gui_activity_t** act_out)
{
    JADE_LOGW("No camera supported for this device");
    if (act_out) {
        *act_out = NULL;
    }
    await_error("No camera detected");
}

void camera_stop(void) {}

#endif // CONFIG_HAS_CAMERA
#endif // AMALGAMATED_BUILD
