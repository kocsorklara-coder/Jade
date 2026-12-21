#ifndef IDLETIMER_H_
#define IDLETIMER_H_

#include <sdkconfig.h>
#include <stdbool.h>
#include <stdint.h>

void idletimer_init(void);
void idletimer_set_min_timeout_secs(uint16_t min_timeout_secs);
bool idletimer_register_activity(bool is_ui);
#ifdef CONFIG_BOARD_TYPE_TTGO_TWATCHS3
void idletimer_twatch_set_watch_mode(bool active, uint8_t display_policy);
// Called from the visible clock dashboard once per second. True when the
// backlight is off, so battery telemetry may be deferred until wake.
bool idletimer_twatch_watch_tick(void);
#endif

#endif /* IDLETIMER_H_ */
