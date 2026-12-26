#ifndef POWER_H_
#define POWER_H_

#include <esp_err.h>
#include <stdbool.h>
#include <stdint.h>

#define BACKLIGHT_MIN 1
#define BACKLIGHT_DIM 2
#define BACKLIGHT_MEDIUM 3
#define BACKLIGHT_BRIGHT 4
#define BACKLIGHT_MAX 5

#ifdef CONFIG_BOARD_TYPE_TTGO_TWATCHS3
#define TWATCH_BRIGHTNESS_AUTO (BACKLIGHT_MAX + 1)

typedef struct {
    bool status_valid;
    bool battery_present;
    bool usb_present;
    bool charging;
    uint8_t percent; // UINT8_MAX if unavailable
    uint16_t battery_mv;
    uint16_t usb_mv;
    uint16_t system_mv;
    bool pmu_temp_valid;
    int16_t pmu_temp_deci_c; // PMU silicon temperature, not body/battery temperature
} twatch_power_info_t;

void twatch_get_power_info(twatch_power_info_t* info);
// Optional raw ADC samples for RNG mixing; zero means unavailable.
uint16_t twatch_entropy_pmu_temp_raw(void);
uint16_t twatch_entropy_system_mv(void);
void twatch_refresh_auto_brightness(void);
void twatch_haptic_set_level(uint8_t level);
void twatch_haptic_click(void);
void twatch_haptic_confirm(void);
void twatch_haptic_warning(void);
bool twatch_haptic_available(void);
bool twatch_rtc_read_epoch(uint32_t* epoch);
bool twatch_rtc_restore(void);
bool twatch_rtc_sync_epoch(uint64_t epoch);
bool twatch_time_apply(uint64_t epoch, bool set_rtc);
bool twatch_motion_detected_hardware(void);
bool twatch_power_off_available(void);
#define TWATCH_CROWN_RELEASE 0x01U
#define TWATCH_CROWN_DOWN 0x02U
#define TWATCH_CROWN_LONG 0x04U
#define TWATCH_CROWN_SHORT 0x08U
#define TWATCH_CROWN_MASK 0x0FU
bool twatch_crown_available(void);
bool twatch_crown_read_events(uint8_t* flags);
#endif

esp_err_t power_init(void);
esp_err_t power_shutdown(void);

esp_err_t power_backlight_on(uint8_t brightness);
esp_err_t power_backlight_off(void);
#ifdef CONFIG_BOARD_TYPE_TTGO_TWATCHS3
// A wake must succeed even if PWM is unavailable but the GPIO fallback works.
esp_err_t twatch_backlight_on_visible(uint8_t brightness);
#endif

esp_err_t power_screen_on(void);

esp_err_t power_camera_on(void);
esp_err_t power_camera_off(void);

uint16_t power_get_vbat(void);
uint8_t power_get_battery_status(void);
bool power_get_battery_charging(void);
uint16_t power_get_ibat_charge(void);
uint16_t power_get_ibat_discharge(void);
uint16_t power_get_vusb(void);
uint16_t power_get_iusb(void);
uint16_t power_get_temp(void);

bool usb_is_powered(void);

#ifdef CONFIG_IDF_TARGET_ESP32S3
void enable_usb_host(void);
void disable_usb_host(void);
#endif

#endif /* POWER_H_ */
