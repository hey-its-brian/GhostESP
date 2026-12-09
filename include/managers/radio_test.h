#ifndef RADIO_TEST_H
#define RADIO_TEST_H

#include <stdbool.h>
#include <stdint.h>

/* Hardware self-test for the add-on modules (CC1101, nRF24L01, GPS, PN532, SD).
 * Each probe is standalone: it never touches the radio managers' state and
 * refuses to run while the matching manager is active. */

typedef enum {
    RADIO_TEST_CC1101 = 0,
    RADIO_TEST_NRF24,
    RADIO_TEST_NFC,
    RADIO_TEST_HAT, /* NM RF hat: which module the DIP switch has selected */
    RADIO_TEST_GPS_RX,
    RADIO_TEST_GPS_TX,
    RADIO_TEST_AHT20,
    RADIO_TEST_SD,
    RADIO_TEST_COUNT
} radio_test_id_t;

typedef enum {
    RADIO_TEST_PASS = 0,
    RADIO_TEST_FAIL,
    RADIO_TEST_SKIP
} radio_test_status_t;

#define RADIO_TEST_DETAIL_MAX 160

typedef struct {
    radio_test_status_t status;
    char detail[RADIO_TEST_DETAIL_MAX]; /* always includes the GPIOs used */
} radio_test_result_t;

/* Machine name used on the console: cc1101, nrf24, nfc, hat, gps_rx, gps_tx,
 * aht20, sd. */
const char *radio_test_name(radio_test_id_t id);
/* Short human label for the on-device screen. */
const char *radio_test_label(radio_test_id_t id);
const char *radio_test_status_str(radio_test_status_t status);

/* Runs one probe synchronously (GPS can take about 3 s). Safe to call from any
 * task except the LVGL task, which it would stall. */
void radio_test_run(radio_test_id_t id, radio_test_result_t *out);

typedef void (*radio_test_cb_t)(radio_test_id_t id, const radio_test_result_t *res, void *ctx);

/* Runs every test whose bit (1u << id) is set in want_mask, in enum order, and
 * calls cb as each result becomes final. results must hold RADIO_TEST_COUNT
 * entries. Returns the mask of entries that were filled in.
 *
 * Prefer this over radio_test_run: in NM RF hat mode cc1101, nrf24 and nfc
 * share two GPIOs with one module powered, so they are probed as a group, the
 * silent ones become SKIP, and a "hat" result names the selected module.
 *
 * Only one run may be active at a time (screen or console): a second caller
 * gets every requested test back as SKIP "busy". */
uint32_t radio_test_run_set(uint32_t want_mask, radio_test_result_t *results, radio_test_cb_t cb, void *ctx);

#endif /* RADIO_TEST_H */
