#ifndef POWER_H_
#define POWER_H_

#include <esp_err.h>
#include <sdkconfig.h>
#include <stdbool.h>
#include <stdint.h>

#define BACKLIGHT_MIN 1
#define BACKLIGHT_DIM 2
#define BACKLIGHT_MEDIUM 3
#define BACKLIGHT_BRIGHT 4
#define BACKLIGHT_MAX 5

esp_err_t power_init(void);
esp_err_t power_shutdown(void);

esp_err_t power_backlight_on(uint8_t brightness);
esp_err_t power_backlight_off(void);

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

#ifdef CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA
#define S3PRO_BRIGHTNESS_AUTO (BACKLIGHT_MAX + 1)
typedef struct {
    uint16_t battery_mv;
    uint16_t system_mv;
    uint16_t usb_mv;
    uint16_t charge_ma;
    uint8_t charge_state;
    bool usb_present;
} s3pro_power_info_t;
void s3pro_power_runtime_ready(void);
void s3pro_auto_brightness_poll(void);
bool s3pro_camera_is_active(void);
typedef enum {
    S3PRO_LIGHT_OFF,
    S3PRO_LIGHT_ON,
    S3PRO_LIGHT_ERROR
} s3pro_light_status_t;
bool s3pro_camera_light_external_power(void);
s3pro_light_status_t s3pro_camera_light_status(void);
void s3pro_camera_light_toggle(void);
void s3pro_camera_light_off(void);
bool s3pro_power_read_info(s3pro_power_info_t* info);
#endif

#endif /* POWER_H_ */
