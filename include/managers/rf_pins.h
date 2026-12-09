#ifndef RF_PINS_H
#define RF_PINS_H

/* Runtime pin map for the add-on radios.
 *
 * Most boards wire each radio to fixed GPIOs chosen in Kconfig, and on those
 * boards every function here just returns the Kconfig value.
 *
 * The NM-CYD-C5 is the exception. Its RF hat (NM-RF-HAT) puts every module on
 * the same two lines and powers one module at a time with a DIP switch:
 *
 *   NM_RF_HAT_PIN_B (GPIO 9): CC1101 CSN, nRF24 CSN, PN532 SDA, IR RX, 433 RX
 *   NM_RF_HAT_PIN_A (GPIO 8): CC1101 GDO0, nRF24 CE, PN532 SCL, IR TX, 433 TX
 *
 * The same board can also be hand-wired with one GPIO pair per radio so that
 * everything works at once. The "NM RF Hat" setting picks between the two at
 * runtime, so radio code must ask here for its pins every time it starts and
 * must not cache them across a stop/start. */

#include <stdbool.h>

#include "sdkconfig.h"

#define NM_RF_HAT_PIN_A 8
#define NM_RF_HAT_PIN_B 9

/* True when the NM RF Hat setting is on (always false on other boards). */
bool rf_pins_hat_active(void);

/* Each returns -1 when that radio is not compiled in or the line is unused. */
int rf_pins_nrf24_csn(void);
int rf_pins_nrf24_ce(void);
int rf_pins_subghz_csn(void);
int rf_pins_subghz_gdo0(void);
int rf_pins_subghz_gdo2(void);

#endif /* RF_PINS_H */
