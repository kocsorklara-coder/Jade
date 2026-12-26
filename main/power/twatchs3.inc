// twatchs3 implementation
// twatchs3 has AXP2101
//
#include "power/i2c.inc"
#include <driver/gpio.h>
#include <driver/ledc.h>
#include <sys/time.h>
#include <time.h>
#include "storage.h"
#include "twatch_time_policy.h"

#define AXP2101_ADDR 0x34
static i2c_master_dev_handle_t axp2101 = NULL;

// AXP2101 battery telemetry registers. See XPowersLib AXP2101 register map.
#define AXP2101_REG_STATUS1 0x00
#define AXP2101_REG_STATUS2 0x01
#define AXP2101_REG_ADC_CTRL 0x30
#define AXP2101_REG_BAT_VOLTAGE 0x34
#define AXP2101_REG_BAT_PERCENT 0xA4
#define AXP2101_BAT_PRESENT (1U << 3)
#define AXP2101_ADC_ENABLE ((1U << 0) | (1U << 2) | (1U << 3) | (1U << 4))
#define AXP2101_REG_VBUS_VOLTAGE 0x38
#define AXP2101_REG_SYS_VOLTAGE 0x3A
#define AXP2101_REG_DIE_TEMP 0x3C
#define AXP2101_REG_COMMON_CONFIG 0x10
#define AXP2101_TELEMETRY_TIMEOUT_MS 50

// Telemetry is optional, including during entropy collection.
// Do not hang the wallet if PMU access fails.
static bool axp2101_read_telemetry(const uint8_t reg, uint8_t* data, const size_t len)
{
    if (!axp2101 || !i2c_mutex
        || xSemaphoreTake(i2c_mutex, pdMS_TO_TICKS(AXP2101_TELEMETRY_TIMEOUT_MS)) != pdTRUE) {
        return false;
    }
    const esp_err_t err = i2c_master_transmit_receive(axp2101, &reg, 1, data, len, AXP2101_TELEMETRY_TIMEOUT_MS);
    xSemaphoreGive(i2c_mutex);
    return err == ESP_OK;
}

// Enable battery, VBUS and system-voltage ADC channels, preserving other settings.
// Called during initialisation, before normal users of the PMU run.
static void axp2101_enable_voltage_adc(void)
{
    if (xSemaphoreTake(i2c_mutex, pdMS_TO_TICKS(AXP2101_TELEMETRY_TIMEOUT_MS)) != pdTRUE) {
        return;
    }
    const uint8_t reg = AXP2101_REG_ADC_CTRL;
    uint8_t value = 0;
    if (i2c_master_transmit_receive(axp2101, &reg, 1, &value, 1, AXP2101_TELEMETRY_TIMEOUT_MS) == ESP_OK
        && (value & AXP2101_ADC_ENABLE) != AXP2101_ADC_ENABLE) {
        const uint8_t cmd[] = { reg, value | AXP2101_ADC_ENABLE };
        I2C_LOG_ANY_ERROR(i2c_master_transmit(axp2101, cmd, sizeof(cmd), AXP2101_TELEMETRY_TIMEOUT_MS));
    }
    xSemaphoreGive(i2c_mutex);
}

static bool axp2101_battery_present(void)
{
    uint8_t status = 0;
    return axp2101_read_telemetry(AXP2101_REG_STATUS1, &status, 1) && (status & AXP2101_BAT_PRESENT);
}


// VBUS presence is distinct from battery charging (a full battery can be on USB).
static bool twatch_vbus_present(const uint8_t status1, const uint8_t status2)
{
    // STATUS2 bit 3 is VINDPM (input voltage regulation), not detach.
    // VBUS_GOOD is the PMU's input-supply indication even under charge load.
    (void)status2;
    return (status1 & (1U << 5)) != 0;
}

static bool twatch_read_power_status(twatch_power_info_t* info)
{
    *info = (twatch_power_info_t){ .percent = UINT8_MAX };
    uint8_t status[2];
    if (!axp2101_read_telemetry(AXP2101_REG_STATUS1, status, sizeof(status))) {
        return false;
    }
    info->status_valid = true;
    info->battery_present = (status[0] & AXP2101_BAT_PRESENT) != 0;
    info->usb_present = twatch_vbus_present(status[0], status[1]);
    info->charging = info->battery_present && (status[1] >> 5) == 1;
    if (info->battery_present) {
        uint8_t percent;
        if (axp2101_read_telemetry(AXP2101_REG_BAT_PERCENT, &percent, 1) && percent <= 100) {
            info->percent = percent;
        }
    }
    return true;
}

static uint16_t twatch_read_supply_mv(const uint8_t reg, const uint16_t min, const uint16_t max)
{
    uint8_t data[2];
    if (!axp2101_read_telemetry(reg, data, sizeof(data))) {
        return 0;
    }
    const uint16_t mv = ((uint16_t)(data[0] & 0x3F) << 8) | data[1];
    return mv >= min && mv <= max ? mv : 0;
}

void twatch_get_power_info(twatch_power_info_t* info)
{
    if (!twatch_read_power_status(info)) {
        return;
    }
    if (info->battery_present) {
        info->battery_mv = power_get_vbat();
    }
    if (info->usb_present) {
        info->usb_mv = twatch_read_supply_mv(AXP2101_REG_VBUS_VOLTAGE, 3500, 6000);
    }
    info->system_mv = twatch_read_supply_mv(AXP2101_REG_SYS_VOLTAGE, 2500, 5500);
    uint8_t adc_control, raw_temp[2];
    if (axp2101_read_telemetry(AXP2101_REG_ADC_CTRL, &adc_control, 1)
        && (adc_control & (1U << 4))
        && axp2101_read_telemetry(AXP2101_REG_DIE_TEMP, raw_temp, sizeof(raw_temp))) {
        const int raw = ((raw_temp[0] & 0x3F) << 8) | raw_temp[1];
        // XPowersLib AXP2101 die temperature: 22 + (7274 - raw) / 20 C.
        const int deci_c = 220 + (7274 - raw) / 2;
        if (deci_c >= -400 && deci_c <= 1250) {
            info->pmu_temp_valid = true;
            info->pmu_temp_deci_c = deci_c;
        }
    }
}

// Power-aware automatic mode, not a lux sensor.
static uint8_t twatch_auto_level(const twatch_power_info_t* info, const uint8_t previous)
{
    if (!info->status_valid) {
        return previous >= BACKLIGHT_DIM && previous <= BACKLIGHT_MAX ? previous : BACKLIGHT_MEDIUM;
    }
    if (info->usb_present) {
        // Existing input-current limit is only 100 mA. Prefer charging
        // headroom over maximum brightness, including when USB is connected.
        return BACKLIGHT_MEDIUM;
    }
    if (info->percent > 100) {
        return BACKLIGHT_MEDIUM;
    }
    // Hysteresis prevents flicker near gauge thresholds.
    if (info->percent <= 25 || (previous == BACKLIGHT_DIM && info->percent < 30)) {
        return BACKLIGHT_DIM;
    }
    if (info->percent >= 65 || (previous == BACKLIGHT_BRIGHT && info->percent > 60)) {
        return BACKLIGHT_BRIGHT;
    }
    return BACKLIGHT_MEDIUM;
}

static SemaphoreHandle_t twatch_backlight_mutex;
static bool twatch_pwm_ready;
static bool twatch_pwm_failed;
static uint8_t twatch_backlight_mode;
static uint8_t twatch_applied_level = UINT8_MAX;

// GPIO45, active high, configured by the existing display initialisation.
// Use a dedicated timer/channel, never the display SPI or touch resources.
static void twatch_write_backlight(const uint8_t level)
{
    if (level == twatch_applied_level) {
        return;
    }
    static const uint8_t duty[] = { 0, 32, 64, 112, 175, 255 };
    if (!twatch_pwm_ready && !twatch_pwm_failed) {
        const ledc_timer_config_t timer = {
            .speed_mode = LEDC_LOW_SPEED_MODE,
            .duty_resolution = LEDC_TIMER_8_BIT,
            .timer_num = LEDC_TIMER_2,
            .freq_hz = 5000,
            .clk_cfg = LEDC_AUTO_CLK,
        };
        const ledc_channel_config_t channel = {
            .gpio_num = CONFIG_DISPLAY_PIN_BL,
            .speed_mode = LEDC_LOW_SPEED_MODE,
            .channel = LEDC_CHANNEL_2,
            .intr_type = LEDC_INTR_DISABLE,
            .timer_sel = LEDC_TIMER_2,
            .duty = duty[level],
            .hpoint = 0,
        };
        twatch_pwm_ready = ledc_timer_config(&timer) == ESP_OK && ledc_channel_config(&channel) == ESP_OK;
        twatch_pwm_failed = !twatch_pwm_ready;
    }
    if (twatch_pwm_ready
        && (ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_2, duty[level]) != ESP_OK
            || ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_2) != ESP_OK)) {
        (void)ledc_stop(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_2, 1);
        twatch_pwm_ready = false;
        twatch_pwm_failed = true;
    }
    if (!twatch_pwm_ready) {
        // Fail visibly rather than leave an unreadable black screen.
        if (gpio_reset_pin(CONFIG_DISPLAY_PIN_BL) != ESP_OK
            || gpio_set_direction(CONFIG_DISPLAY_PIN_BL, GPIO_MODE_OUTPUT) != ESP_OK
            || gpio_set_level(CONFIG_DISPLAY_PIN_BL, level != 0) != ESP_OK) {
            return;
        }
    }
    twatch_applied_level = level;
}

void twatch_refresh_auto_brightness(void)
{
    if (!twatch_backlight_mutex || xSemaphoreTake(twatch_backlight_mutex, 0) != pdTRUE) {
        return;
    }
    if (twatch_backlight_mode == TWATCH_BRIGHTNESS_AUTO) {
        twatch_power_info_t info;
        twatch_read_power_status(&info);
        twatch_write_backlight(twatch_auto_level(&info, twatch_applied_level));
    }
    xSemaphoreGive(twatch_backlight_mutex);
}

static void axp2101_init(void)
{
    // initial stuff
    // Set vbus voltage limit to 4.36v
    _power_write_command(axp2101, 0x15, 6);
    vTaskDelay(100 / portTICK_PERIOD_MS);
    // Set input current limit to 100ma.
    _power_write_command(axp2101, 0x16, 0);
    vTaskDelay(100 / portTICK_PERIOD_MS);
    // Existing VOFF setting (not the input-current limit).
    _power_write_command(axp2101, 0x24, 0);
    vTaskDelay(100 / portTICK_PERIOD_MS);

    // FIXME: disable things we do not need
    // TFT backlight
    _power_write_command(axp2101, 0x92, 28);
    vTaskDelay(100 / portTICK_PERIOD_MS);
    _power_write_command(axp2101, 0x93, 28);
    vTaskDelay(100 / portTICK_PERIOD_MS);
    // touch screen driver ALDO3
    _power_write_command(axp2101, 0x94, 28);
    vTaskDelay(100 / portTICK_PERIOD_MS);
    _power_write_command(axp2101, 0x95, 28);
    vTaskDelay(100 / portTICK_PERIOD_MS);
    _power_write_command(axp2101, 0x97, 28);
    vTaskDelay(100 / portTICK_PERIOD_MS);
    _power_write_command(axp2101, 0x80, 1);
    vTaskDelay(100 / portTICK_PERIOD_MS);
    // ALDO4 (bit 3) powers the unused LoRa radio per LilyGo T-Watch S3 rail map.
    // Preserve all other enabled rails, including display, touch and DRV2605.
    _power_write_command(axp2101, 0x90, 1 + 2 + 4 + 32);
    vTaskDelay(100 / portTICK_PERIOD_MS);
    _power_write_command(axp2101, 0x91, 0);
    vTaskDelay(100 / portTICK_PERIOD_MS);

    // FIXME: implement setbit and clearbit
    _power_write_command(axp2101, 0x40, 0);
    vTaskDelay(100 / portTICK_PERIOD_MS);
    _power_write_command(axp2101, 0x41, 0);
    vTaskDelay(100 / portTICK_PERIOD_MS);
    _power_write_command(axp2101, 0x42, 0);
    vTaskDelay(100 / portTICK_PERIOD_MS);
    _power_write_command(axp2101, 0x48, 0);
    vTaskDelay(100 / portTICK_PERIOD_MS);
    _power_write_command(axp2101, 0x49, 0);
    vTaskDelay(100 / portTICK_PERIOD_MS);
    _power_write_command(axp2101, 0x4A, 0);
    vTaskDelay(100 / portTICK_PERIOD_MS);
    _power_write_command(axp2101, 0x61, 2);
    vTaskDelay(100 / portTICK_PERIOD_MS);
    _power_write_command(axp2101, 0x62, 4);
    vTaskDelay(100 / portTICK_PERIOD_MS);
    _power_write_command(axp2101, 0x63, 1);
    vTaskDelay(100 / portTICK_PERIOD_MS);
    // FIXME: clearbit
    _power_write_command(axp2101, 0x64, 4);
    vTaskDelay(100 / portTICK_PERIOD_MS);
    _power_write_command(axp2101, 0x6A, 7);
    vTaskDelay(100 / portTICK_PERIOD_MS);
    // FIXME: implement setbit
}

// The T-Watch S3 DRV2605 shares the AXP2101 I2C bus.
#define TWATCH_DRV2605_ADDR 0x5A
#define TWATCH_HAPTIC_TIMEOUT_MS 20
#define TWATCH_HAPTIC_EFFECT 1 // Strong Click (DRV2605 ROM effect)
static i2c_master_dev_handle_t twatch_drv2605 = NULL;
static bool twatch_haptic_ready = false;
static uint8_t twatch_haptic_level = TWATCH_PREF_HAPTIC_NORMAL;

void twatch_haptic_set_level(uint8_t level)
{
    if (level > TWATCH_PREF_HAPTIC_NORMAL) {
        level = TWATCH_PREF_HAPTIC_NORMAL;
    }
    __atomic_store_n(&twatch_haptic_level, level, __ATOMIC_RELEASE);
}

bool twatch_haptic_available(void)
{
    return __atomic_load_n(&twatch_haptic_ready, __ATOMIC_ACQUIRE);
}

static bool twatch_haptic_write(const uint8_t reg, const uint8_t value)
{
    const uint8_t cmd[] = { reg, value };
    return i2c_master_transmit(twatch_drv2605, cmd, sizeof(cmd), TWATCH_HAPTIC_TIMEOUT_MS) == ESP_OK;
}

static bool twatch_haptic_read(const uint8_t reg, uint8_t* value)
{
    return i2c_master_transmit_receive(twatch_drv2605, &reg, 1, value, 1, TWATCH_HAPTIC_TIMEOUT_MS) == ESP_OK;
}

// Optional peripheral: a missing or unresponsive haptic driver must not prevent boot.
static void twatch_haptic_init(void)
{
    if (xSemaphoreTake(i2c_mutex, pdMS_TO_TICKS(TWATCH_HAPTIC_TIMEOUT_MS)) != pdTRUE) {
        return;
    }

    // Read back BLDO2 configuration before probing the motor driver.
    // Keep the tested bus sequence; these reads do not modify any PMU register.
    uint8_t reg = 0x90;
    uint8_t val = 0;
    (void)i2c_master_transmit_receive(axp2101, &reg, 1, &val, 1, TWATCH_HAPTIC_TIMEOUT_MS);
    reg = 0x97;
    (void)i2c_master_transmit_receive(axp2101, &reg, 1, &val, 1, TWATCH_HAPTIC_TIMEOUT_MS);

    if (_power_i2c_attach_device(TWATCH_DRV2605_ADDR, &twatch_drv2605) != ESP_OK) {
        goto done;
    }
    uint8_t status = 0;
    uint8_t feedback = 0;
    uint8_t control3 = 0;

    if (!twatch_haptic_read(0x00, &status)) {
        goto done;
    }
    if (((status >> 5) != 3 && (status >> 5) != 7) || (status & 0x03)) {
        goto done;
    }

    if (!twatch_haptic_write(0x01, 0x00)) {
        goto done;
    }
    vTaskDelay(pdMS_TO_TICKS(20));
    if (!twatch_haptic_write(0x0C, 0x00)) {
        goto done;
    }

    if (!twatch_haptic_read(0x1A, &feedback)
        || !twatch_haptic_write(0x1A, feedback & 0x7F)
        || !twatch_haptic_read(0x1D, &control3)
        || !twatch_haptic_write(0x1D, control3 | 0x20)
        || !twatch_haptic_write(0x03, 1)) {
        goto done;
    }

    // Do not vibrate at boot before loading the persisted preference.
    if (!twatch_haptic_write(0x04, TWATCH_HAPTIC_EFFECT) || !twatch_haptic_write(0x05, 0)) {
        goto done;
    }
    __atomic_store_n(&twatch_haptic_ready, true, __ATOMIC_RELEASE);

done:
    if (!twatch_haptic_available() && twatch_drv2605) {
        (void)twatch_haptic_write(0x0C, 0);
        (void)i2c_master_bus_rm_device(twatch_drv2605);
        twatch_drv2605 = NULL;
    }
    xSemaphoreGive(i2c_mutex);
}

// Finite ROM effects only. A busy bus or playback drops feedback, never input.
static void twatch_haptic_play(uint8_t normal_effect, uint8_t soft_effect)
{
    const uint8_t level = __atomic_load_n(&twatch_haptic_level, __ATOMIC_ACQUIRE);
    if (!level || !twatch_haptic_available() || xSemaphoreTake(i2c_mutex, 0) != pdTRUE) {
        return;
    }
    uint8_t go;
    if (twatch_haptic_read(0x0C, &go) && !(go & 1U)) {
        if (!twatch_haptic_write(0x04, level == TWATCH_PREF_HAPTIC_SOFT ? soft_effect : normal_effect)
            || !twatch_haptic_write(0x0C, 1)) {
            __atomic_store_n(&twatch_haptic_ready, false, __ATOMIC_RELEASE);
        }
    }
    xSemaphoreGive(i2c_mutex);
}

void twatch_haptic_click(void) { twatch_haptic_play(1, 3); }
void twatch_haptic_confirm(void) { twatch_haptic_play(10, 11); } // accepted held input, not signing result
void twatch_haptic_warning(void) { twatch_haptic_play(50, 51); }

// RTC and sensor share the PMU bus. No extra I2C controller/interrupt or radio.
static i2c_master_dev_handle_t twatch_rtc;
static i2c_master_dev_handle_t twatch_motion;

static bool twatch_read_device(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t* out, size_t count)
{
    if (!dev || !i2c_mutex || xSemaphoreTake(i2c_mutex, pdMS_TO_TICKS(40)) != pdTRUE) {
        return false;
    }
    const bool ok = i2c_master_transmit_receive(dev, &reg, 1, out, count, 40) == ESP_OK;
    xSemaphoreGive(i2c_mutex);
    return ok;
}

static bool twatch_rtc_year_leap(unsigned year)
{
    return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
}

static unsigned twatch_rtc_days(unsigned year, unsigned month)
{
    static const uint8_t days[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    return days[month - 1] + (month == 2 && twatch_rtc_year_leap(year));
}

static bool twatch_bcd_decode(uint8_t bcd, unsigned limit, unsigned* value)
{
    if ((bcd & 0xF) > 9 || (bcd >> 4) > 9) {
        return false;
    }
    *value = (bcd >> 4) * 10U + (bcd & 0xF);
    return *value <= limit;
}

// Validate every calendar field, the oscillator STOP bit, and voltage-low flag.
// PCF8563 century bit is application-defined; we write zero for 2000..2099.
static bool twatch_rtc_decode(const uint8_t fields[7], uint32_t* epoch)
{
    unsigned second, minute, hour, day, month, year;
    if ((fields[0] & 0x80) || (fields[5] & 0x80)
        || !twatch_bcd_decode(fields[0] & 0x7F, 59, &second)
        || !twatch_bcd_decode(fields[1] & 0x7F, 59, &minute)
        || !twatch_bcd_decode(fields[2] & 0x3F, 23, &hour)
        || !twatch_bcd_decode(fields[3] & 0x3F, 31, &day)
        || (fields[4] & 7) > 6
        || !twatch_bcd_decode(fields[5] & 0x1F, 12, &month)
        || !twatch_bcd_decode(fields[6], 99, &year) || !day || !month) {
        return false;
    }
    year += 2000;
    if (day > twatch_rtc_days(year, month)) {
        return false;
    }
    uint64_t days = 0;
    for (unsigned y = 1970; y < year; ++y) {
        days += 365 + twatch_rtc_year_leap(y);
    }
    for (unsigned m = 1; m < month; ++m) {
        days += twatch_rtc_days(year, m);
    }
    days += day - 1;
    const uint64_t value = days * 86400 + hour * 3600 + minute * 60 + second;
    if (value < TWATCH_RTC_MIN_EPOCH || value > TWATCH_RTC_MAX_EPOCH) {
        return false;
    }
    *epoch = (uint32_t)value;
    return true;
}

bool twatch_rtc_read_epoch(uint32_t* epoch)
{
    uint8_t fields[9];
    // Single burst reads control/status and calendar coherently.
    return epoch && twatch_read_device(twatch_rtc, 0x00, fields, sizeof(fields))
        && !(fields[0] & 0x20) && twatch_rtc_decode(&fields[2], epoch);
}

static uint8_t twatch_bcd_encode(unsigned value) { return (uint8_t)(((value / 10) << 4) | (value % 10)); }

bool twatch_rtc_sync_epoch(uint64_t epoch)
{
    if (epoch < TWATCH_RTC_MIN_EPOCH || epoch > TWATCH_RTC_MAX_EPOCH || !twatch_rtc) {
        return false;
    }
    const time_t value = (time_t)epoch;
    struct tm utc;
    if (value < 0 || (uint64_t)value != epoch || !gmtime_r(&value, &utc)
        || !i2c_mutex || xSemaphoreTake(i2c_mutex, pdMS_TO_TICKS(40)) != pdTRUE) {
        return false;
    }
    const uint8_t stop[] = { 0x00, 0x20 }; // stop before changing the calendar
    const uint8_t start[] = { 0x00, 0x00 }; // normal operation, STOP cleared
    const uint8_t calendar[] = { 0x02, twatch_bcd_encode(utc.tm_sec), twatch_bcd_encode(utc.tm_min),
        twatch_bcd_encode(utc.tm_hour), twatch_bcd_encode(utc.tm_mday), (uint8_t)utc.tm_wday,
        twatch_bcd_encode(utc.tm_mon + 1), twatch_bcd_encode(utc.tm_year - 100) };
    const bool wrote = i2c_master_transmit(twatch_rtc, stop, sizeof(stop), 40) == ESP_OK
        && i2c_master_transmit(twatch_rtc, calendar, sizeof(calendar), 40) == ESP_OK
        && i2c_master_transmit(twatch_rtc, start, sizeof(start), 40) == ESP_OK;
    xSemaphoreGive(i2c_mutex);
    uint32_t readback = 0;
    if (wrote && twatch_rtc_read_epoch(&readback) && readback >= epoch && readback - epoch <= 2
        && storage_set_twatch_rtc_sync((uint32_t)epoch)) {
        // Only bootstrap or locally confirmed setting writes the RTC and NVS.
        return true;
    }
    // Preserve the last verified lower bound. If a partial write or failed
    // checkpoint left a plausible calendar, invalidate it by stopping the RTC
    // when the bus still responds. Never resume a partly written calendar.
    if (xSemaphoreTake(i2c_mutex, pdMS_TO_TICKS(40)) == pdTRUE) {
        const esp_err_t stopped = i2c_master_transmit(twatch_rtc, stop, sizeof(stop), 40);
        xSemaphoreGive(i2c_mutex);
        if (stopped != ESP_OK) {
            JADE_LOGW("T-Watch RTC: unable to invalidate failed calendar write");
        }
    }
    return false;
}

bool twatch_time_apply(uint64_t epoch, bool set_rtc)
{
    if (!twatch_time_valid(epoch)) { return false; }
    const time_t value = (time_t)epoch;
    if (value < 0 || (uint64_t)value != epoch) { return false; }
    if (set_rtc && !twatch_rtc_sync_epoch(epoch)) { return false; }
    const struct timeval tv = { .tv_sec = value, .tv_usec = 0 };
    return settimeofday(&tv, NULL) == 0;
}

bool twatch_rtc_restore(void)
{
    const uint32_t last_sync = storage_get_twatch_rtc_sync();
    uint32_t epoch;
    if (!twatch_time_valid(last_sync) || !twatch_rtc_read_epoch(&epoch) || epoch < last_sync) {
        return false;
    }
    const time_t now = time(NULL);
    if (now >= (time_t)TWATCH_RTC_MIN_EPOCH && now <= (time_t)TWATCH_RTC_MAX_EPOCH) {
        return true; // do not step an already valid system clock
    }
    const struct timeval tv = { .tv_sec = (time_t)epoch, .tv_usec = 0 };
    return settimeofday(&tv, NULL) == 0;
}

// Read-only sensor identification. BMA423 needs a manufacturer configuration
// stream for motion features; do not load unreviewed peripheral firmware.
bool twatch_motion_detected_hardware(void)
{
    uint8_t id;
    return twatch_read_device(twatch_motion, 0x00, &id, 1) && id == 0x13;
}

// T-Watch S3: AXP2101 IRQ is GPIO21 (LilyGo hardware pin map).
// AXP2101 IRQ_EN1=0x41, IRQ_STATUS1=0x49, bits 0..3 are PEK only.
// Preserve unrelated IRQ enables and never change power-key shutdown timings.
#define TWATCH_CROWN_IRQ_GPIO GPIO_NUM_21
#define TWATCH_CROWN_IRQ_ENABLE 0x41
#define TWATCH_CROWN_IRQ_STATUS 0x49
static bool twatch_crown_ready;

static void twatch_crown_init(void)
{
    const gpio_config_t cfg = {
        .pin_bit_mask = UINT64_C(1) << TWATCH_CROWN_IRQ_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE
    };
    if (gpio_config(&cfg) != ESP_OK || !i2c_mutex
        || xSemaphoreTake(i2c_mutex, pdMS_TO_TICKS(50)) != pdTRUE) {
        return;
    }
    const uint8_t enreg = TWATCH_CROWN_IRQ_ENABLE;
    uint8_t value = 0, verify = 0;
    if (i2c_master_transmit_receive(axp2101, &enreg, 1, &value, 1, 40) == ESP_OK) {
        const uint8_t clear[] = { TWATCH_CROWN_IRQ_STATUS, TWATCH_CROWN_MASK };
        const uint8_t enable[] = { TWATCH_CROWN_IRQ_ENABLE, value | TWATCH_CROWN_MASK };
        twatch_crown_ready = i2c_master_transmit(axp2101, clear, sizeof(clear), 40) == ESP_OK
            && i2c_master_transmit(axp2101, enable, sizeof(enable), 40) == ESP_OK
            && i2c_master_transmit_receive(axp2101, &enreg, 1, &verify, 1, 40) == ESP_OK
            && (verify & TWATCH_CROWN_MASK) == TWATCH_CROWN_MASK;
    }
    xSemaphoreGive(i2c_mutex);
}

bool twatch_crown_available(void) { return twatch_crown_ready; }

bool twatch_crown_read_events(uint8_t* flags)
{
    JADE_ASSERT(flags);
    *flags = 0;
    if (!twatch_crown_ready) {
        return false;
    }
    // Read latched IRQ only when the physical IRQ line is low. Non-key flags
    // are intentionally not cleared. A stuck/shared-low line remains safe:
    // only the four PEK flags may be returned and each is acknowledged once.
    if (gpio_get_level(TWATCH_CROWN_IRQ_GPIO)) {
        return true;
    }
    if (!i2c_mutex || xSemaphoreTake(i2c_mutex, 0) != pdTRUE) {
        return false;
    }
    const uint8_t addr = TWATCH_CROWN_IRQ_STATUS;
    uint8_t raw = 0;
    bool ok = i2c_master_transmit_receive(axp2101, &addr, 1, &raw, 1, 15) == ESP_OK;
    raw &= TWATCH_CROWN_MASK;
    if (ok && raw) {
        const uint8_t ack[] = { TWATCH_CROWN_IRQ_STATUS, raw };
        ok = i2c_master_transmit(axp2101, ack, sizeof(ack), 15) == ESP_OK;
    }
    xSemaphoreGive(i2c_mutex);
    if (ok) {
        *flags = raw;
    }
    return ok;
}

esp_err_t power_init(void)
{
    I2C_CHECK_RET(_power_i2c_init());
    I2C_CHECK_RET(_power_i2c_attach_device(AXP2101_ADDR, &axp2101));

    axp2101_init();
    axp2101_enable_voltage_adc();
    twatch_crown_init();
    twatch_haptic_init();
    // Optional chips: attach failure must not block wallet startup.
    if (_power_i2c_attach_device(0x51, &twatch_rtc) != ESP_OK) {
        twatch_rtc = NULL;
    }
    if (_power_i2c_attach_device(0x19, &twatch_motion) != ESP_OK) {
        twatch_motion = NULL;
    }
    twatch_backlight_mutex = xSemaphoreCreateMutex();
    // PWM is initialised lazily, after the LCD has configured GPIO45.

    return ESP_OK;
}

void disable_usb_host(void) {}

void enable_usb_host(void) {}

// Only explicit battery-only shutdown is permitted. If USB is present or
// battery/PMU status cannot be established, the caller uses a secure restart.
bool twatch_power_off_available(void)
{
    uint8_t status[2];
    return axp2101_read_telemetry(AXP2101_REG_STATUS1, status, sizeof(status))
        && (status[0] & AXP2101_BAT_PRESENT) && !twatch_vbus_present(status[0], status[1])
        && (status[1] >> 5) != 1;
}

esp_err_t power_shutdown(void)
{
    if (!twatch_power_off_available() || !i2c_mutex
        || xSemaphoreTake(i2c_mutex, pdMS_TO_TICKS(50)) != pdTRUE) {
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t reg = AXP2101_REG_STATUS1, status[2], common = AXP2101_REG_COMMON_CONFIG, value;
    esp_err_t err = ESP_ERR_INVALID_STATE;
    // Recheck VBUS immediately under the bus lock before committing shutdown.
    if (i2c_master_transmit_receive(axp2101, &reg, 1, status, sizeof(status), 50) == ESP_OK
        && (status[0] & AXP2101_BAT_PRESENT) && !twatch_vbus_present(status[0], status[1])
        && (status[1] >> 5) != 1
        && i2c_master_transmit_receive(axp2101, &common, 1, &value, 1, 50) == ESP_OK) {
        const uint8_t cmd[] = { AXP2101_REG_COMMON_CONFIG, value | 1U };
        err = i2c_master_transmit(axp2101, cmd, sizeof(cmd), 50);
    }
    xSemaphoreGive(i2c_mutex);
    return err;
}

esp_err_t power_screen_on(void) { return ESP_OK; }

static esp_err_t twatch_backlight_on_impl(const uint8_t brightness, bool allow_gpio_fallback)
{
    if (!twatch_backlight_mutex) {
        // Preserve the original full-brightness GPIO configuration on allocation failure.
        return ESP_ERR_NO_MEM;
    }
    if (xSemaphoreTake(twatch_backlight_mutex, pdMS_TO_TICKS(350)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    twatch_backlight_mode = brightness >= BACKLIGHT_MIN && brightness <= TWATCH_BRIGHTNESS_AUTO
        ? brightness : BACKLIGHT_MAX;
    if (twatch_backlight_mode == TWATCH_BRIGHTNESS_AUTO) {
        twatch_power_info_t info;
        twatch_read_power_status(&info);
        twatch_write_backlight(twatch_auto_level(&info, twatch_applied_level));
    } else {
        twatch_write_backlight(twatch_backlight_mode);
    }
    const bool adjustable = twatch_pwm_ready;
    const bool visible = twatch_applied_level >= BACKLIGHT_MIN && twatch_applied_level <= BACKLIGHT_MAX;
    xSemaphoreGive(twatch_backlight_mutex);
    return visible && (adjustable || allow_gpio_fallback) ? ESP_OK : ESP_FAIL;
}

esp_err_t power_backlight_on(const uint8_t brightness)
{
    return twatch_backlight_on_impl(brightness, false);
}

esp_err_t twatch_backlight_on_visible(const uint8_t brightness)
{
    return twatch_backlight_on_impl(brightness, true);
}

esp_err_t power_backlight_off(void)
{
    if (!twatch_backlight_mutex) {
        return ESP_ERR_NO_MEM;
    }
    if (xSemaphoreTake(twatch_backlight_mutex, pdMS_TO_TICKS(350)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    twatch_backlight_mode = 0;
    twatch_write_backlight(0);
    const bool off = twatch_applied_level == 0;
    xSemaphoreGive(twatch_backlight_mutex);
    return off ? ESP_OK : ESP_FAIL;
}

esp_err_t power_camera_on(void) { return ESP_OK; }

esp_err_t power_camera_off(void) { return ESP_OK; }

uint16_t power_get_vbat(void)
{
    uint8_t data[2] = { 0 };
    if (!axp2101_battery_present() || !axp2101_read_telemetry(AXP2101_REG_BAT_VOLTAGE, data, sizeof(data))) {
        return 0;
    }
    // AXP2101 battery ADC: 13-bit result in millivolts.
    const uint16_t mv = ((uint16_t)(data[0] & 0x1F) << 8) | data[1];
    return mv >= 2500 && mv <= 4600 ? mv : 0;
}

uint8_t power_get_battery_status(void)
{
    const uint16_t vbat = power_get_vbat();
    if (!vbat) {
        return 0;
    }

    // The Jade API reports 0..5 bars, not a percent.
    uint8_t percent = 0;
    if (axp2101_read_telemetry(AXP2101_REG_BAT_PERCENT, &percent, 1) && percent <= 100) {
        return (percent + 19) / 20;
    }

    // Fall back to the voltage thresholds used by Jade V2 if the gauge is unavailable.
    if (vbat > 4000) {
        return 5;
    } else if (vbat > 3850) {
        return 4;
    } else if (vbat > 3700) {
        return 3;
    } else if (vbat > 3550) {
        return 2;
    } else if (vbat > 3400) {
        return 1;
    }
    return 0;
}

uint16_t power_get_ibat_charge(void) { return 0; }

uint16_t power_get_ibat_discharge(void) { return 0; }

bool power_get_battery_charging(void)
{
    uint8_t status = 0;
    return axp2101_battery_present() && axp2101_read_telemetry(AXP2101_REG_STATUS2, &status, 1)
        && ((status >> 5) == 1);
}

uint16_t power_get_vusb(void)
{
    return usb_is_powered() ? twatch_read_supply_mv(AXP2101_REG_VBUS_VOLTAGE, 3500, 6000) : 0;
}

uint16_t power_get_iusb(void) { return 0; }

// Keep raw ADC resolution for supplemental entropy, without changing ADC configuration.
uint16_t twatch_entropy_pmu_temp_raw(void)
{
    uint8_t control = 0, data[2] = { 0 };
    if (!axp2101_read_telemetry(AXP2101_REG_ADC_CTRL, &control, 1) || !(control & (1U << 4))
        || !axp2101_read_telemetry(AXP2101_REG_DIE_TEMP, data, sizeof(data))) {
        return 0;
    }
    const uint16_t raw = ((uint16_t)(data[0] & 0x3F) << 8) | data[1];
    const int deci_c = 220 + (7274 - (int)raw) / 2;
    return deci_c >= -400 && deci_c <= 1250 ? raw : 0;
}

uint16_t twatch_entropy_system_mv(void)
{
    return twatch_read_supply_mv(AXP2101_REG_SYS_VOLTAGE, 2500, 5500);
}

uint16_t power_get_temp(void)
{
    const uint16_t raw = twatch_entropy_pmu_temp_raw();
    if (!raw) {
        return 0;
    }
    const int deci_c = 220 + (7274 - (int)raw) / 2;
    // Legacy unsigned Celsius interface cannot represent negative temperatures.
    return deci_c > 0 ? (uint16_t)(deci_c / 10) : 0;
}

bool usb_is_powered(void)
{
    uint8_t status[2];
    // Fail closed on PMU read failure. VBUS is power presence, not proof of an
    // authenticated USB data session; preserve Jade's existing disconnect policy.
    return axp2101_read_telemetry(AXP2101_REG_STATUS1, status, sizeof(status))
        && twatch_vbus_present(status[0], status[1]);
}
