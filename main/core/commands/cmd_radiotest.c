// cmd_radiotest.c
// Add-on module wiring self-test: radiotest [cc1101|nrf24|gps|nfc|sd|aht20|all]

#include "core/commands.h"
#include "core/glog.h"
#include "managers/radio_test.h"
#include <stdlib.h>
#include <string.h>

#define RT_BIT(id) (1u << (id))

static void radiotest_print(radio_test_id_t id, const radio_test_result_t *res, void *ctx) {
    int *counts = (int *)ctx;
    /* The hat line is a verdict about the DIP switch, not a module test, so it
     * is printed but kept out of the totals. */
    if (id != RADIO_TEST_HAT && (unsigned)res->status <= RADIO_TEST_SKIP) counts[res->status]++;
    /* One line per test, fixed shape, so a host script can parse the result. */
    glog("RADIOTEST %s %s %s\n", radio_test_name(id), radio_test_status_str(res->status), res->detail);
}

void handle_radiotest_cmd(int argc, char **argv) {
    const char *which = (argc >= 2) ? argv[1] : "all";
    uint32_t want = 0;

    if (strcmp(which, "all") == 0) {
        want = RT_BIT(RADIO_TEST_COUNT) - 1;
    } else if (strcmp(which, "cc1101") == 0 || strcmp(which, "subghz") == 0) {
        want = RT_BIT(RADIO_TEST_CC1101);
    } else if (strcmp(which, "nrf24") == 0) {
        want = RT_BIT(RADIO_TEST_NRF24);
    } else if (strcmp(which, "gps") == 0) {
        want = RT_BIT(RADIO_TEST_GPS_RX) | RT_BIT(RADIO_TEST_GPS_TX);
    } else if (strcmp(which, "nfc") == 0) {
        want = RT_BIT(RADIO_TEST_NFC);
    } else if (strcmp(which, "sd") == 0) {
        want = RT_BIT(RADIO_TEST_SD);
    } else if (strcmp(which, "aht20") == 0) {
        want = RT_BIT(RADIO_TEST_AHT20);
    } else {
        glog("Usage: radiotest [cc1101|nrf24|gps|nfc|sd|aht20|all]\n");
        return;
    }

    /* Heap, not stack: command handlers can run on a small task stack. */
    radio_test_result_t *res = calloc(RADIO_TEST_COUNT, sizeof(*res));
    if (!res) {
        glog("radiotest: out of memory\n");
        return;
    }

    int counts[3] = { 0, 0, 0 };
    glog("Radio test: probing add-on modules (GPS can take a few seconds)\n");
    radio_test_run_set(want, res, radiotest_print, counts);
    glog("RADIOTEST done pass=%d fail=%d skip=%d\n", counts[RADIO_TEST_PASS], counts[RADIO_TEST_FAIL],
         counts[RADIO_TEST_SKIP]);
    free(res);
}
