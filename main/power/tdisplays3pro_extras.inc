// Optional S3 Pro peripherals. No writes to SY6970 charge/current/voltage registers.
// LTR553 and PMU transactions share the existing I2C0 mutex with camera setup.
// Display V1.1 uses 16-step pulse dimming; V1.0 uses PWM (explicit Kconfig).
#include <driver/ledc.h>
#include <esp_rom_sys.h>
#include <esp_timer.h>

#define S3PRO_LTR_ADDR 0x23
#define S3PRO_LTR_TIMEOUT_MS 20
#define S3PRO_LIGHT_GPIO GPIO_NUM_38
// LilyGO factory example warns against continuous HIGH on this LED.
// Use its conservative example duty, 20/255 at 1 kHz, and a hard time limit.
#define S3PRO_LIGHT_DUTY 20
#define S3PRO_LIGHT_TIMEOUT_US (20ULL * 1000000ULL)
#define S3PRO_LIGHT_TIMER LEDC_TIMER_2
#define S3PRO_LIGHT_CHANNEL LEDC_CHANNEL_2
#define S3PRO_BL_TIMER LEDC_TIMER_1
#define S3PRO_BL_CHANNEL LEDC_CHANNEL_1

static SemaphoreHandle_t s3pro_bl_mutex;
static uint8_t s3pro_bl_mode = BACKLIGHT_MAX;
static uint8_t s3pro_bl_current; // zero = off/unknown
static uint8_t s3pro_bl_auto_level = BACKLIGHT_MAX;
static bool s3pro_bl_initialized;
static bool s3pro_runtime_ready;
static i2c_master_dev_handle_t s3pro_ltr;
static bool s3pro_ltr_checked;
static bool s3pro_ltr_available;
static bool s3pro_ltr_active;
static uint8_t s3pro_ltr_candidate;
static uint8_t s3pro_ltr_samples;
static uint8_t s3pro_ltr_errors;
static esp_timer_handle_t s3pro_light_timer;
static bool s3pro_light_ready;
static SemaphoreHandle_t s3pro_light_mutex;
static s3pro_light_status_t s3pro_light_status = S3PRO_LIGHT_OFF;
static int64_t s3pro_light_deadline; // guarded by lamp mutex

static void s3pro_extra_init(void)
{
    // Register the optional device handle before the touch/camera tasks exist,
    // but do not probe it or perform any sensor I/O at boot.
    // No add/remove of I2C devices during live touchscreen polling.
    s3pro_bl_mutex = xSemaphoreCreateMutex();
    s3pro_light_mutex = xSemaphoreCreateMutex();
    if (_power_i2c_attach_device(S3PRO_LTR_ADDR, &s3pro_ltr) != ESP_OK) {
        s3pro_ltr = NULL;
    }
}

void s3pro_power_runtime_ready(void) { __atomic_store_n(&s3pro_runtime_ready, true, __ATOMIC_RELEASE); }

// All display level changes are serialized by s3pro_bl_mutex.
static esp_err_t s3pro_backlight_apply(const uint8_t level)
{
    if (s3pro_bl_initialized && s3pro_bl_current == level) {
        return ESP_OK;
    }
#ifdef CONFIG_S3PRO_BACKLIGHT_PWM
    if (!s3pro_bl_initialized) {
        const ledc_timer_config_t timer = { .speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LEDC_TIMER_8_BIT,
            .timer_num = S3PRO_BL_TIMER, .freq_hz = 5000, .clk_cfg = LEDC_AUTO_CLK };
        const ledc_channel_config_t channel = { .gpio_num = CONFIG_DISPLAY_PIN_BL, .speed_mode = LEDC_LOW_SPEED_MODE,
            .channel = S3PRO_BL_CHANNEL, .timer_sel = S3PRO_BL_TIMER, .duty = 255, .hpoint = 0 };
        esp_err_t err = ledc_timer_config(&timer);
        if (err == ESP_OK) {
            err = ledc_channel_config(&channel);
        }
        if (err != ESP_OK) {
            return err;
        }
        s3pro_bl_initialized = true;
    }
    const uint32_t duty = level ? (uint32_t)level * 255 / BACKLIGHT_MAX : 0;
    const esp_err_t err = ledc_set_duty_and_update(LEDC_LOW_SPEED_MODE, S3PRO_BL_CHANNEL, duty, 0);
    if (err != ESP_OK) {
        return err;
    }
#else
    // V1.1 constant-current driver: reset to a known state, then count pulses
    // down from max. No reliance on a level inherited from LCD init or reset.
    if (!s3pro_bl_initialized) {
        const esp_err_t err = gpio_set_direction(CONFIG_DISPLAY_PIN_BL, GPIO_MODE_OUTPUT);
        if (err != ESP_OK) {
            return err;
        }
    }
    esp_err_t err = gpio_set_level(CONFIG_DISPLAY_PIN_BL, 0);
    if (err != ESP_OK) {
        return err;
    }
    esp_rom_delay_us(3000);
    if (level) {
        // Vendor protocol: rising edge starts at 16, 30us settling then short pulses.
        // Lock interrupts only for the short pulse train, never for the reset delay.
        static portMUX_TYPE pulse_mux = portMUX_INITIALIZER_UNLOCKED;
        static const uint8_t steps[] = { 0, 4, 7, 10, 13, 16 };
        portENTER_CRITICAL(&pulse_mux);
        (void)gpio_set_level(CONFIG_DISPLAY_PIN_BL, 1);
        esp_rom_delay_us(30);
        for (uint8_t i = steps[level]; i < 16; ++i) {
            (void)gpio_set_level(CONFIG_DISPLAY_PIN_BL, 0);
            esp_rom_delay_us(1);
            (void)gpio_set_level(CONFIG_DISPLAY_PIN_BL, 1);
            esp_rom_delay_us(1);
        }
        portEXIT_CRITICAL(&pulse_mux);
    }
    s3pro_bl_initialized = true;
#endif
    s3pro_bl_current = level;
    return ESP_OK;
}

esp_err_t power_backlight_on(const uint8_t brightness)
{
    if (!s3pro_bl_mutex || xSemaphoreTake(s3pro_bl_mutex, pdMS_TO_TICKS(100)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    s3pro_bl_mode = brightness == S3PRO_BRIGHTNESS_AUTO ? brightness
        : (brightness >= BACKLIGHT_MIN && brightness <= BACKLIGHT_MAX ? brightness : BACKLIGHT_MAX);
    const uint8_t level = s3pro_bl_mode == S3PRO_BRIGHTNESS_AUTO ? s3pro_bl_auto_level : s3pro_bl_mode;
    const esp_err_t err = s3pro_backlight_apply(level);
    xSemaphoreGive(s3pro_bl_mutex);
    return err;
}

esp_err_t power_backlight_off(void)
{
    if (!s3pro_bl_mutex || xSemaphoreTake(s3pro_bl_mutex, pdMS_TO_TICKS(100)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    s3pro_bl_mode = 0;
    const esp_err_t err = s3pro_backlight_apply(0);
    xSemaphoreGive(s3pro_bl_mutex);
    return err;
}

// Called with the board I2C mutex held. Probe only once; a missing/unsupported
// sensor is not a wallet error. Only enable ALS, never the proximity IR emitter.
static bool s3pro_ltr_enable_locked(void)
{
    if (!s3pro_ltr_checked) {
        s3pro_ltr_checked = true;
        if (s3pro_ltr) {
            const uint8_t reg = 0x86;
            uint8_t id[2];
            s3pro_ltr_available =
                i2c_master_transmit_receive(s3pro_ltr, &reg, 1, id, sizeof(id), S3PRO_LTR_TIMEOUT_MS) == ESP_OK
                && (id[0] & 0xf0) == 0x90 && id[1] == 0x05;
        }
    }
    if (!s3pro_ltr_available) {
        return false;
    }
    if (!s3pro_ltr_active) {
        // 100 ms integration, 500 ms interval; 1x gain, active ALS.
        const uint8_t rate[] = { 0x85, 0x03 };
        const uint8_t active[] = { 0x80, 0x01 };
        if (i2c_master_transmit(s3pro_ltr, rate, sizeof(rate), S3PRO_LTR_TIMEOUT_MS) != ESP_OK
            || i2c_master_transmit(s3pro_ltr, active, sizeof(active), S3PRO_LTR_TIMEOUT_MS) != ESP_OK) {
            return false;
        }
        s3pro_ltr_active = true;
        // First new-data status is checked on a later poll.
        return false;
    }
    return true;
}

static void s3pro_ltr_standby_locked(void)
{
    if (s3pro_ltr_active) {
        const uint8_t cmd[] = { 0x80, 0x00 };
        if (i2c_master_transmit(s3pro_ltr, cmd, sizeof(cmd), S3PRO_LTR_TIMEOUT_MS) == ESP_OK) {
            s3pro_ltr_active = false;
        }
    }
}

// Approximate lux for the documented gain/integration setting. Using both
// optical channels compensates for IR; never use this as a calibrated meter.
static uint32_t s3pro_ltr_lux(const uint16_t ch0, const uint16_t ch1)
{
    const uint32_t sum = (uint32_t)ch0 + ch1;
    if (!sum) {
        return 0;
    }
    const uint32_t ratio = (100U * ch1) / sum;
    int64_t value = 0;
    if (ratio < 45) {
        value = 17743LL * ch0 + 11059LL * ch1;
    } else if (ratio < 64) {
        value = 42785LL * ch0 - 19548LL * ch1;
    } else if (ratio < 85) {
        value = 5926LL * ch0 + 1185LL * ch1;
    }
    return value > 0 ? (uint32_t)(value / 10000) : 0;
}

static uint8_t s3pro_lux_level(uint32_t lux)
{
    if (lux < 10) { return 1; }
    if (lux < 75) { return 2; }
    if (lux < 300) { return 3; }
    if (lux < 1200) { return 4; }
    return 5;
}

// Run from the existing idle task, no new task/stack.
// Skip all extra bus traffic until secure boot-time entropy collection has
// finished, and throughout camera sessions (including retries).
void s3pro_auto_brightness_poll(void)
{
    if (!__atomic_load_n(&s3pro_runtime_ready, __ATOMIC_ACQUIRE)
        || s3pro_camera_is_active() || !s3pro_bl_mutex
        || xSemaphoreTake(s3pro_bl_mutex, 0) != pdTRUE) {
        return;
    }
    const bool automatic = s3pro_bl_mode == S3PRO_BRIGHTNESS_AUTO;
    xSemaphoreGive(s3pro_bl_mutex);
    if (xSemaphoreTake(i2c_mutex, 0) != pdTRUE) {
        return;
    }
    if (s3pro_camera_is_active()) {
        xSemaphoreGive(i2c_mutex);
        return;
    }
    if (!automatic) {
        s3pro_ltr_standby_locked();
        s3pro_ltr_samples = 0;
        s3pro_ltr_errors = 0;
        xSemaphoreGive(i2c_mutex);
        return;
    }
    bool valid = false;
    uint16_t ch0 = 0, ch1 = 0;
    if (s3pro_ltr_enable_locked()) {
        const uint8_t status_reg = 0x8c;
        const uint8_t data_reg = 0x88;
        uint8_t status = 0, data[4];
        if (i2c_master_transmit_receive(s3pro_ltr, &status_reg, 1, &status, 1, S3PRO_LTR_TIMEOUT_MS) == ESP_OK
            && (status & 0xf4) == 0x04 // valid, new, gain 1x
            && i2c_master_transmit_receive(s3pro_ltr, &data_reg, 1, data, sizeof(data), S3PRO_LTR_TIMEOUT_MS) == ESP_OK) {
            ch1 = (uint16_t)data[0] | ((uint16_t)data[1] << 8);
            ch0 = (uint16_t)data[2] | ((uint16_t)data[3] << 8);
            valid = true;
        }
    }
    xSemaphoreGive(i2c_mutex);
    if (s3pro_camera_is_active()) {
        return;
    }
    if (!valid) {
        s3pro_ltr_samples = 0;
        // A missing/faulty sensor is not darkness. Restore a legible display.
        if (s3pro_ltr_errors < 3) {
            ++s3pro_ltr_errors;
        }
        if (s3pro_ltr_errors >= 3 && xSemaphoreTake(s3pro_bl_mutex, 0) == pdTRUE) {
            if (s3pro_bl_mode == S3PRO_BRIGHTNESS_AUTO && !s3pro_camera_is_active()
                && s3pro_backlight_apply(BACKLIGHT_MAX) == ESP_OK) {
                s3pro_bl_auto_level = BACKLIGHT_MAX;
            }
            xSemaphoreGive(s3pro_bl_mutex);
        }
        return;
    }
    s3pro_ltr_errors = 0;
    // Require two consecutive samples in the same band to prevent flicker.
    const uint8_t level = s3pro_lux_level(s3pro_ltr_lux(ch0, ch1));
    if (level != s3pro_ltr_candidate) {
        s3pro_ltr_candidate = level;
        s3pro_ltr_samples = 1;
        return;
    }
    if (s3pro_ltr_samples < 2) {
        ++s3pro_ltr_samples;
    }
    if (s3pro_ltr_samples >= 2 && xSemaphoreTake(s3pro_bl_mutex, 0) == pdTRUE) {
        if (s3pro_bl_mode == S3PRO_BRIGHTNESS_AUTO && !s3pro_camera_is_active()) {
            if (s3pro_backlight_apply(level) == ESP_OK) {
                s3pro_bl_auto_level = level;
            }
        }
        xSemaphoreGive(s3pro_bl_mutex);
    }
}

// The camera lamp is wired to VBUS, not the battery. Read only the
// existing PMU status flags; never enable OTG or modify charging.
bool s3pro_camera_light_external_power(void)
{
    if (!i2c_mutex || xSemaphoreTake(i2c_mutex, pdMS_TO_TICKS(20)) != pdTRUE) {
        return false;
    }
    uint8_t status = 0;
    const bool ok = sy6970_read_register(SY6970_REG_SYSTEM_STATUS, &status) == ESP_OK;
    xSemaphoreGive(i2c_mutex);
    const uint8_t source = (status & SY6970_VBUS_STATUS_MASK) >> SY6970_VBUS_STATUS_SHIFT;
    // PG_STAT (bit 2) and the input source share REG0B: one read is enough.
    // Fail closed on errors, and never treat OTG as external power.
    const bool power_good = (status & 0x04) != 0;
    return ok && power_good && source != SY6970_VBUS_STATUS_NONE && source != SY6970_VBUS_STATUS_OTG;
}

s3pro_light_status_t s3pro_camera_light_status(void)
{
    return __atomic_load_n(&s3pro_light_status, __ATOMIC_ACQUIRE);
}

static void s3pro_light_set_status(s3pro_light_status_t status)
{
    __atomic_store_n(&s3pro_light_status, status, __ATOMIC_RELEASE);
}

// LEDC set_duty_and_update requires the fade service in IDF 5.5.5.
// We need no fade or additional ISR. Serialize the ordinary two-call PWM
// interface with our dedicated channel mutex, including timer-driven shutoff.
static esp_err_t s3pro_light_pwm(uint32_t duty)
{
    esp_err_t err = ledc_set_duty(LEDC_LOW_SPEED_MODE, S3PRO_LIGHT_CHANNEL, duty);
    if (err == ESP_OK) {
        err = ledc_update_duty(LEDC_LOW_SPEED_MODE, S3PRO_LIGHT_CHANNEL);
    }
    return err;
}

static void s3pro_light_dark_gpio(void)
{
    (void)gpio_reset_pin(S3PRO_LIGHT_GPIO);
    (void)gpio_set_direction(S3PRO_LIGHT_GPIO, GPIO_MODE_OUTPUT);
    (void)gpio_set_level(S3PRO_LIGHT_GPIO, 0);
}

static void s3pro_light_off_locked(void)
{
    s3pro_light_deadline = 0;
    (void)esp_timer_stop(s3pro_light_timer);
    const esp_err_t err = s3pro_light_pwm(0);
    if (err != ESP_OK) {
        // Fail dark even if a normal duty update fails.
        if (ledc_stop(LEDC_LOW_SPEED_MODE, S3PRO_LIGHT_CHANNEL, 0) != ESP_OK) {
            s3pro_light_dark_gpio();
            s3pro_light_ready = false;
        }
    }
    s3pro_light_set_status(err == ESP_OK ? S3PRO_LIGHT_OFF : S3PRO_LIGHT_ERROR);
}

static void s3pro_light_timeout(void* unused)
{
    (void)unused;
    if (xSemaphoreTake(s3pro_light_mutex, portMAX_DELAY) == pdTRUE) {
        // Ignore an already-dispatched callback from an older on/off cycle.
        if (s3pro_light_deadline && esp_timer_get_time() >= s3pro_light_deadline) {
            s3pro_light_off_locked();
        }
        xSemaphoreGive(s3pro_light_mutex);
    }
}

// Optional lamp, initialized only on the first explicit user request.
static bool s3pro_light_init(void)
{
    if (s3pro_light_ready) {
        return true;
    }
    const ledc_timer_config_t timer = { .speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LEDC_TIMER_8_BIT,
        .timer_num = S3PRO_LIGHT_TIMER, .freq_hz = 1000, .clk_cfg = LEDC_AUTO_CLK };
    const ledc_channel_config_t channel = { .gpio_num = S3PRO_LIGHT_GPIO, .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = S3PRO_LIGHT_CHANNEL, .timer_sel = S3PRO_LIGHT_TIMER, .duty = 0, .hpoint = 0 };
    const esp_timer_create_args_t args = { .callback = s3pro_light_timeout, .name = "qr-lamp" };
    if (ledc_timer_config(&timer) != ESP_OK || ledc_channel_config(&channel) != ESP_OK
        || (!s3pro_light_timer && esp_timer_create(&args, &s3pro_light_timer) != ESP_OK)) {
        s3pro_light_dark_gpio();
        return false;
    }
    s3pro_light_ready = true;
    return true;
}

void s3pro_camera_light_off(void)
{
    if (s3pro_light_mutex && xSemaphoreTake(s3pro_light_mutex, portMAX_DELAY) == pdTRUE) {
        if (s3pro_light_ready) {
            s3pro_light_off_locked();
        }
        xSemaphoreGive(s3pro_light_mutex);
    }
}

void s3pro_camera_light_toggle(void)
{
    // Reject even stale queued touch/physical-button events after unplug.
    if (!s3pro_camera_light_external_power()) {
        s3pro_camera_light_off();
        return;
    }
    if (!s3pro_light_mutex || xSemaphoreTake(s3pro_light_mutex, portMAX_DELAY) != pdTRUE) {
        s3pro_light_set_status(S3PRO_LIGHT_ERROR);
        return;
    }
    if (!s3pro_light_init()) {
        s3pro_light_set_status(S3PRO_LIGHT_ERROR);
    } else if (s3pro_camera_light_status() == S3PRO_LIGHT_ON) {
        s3pro_light_off_locked();
    } else {
        // Arm an independent timer BEFORE energising the LED.
        (void)esp_timer_stop(s3pro_light_timer);
        s3pro_light_deadline = esp_timer_get_time() + S3PRO_LIGHT_TIMEOUT_US;
        if (esp_timer_start_once(s3pro_light_timer, S3PRO_LIGHT_TIMEOUT_US) == ESP_OK
            && s3pro_light_pwm(S3PRO_LIGHT_DUTY) == ESP_OK) {
            s3pro_light_set_status(S3PRO_LIGHT_ON);
        } else {
            s3pro_light_off_locked();
            s3pro_light_set_status(S3PRO_LIGHT_ERROR);
        }
    }
    xSemaphoreGive(s3pro_light_mutex);
}

// Read-only snapshot for an explicitly opened device-info screen.
// Do not change the generic power_get_* functions used by the RNG; the
// SY6970 cannot report discharge current, true USB input current or degrees C.
bool s3pro_power_read_info(s3pro_power_info_t* info)
{
    if (!info || xSemaphoreTake(i2c_mutex, pdMS_TO_TICKS(100)) != pdTRUE) {
        return false;
    }
    uint8_t status = 0, battery_sys[2], bus_charge[2];
    const bool ok = sy6970_read_register(SY6970_REG_SYSTEM_STATUS, &status) == ESP_OK
        && _power_master_read_slave(sy6970, 0x0e, battery_sys, sizeof(battery_sys)) == ESP_OK
        && _power_master_read_slave(sy6970, 0x11, bus_charge, sizeof(bus_charge)) == ESP_OK;
    xSemaphoreGive(i2c_mutex);
    if (!ok) {
        return false;
    }
    const uint8_t bus_status = (status & SY6970_VBUS_STATUS_MASK) >> SY6970_VBUS_STATUS_SHIFT;
    *info = (s3pro_power_info_t){
        .battery_mv = 2304 + (battery_sys[0] & 0x7f) * 20,
        .system_mv = 2304 + (battery_sys[1] & 0x7f) * 20,
        .usb_present = (bus_charge[0] & 0x80) && bus_status != SY6970_VBUS_STATUS_NONE && bus_status != SY6970_VBUS_STATUS_OTG,
        .charge_ma = (bus_charge[1] & 0x7f) * 50,
        .charge_state = (status & SY6970_CHARGE_STATUS_MASK) >> SY6970_CHARGE_STATUS_SHIFT
    };
    info->usb_mv = info->usb_present ? 2600 + (bus_charge[0] & 0x7f) * 100 : 0;
    return true;
}

static void s3pro_extra_shutdown(void)
{
    s3pro_camera_light_off();
    (void)power_backlight_off();
    if (xSemaphoreTake(i2c_mutex, 0) == pdTRUE) {
        s3pro_ltr_standby_locked();
        xSemaphoreGive(i2c_mutex);
    }
}
