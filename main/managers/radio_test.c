// radio_test.c
// Standalone wiring self-test for the add-on modules. Probes talk to the chips
// directly so a miswire can be diagnosed without starting the real managers.

#include "managers/radio_test.h"
#include "sdkconfig.h"

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "driver/uart.h"
#include "esp_err.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "soc/soc_caps.h"

#include "driver/i2c_master.h"
#include "managers/nrf24_remote_manager.h"
#include "managers/rf_pins.h"
#include "managers/sd_card_manager.h"
#include "managers/subghz_remote_manager.h"

#ifdef CONFIG_HAS_GPS
#include "core/uart_share.h"
#include "managers/gps_manager.h"
#include "managers/settings_manager.h"
#endif

#ifdef CONFIG_NFC_PN532
#include "pn532.h"
#include "pn532_driver.h"
#include "pn532_driver_i2c.h"
#endif
#if defined(CONFIG_WITH_SCREEN) && defined(CONFIG_HAS_NFC)
#include "managers/display_manager.h"
#include "managers/views/nfc_view.h"
#endif

#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Slow enough to survive jumper wires; the probes only move a few bytes. */
#define RT_SPI_CLOCK_HZ 1000000

static const char *const s_names[RADIO_TEST_COUNT] = {
    "cc1101", "nrf24", "nfc", "hat", "gps_rx", "gps_tx", "aht20", "sd",
};
static const char *const s_labels[RADIO_TEST_COUNT] = {
    "CC1101", "nRF24", "NFC", "RF hat", "GPS RX", "GPS TX", "AHT20", "SD card",
};

/* Detail lines are best-effort text: a long one is simply cut short. Going
 * through vsnprintf keeps that intentional truncation out of the compiler's
 * -Wformat-truncation analysis, which the build treats as an error. */
static void rt_snprintf(char *dst, size_t len, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void rt_snprintf(char *dst, size_t len, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(dst, len, fmt, ap);
    va_end(ap);
}

const char *radio_test_name(radio_test_id_t id) {
    return ((unsigned)id < RADIO_TEST_COUNT) ? s_names[id] : "?";
}

const char *radio_test_label(radio_test_id_t id) {
    return ((unsigned)id < RADIO_TEST_COUNT) ? s_labels[id] : "?";
}

const char *radio_test_status_str(radio_test_status_t status) {
    switch (status) {
    case RADIO_TEST_PASS: return "PASS";
    case RADIO_TEST_FAIL: return "FAIL";
    default: return "SKIP";
    }
}

/* The NFC app owns the PN532 driver and its I2C lines while it is open. */
static bool rt_nfc_app_open(void) {
#if defined(CONFIG_WITH_SCREEN) && defined(CONFIG_HAS_NFC)
    return display_manager_get_current_view() == &nfc_view;
#else
    return false;
#endif
}

/* On the RF hat the two lines are shared by every module, so a probe must
 * hand them back as plain inputs before the next probe drives them. */
static void rt_release_pin(int pin) {
    if (pin >= 0) gpio_reset_pin((gpio_num_t)pin);
}

/* I2C lines for the PN532 (and the on-board AHT20, which shares them). */
static bool rt_i2c_pins(int *sda, int *scl) {
    if (rf_pins_hat_active()) {
        *sda = NM_RF_HAT_PIN_B;
        *scl = NM_RF_HAT_PIN_A;
        return true;
    }
#if defined(CONFIG_NFC_SDA_PIN) && defined(CONFIG_NFC_SCL_PIN)
    *sda = CONFIG_NFC_SDA_PIN;
    *scl = CONFIG_NFC_SCL_PIN;
    return (*sda >= 0 && *scl >= 0);
#else
    *sda = -1;
    *scl = -1;
    return false;
#endif
}

#if defined(CONFIG_HAS_SUBGHZ) || defined(CONFIG_HAS_NRF24)

typedef struct {
    spi_device_handle_t dev;
    int csn;
    int miso;
    int host_num; /* 2 or 3, for the report */
} rt_spi_t;

/* Same mapping as the radio managers: SPI3_HOST is an enum member, not a
 * macro, so ask the SoC how many general-purpose hosts exist. */
static spi_host_device_t rt_spi_host(int cfg_host) {
#if SOC_SPI_PERIPH_NUM > 2
    return (cfg_host == 2) ? SPI2_HOST : SPI3_HOST;
#else
    (void)cfg_host;
    return SPI2_HOST;
#endif
}

static void rt_pin_out(int pin, int level) {
    if (pin < 0) return;
    /* Latch the level first so the pin never glitches the wrong way. */
    gpio_set_level((gpio_num_t)pin, level);
    gpio_config_t cfg = {
        .pin_bit_mask = (1ULL << pin),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&cfg);
    gpio_set_level((gpio_num_t)pin, level);
}

/* A radio whose CSN floats can answer on the shared MISO and corrupt the
 * other probe, so park every idle radio before talking to one of them. Not on
 * the hat: there the radios share one CSN line and only one is powered. */
static void rt_park_idle_radios(void) {
    if (rf_pins_hat_active()) return;
#ifdef CONFIG_HAS_SUBGHZ
    if (!subghz_remote_manager_is_running()) {
        rt_pin_out(rf_pins_subghz_csn(), 1);
    }
#endif
#ifdef CONFIG_HAS_NRF24
    if (!nrf24_remote_manager_is_running()) {
        rt_pin_out(rf_pins_nrf24_csn(), 1);
        rt_pin_out(rf_pins_nrf24_ce(), 0);
    }
#endif
}

static esp_err_t rt_spi_open(rt_spi_t *s, int cfg_host, int mosi, int miso, int sck, int csn) {
    spi_host_device_t host = rt_spi_host(cfg_host);
    s->dev = NULL;
    s->csn = csn;
    s->miso = miso;
    s->host_num = (host == SPI2_HOST) ? 2 : 3;

    /* The bus normally exists already (display, SD). INVALID_STATE means
     * exactly that. If this call did create it, it is left in place: the bus
     * is never freed from here because other drivers may have joined it. */
    spi_bus_config_t bus_cfg = {
        .mosi_io_num = mosi,
        .miso_io_num = miso,
        .sclk_io_num = sck,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 32,
    };
    esp_err_t err = spi_bus_initialize(host, &bus_cfg, SPI_DMA_CH_AUTO);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }

    rt_park_idle_radios();
    rt_pin_out(csn, 1);

    /* CSN is driven by hand (spics -1) so MISO can be sampled while it is low. */
    spi_device_interface_config_t dev_cfg = {
        .clock_speed_hz = RT_SPI_CLOCK_HZ,
        .mode = 0,
        .spics_io_num = -1,
        .queue_size = 1,
    };
    err = spi_bus_add_device(host, &dev_cfg, &s->dev);
    if (err != ESP_OK) {
        s->dev = NULL;
        return err;
    }
    /* Hold the bus so display or SD traffic cannot interleave while CSN is low. */
    err = spi_device_acquire_bus(s->dev, portMAX_DELAY);
    if (err != ESP_OK) {
        spi_bus_remove_device(s->dev);
        s->dev = NULL;
    }
    return err;
}

static void rt_spi_close(rt_spi_t *s) {
    gpio_set_level((gpio_num_t)s->csn, 1);
    if (s->dev) {
        spi_device_release_bus(s->dev);
        spi_bus_remove_device(s->dev);
        s->dev = NULL;
    }
}

static bool rt_wait_miso_low(int miso, uint32_t timeout_us) {
    for (uint32_t waited = 0; waited <= timeout_us; waited += 20) {
        if (gpio_get_level((gpio_num_t)miso) == 0) return true;
        esp_rom_delay_us(20);
    }
    return false;
}

static esp_err_t rt_spi_clock(rt_spi_t *s, const uint8_t *tx, uint8_t *rx, size_t len) {
    spi_transaction_t t;
    memset(&t, 0, sizeof(t));
    if (len > 4) return ESP_ERR_INVALID_SIZE;
    t.length = len * 8;
    t.flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_USE_RXDATA;
    memcpy(t.tx_data, tx, len);
    esp_err_t err = spi_device_polling_transmit(s->dev, &t);
    if (rx) memcpy(rx, t.rx_data, len);
    return err;
}

/* One CSN-framed transfer of up to 4 bytes. */
static esp_err_t rt_spi_xfer(rt_spi_t *s, const uint8_t *tx, uint8_t *rx, size_t len, bool wait_miso) {
    gpio_set_level((gpio_num_t)s->csn, 0);
    if (wait_miso) {
        rt_wait_miso_low(s->miso, 2000);
    } else {
        esp_rom_delay_us(10);
    }
    esp_err_t err = rt_spi_clock(s, tx, rx, len);
    gpio_set_level((gpio_num_t)s->csn, 1);
    esp_rom_delay_us(20);
    return err;
}

#endif /* CONFIG_HAS_SUBGHZ || CONFIG_HAS_NRF24 */

/* ---------------------------------------------------------------- CC1101 */

#ifdef CONFIG_HAS_SUBGHZ

#define RT_CC_REG_IOCFG0 0x02
#define RT_CC_REG_SYNC1 0x04
#define RT_CC_SRES 0x30
#define RT_CC_PARTNUM 0x30
#define RT_CC_VERSION 0x31

static uint8_t rt_cc_read(rt_spi_t *s, uint8_t header) {
    uint8_t tx[2] = { header, 0x00 };
    uint8_t rx[2] = { 0xFF, 0xFF };
    rt_spi_xfer(s, tx, rx, 2, true);
    return rx[1];
}

static void rt_cc_write(rt_spi_t *s, uint8_t reg, uint8_t value) {
    uint8_t tx[2] = { reg, value };
    rt_spi_xfer(s, tx, NULL, 2, true);
}

static void rt_test_cc1101(radio_test_result_t *out) {
    /* Pins are read fresh on every run: the hat setting can change them. */
    bool hat = rf_pins_hat_active();
    int csn = rf_pins_subghz_csn();
    int gdo0 = rf_pins_subghz_gdo0();
    char pins[80];
    rt_snprintf(pins, sizeof(pins), "%sSPI%d mosi=%d miso=%d sck=%d csn=%d gdo0=%d gdo2=%d", hat ? "hat " : "",
             CONFIG_SUBGHZ_SPI_HOST, CONFIG_SUBGHZ_SPI_MOSI_PIN, CONFIG_SUBGHZ_SPI_MISO_PIN,
             CONFIG_SUBGHZ_SPI_SCK_PIN, csn, gdo0, rf_pins_subghz_gdo2());

    if (subghz_remote_manager_is_running()) {
        out->status = RADIO_TEST_SKIP;
        rt_snprintf(out->detail, sizeof(out->detail), "%s busy: Sub-GHz is running, stop it first", pins);
        return;
    }
    if (csn < 0) {
        out->status = RADIO_TEST_FAIL;
        rt_snprintf(out->detail, sizeof(out->detail), "%s no CSN pin assigned", pins);
        return;
    }
    /* GDO0 is a CC1101 output: on the shared hat line never drive against it. */
    if (hat) rt_release_pin(gdo0);

    rt_spi_t spi;
    esp_err_t err = rt_spi_open(&spi, CONFIG_SUBGHZ_SPI_HOST, CONFIG_SUBGHZ_SPI_MOSI_PIN,
                                CONFIG_SUBGHZ_SPI_MISO_PIN, CONFIG_SUBGHZ_SPI_SCK_PIN, csn);
    if (err != ESP_OK) {
        if (hat) rt_release_pin(csn);
        out->status = RADIO_TEST_FAIL;
        rt_snprintf(out->detail, sizeof(out->detail), "%s spi open failed: %s", pins, esp_err_to_name(err));
        return;
    }

    /* CSN low: a powered CC1101 pulls SO (MISO) low once its crystal runs. */
    gpio_set_level((gpio_num_t)spi.csn, 0);
    bool rdy = rt_wait_miso_low(spi.miso, 10000);
    uint8_t strobe = RT_CC_SRES;
    rt_spi_clock(&spi, &strobe, NULL, 1);
    /* SO goes low again when the reset has finished. */
    rt_wait_miso_low(spi.miso, 10000);
    gpio_set_level((gpio_num_t)spi.csn, 1);
    esp_rom_delay_us(200);

    uint8_t part = rt_cc_read(&spi, RT_CC_PARTNUM | 0xC0);
    uint8_t ver = rt_cc_read(&spi, RT_CC_VERSION | 0xC0);
    uint8_t orig = rt_cc_read(&spi, RT_CC_REG_SYNC1 | 0x80);
    rt_cc_write(&spi, RT_CC_REG_SYNC1, 0xA5);
    uint8_t rb1 = rt_cc_read(&spi, RT_CC_REG_SYNC1 | 0x80);
    rt_cc_write(&spi, RT_CC_REG_SYNC1, 0x5A);
    uint8_t rb2 = rt_cc_read(&spi, RT_CC_REG_SYNC1 | 0x80);
    rt_cc_write(&spi, RT_CC_REG_SYNC1, orig);
    /* After SRES GDO0 outputs a clock. Park it high-Z so the line (shared on
     * the hat) stays quiet until the Sub-GHz manager configures it. */
    rt_cc_write(&spi, RT_CC_REG_IOCFG0, 0x2E);
    rt_spi_close(&spi);
    if (hat) rt_release_pin(csn);

    const char *why = "ok";
    bool answered = (ver != 0x00 && ver != 0xFF);
    /* 0xD3 is the SYNC1 reset value: together with the two readbacks it rules
     * out a different chip (an nRF24 on the same lines) echoing bytes. */
    bool pass = answered && part == 0x00 && orig == 0xD3 && rb1 == 0xA5 && rb2 == 0x5A;
    if (!answered) {
        why = (ver == 0xFF) ? "no answer (MISO high: check power, CSN, MISO)"
                            : "no answer (MISO low: check power, MISO, SCK)";
    } else if (part != 0x00) {
        why = "unexpected PARTNUM";
    } else if (orig != 0xD3) {
        why = "unexpected SYNC1 reset value (not a CC1101?)";
    } else if (!pass) {
        why = "register readback mismatch (check MOSI, SCK)";
    }
    out->status = pass ? RADIO_TEST_PASS : RADIO_TEST_FAIL;
    rt_snprintf(out->detail, sizeof(out->detail),
             "%s rdy=%d part=0x%02X ver=0x%02X sync1=0x%02X wr=A5/5A rd=%02X/%02X %s",
             pins, rdy ? 1 : 0, part, ver, orig, rb1, rb2, why);
}

#endif /* CONFIG_HAS_SUBGHZ */

/* ----------------------------------------------------------------- nRF24 */

#ifdef CONFIG_HAS_NRF24

#define RT_NRF_W_REGISTER 0x20
#define RT_NRF_NOP 0xFF
#define RT_NRF_REG_SETUP_AW 0x03
#define RT_NRF_REG_RF_CH 0x05
#define RT_NRF_REG_RF_SETUP 0x06

static uint8_t rt_nrf_read(rt_spi_t *s, uint8_t reg, uint8_t *status) {
    uint8_t tx[2] = { (uint8_t)(reg & 0x1F), RT_NRF_NOP };
    uint8_t rx[2] = { 0xFF, 0xFF };
    rt_spi_xfer(s, tx, rx, 2, false);
    if (status) *status = rx[0];
    return rx[1];
}

static void rt_nrf_write(rt_spi_t *s, uint8_t reg, uint8_t value) {
    uint8_t tx[2] = { (uint8_t)(RT_NRF_W_REGISTER | (reg & 0x1F)), value };
    rt_spi_xfer(s, tx, NULL, 2, false);
}

static void rt_test_nrf24(radio_test_result_t *out) {
    /* Pins are read fresh on every run: the hat setting can change them. */
    bool hat = rf_pins_hat_active();
    int csn = rf_pins_nrf24_csn();
    int ce = rf_pins_nrf24_ce();
    char pins[72];
    rt_snprintf(pins, sizeof(pins), "%sSPI%d mosi=%d miso=%d sck=%d csn=%d ce=%d", hat ? "hat " : "",
             CONFIG_NRF24_SPI_HOST, CONFIG_NRF24_SPI_MOSI_PIN, CONFIG_NRF24_SPI_MISO_PIN,
             CONFIG_NRF24_SPI_SCK_PIN, csn, ce);

    if (nrf24_remote_manager_is_running()) {
        out->status = RADIO_TEST_SKIP;
        rt_snprintf(out->detail, sizeof(out->detail), "%s busy: NRF24 analyzer is running, stop it first", pins);
        return;
    }
    if (csn < 0 || ce < 0) {
        out->status = RADIO_TEST_FAIL;
        rt_snprintf(out->detail, sizeof(out->detail), "%s CSN or CE pin not assigned", pins);
        return;
    }

    /* CE low keeps the chip in standby so register writes are always legal. */
    rt_pin_out(ce, 0);
    rt_spi_t spi;
    esp_err_t err = rt_spi_open(&spi, CONFIG_NRF24_SPI_HOST, CONFIG_NRF24_SPI_MOSI_PIN,
                                CONFIG_NRF24_SPI_MISO_PIN, CONFIG_NRF24_SPI_SCK_PIN, csn);
    if (err != ESP_OK) {
        if (hat) {
            rt_release_pin(csn);
            rt_release_pin(ce);
        }
        out->status = RADIO_TEST_FAIL;
        rt_snprintf(out->detail, sizeof(out->detail), "%s spi open failed: %s", pins, esp_err_to_name(err));
        return;
    }

    uint8_t status = 0xFF;
    uint8_t aw = rt_nrf_read(&spi, RT_NRF_REG_SETUP_AW, &status);
    uint8_t ch_orig = rt_nrf_read(&spi, RT_NRF_REG_RF_CH, NULL);
    rt_nrf_write(&spi, RT_NRF_REG_RF_CH, 0x2A);
    uint8_t rb1 = rt_nrf_read(&spi, RT_NRF_REG_RF_CH, NULL);
    rt_nrf_write(&spi, RT_NRF_REG_RF_CH, 0x55);
    uint8_t rb2 = rt_nrf_read(&spi, RT_NRF_REG_RF_CH, NULL);
    /* Two different values must both read back, and STATUS bit 7 and SETUP_AW
     * must look like an nRF24: a CC1101 on the same lines only echoes its
     * status byte and so cannot pass. Only touch more registers once sure. */
    bool pass = (rb1 == 0x2A && rb2 == 0x55 && (status & 0x80) == 0 && aw >= 1 && aw <= 3);
    bool plus = false;
    uint8_t rf_orig = 0;
    if (pass) {
        rt_nrf_write(&spi, RT_NRF_REG_RF_CH, (uint8_t)(ch_orig & 0x7F));
        /* RF_DR_LOW (250 kbps, bit 5) only exists on the "+" silicon. */
        rf_orig = rt_nrf_read(&spi, RT_NRF_REG_RF_SETUP, NULL);
        rt_nrf_write(&spi, RT_NRF_REG_RF_SETUP, (uint8_t)((rf_orig & ~0x08) | 0x20));
        plus = (rt_nrf_read(&spi, RT_NRF_REG_RF_SETUP, NULL) & 0x20) != 0;
        rt_nrf_write(&spi, RT_NRF_REG_RF_SETUP, rf_orig);
    }

    rt_spi_close(&spi);
    if (hat) {
        rt_release_pin(csn);
        rt_release_pin(ce);
    } else {
        gpio_set_level((gpio_num_t)ce, 0);
    }

    const char *why;
    if (pass) {
        why = plus ? "nRF24L01+ (or compatible)" : "non-plus or clone (no 250kbps)";
    } else if (status == 0xFF) {
        why = "no answer (MISO high: check power, CSN, MISO)";
    } else if (status == 0x00 && rb1 == 0x00 && rb2 == 0x00) {
        why = "no answer (MISO low: check power, MISO, SCK)";
    } else {
        why = "not an nRF24 answer (readback mismatch: check MOSI, SCK)";
    }
    out->status = pass ? RADIO_TEST_PASS : RADIO_TEST_FAIL;
    rt_snprintf(out->detail, sizeof(out->detail),
             "%s status=0x%02X aw=0x%02X rf_ch wr=2A/55 rd=%02X/%02X rf_setup=0x%02X %s",
             pins, status, aw, rb1, rb2, rf_orig, why);
}

#endif /* CONFIG_HAS_NRF24 */

/* ------------------------------------------------------------------- GPS */

#ifdef CONFIG_HAS_GPS

#if defined(CONFIG_GPS_UART_TX_PIN) && (CONFIG_GPS_UART_TX_PIN >= 0)
#define RT_GPS_TX_PIN CONFIG_GPS_UART_TX_PIN
#else
#define RT_GPS_TX_PIN (-1)
#endif

typedef struct {
    uint32_t bytes;
    uint16_t sentences;
    char first[8];
    const char *reply; /* set when a query-specific answer was seen */
} rt_gps_stats_t;

/* Mirrors the default port choice in gps_manager_init. */
static uart_port_t rt_gps_port(void) {
#if defined(CONFIG_USE_TDISPLAY_S3) || defined(CONFIG_IDF_TARGET_ESP32)
    return UART_NUM_2;
#else
    return UART_NUM_1;
#endif
}

/* Same precedence as gps_manager_init: a saved gpspin / gpsbaud wins over
 * Kconfig (its per-template pin overrides are not mirrored here). */
static int rt_gps_rx_pin(void) {
    uint8_t custom = settings_get_gps_rx_pin(&G_Settings);
    return (custom > 0 && custom < GPIO_NUM_MAX) ? (int)custom : CONFIG_GPS_UART_RX_PIN;
}

static int rt_gps_baud(void) {
    uint32_t saved = settings_get_gps_baud_rate(&G_Settings);
    return saved ? (int)saved : CONFIG_GPS_UART_BAUD_RATE;
}

static int rt_hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

/* line holds the text between '$' and the line end. */
static bool rt_nmea_checksum_ok(const char *line, size_t len) {
    uint8_t sum = 0;
    size_t i = 0;
    for (; i < len && line[i] != '*'; i++) sum ^= (uint8_t)line[i];
    if (i < 3 || i + 2 >= len + 0 || line[i] != '*') return false;
    int hi = rt_hex(line[i + 1]);
    int lo = rt_hex(line[i + 2]);
    return hi >= 0 && lo >= 0 && (uint8_t)((hi << 4) | lo) == sum;
}

static void rt_gps_line(rt_gps_stats_t *st, const char *line, size_t len) {
    if (!rt_nmea_checksum_ok(line, len)) return;
    st->sentences++;
    if (!st->first[0]) {
        size_t i = 0;
        for (; i < sizeof(st->first) - 1 && i < len && line[i] != ',' && line[i] != '*'; i++) {
            st->first[i] = line[i];
        }
        st->first[i] = '\0';
    }
    if (strncmp(line, "PUBX,00", 7) == 0) st->reply = "PUBX,00 (u-blox)";
    else if (strncmp(line, "PMTK705", 7) == 0) st->reply = "PMTK705 (MediaTek)";
    else if (strncmp(line, "PMTK001,605", 11) == 0) st->reply = "PMTK001 ack (MediaTek)";
}

static void rt_gps_listen(uart_port_t port, uint32_t ms, bool stop_on_first, rt_gps_stats_t *st) {
    static const uint8_t ubx_hdr[4] = { 0xB5, 0x62, 0x0A, 0x04 }; /* UBX-MON-VER */
    char line[96];
    uint8_t buf[64];
    size_t n = 0;
    bool in_line = false;
    uint8_t ubx = 0;
    int64_t end = esp_timer_get_time() + (int64_t)ms * 1000;

    while (esp_timer_get_time() < end) {
        int r = uart_read_bytes(port, buf, sizeof(buf), pdMS_TO_TICKS(50));
        if (r <= 0) continue;
        st->bytes += (uint32_t)r;
        for (int i = 0; i < r; i++) {
            uint8_t c = buf[i];
            ubx = (c == ubx_hdr[ubx]) ? (uint8_t)(ubx + 1) : (uint8_t)(c == ubx_hdr[0] ? 1 : 0);
            if (ubx == 4) {
                st->reply = "UBX-MON-VER (u-blox)";
                ubx = 0;
            }
            if (c == '$') {
                in_line = true;
                n = 0;
            } else if (!in_line) {
                continue;
            } else if (c == '\r' || c == '\n') {
                line[n] = '\0';
                in_line = false;
                rt_gps_line(st, line, n);
            } else if (n < sizeof(line) - 1) {
                line[n++] = (char)c;
            } else {
                in_line = false;
            }
        }
        if (stop_on_first && st->sentences) break;
        if (!stop_on_first && st->reply) break;
    }
}

/* Borrow the GPS UART while no GPS session owns it. */
static esp_err_t rt_gps_uart_open(uart_port_t port, int rx_pin, int tx_pin) {
    uart_config_t cfg = {
        .baud_rate = rt_gps_baud(),
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    esp_err_t err = uart_share_ensure_installed(port, 1024, 0, 16);
    if (err != ESP_OK) return err;
    err = uart_share_acquire(port, UART_SHARE_OWNER_GPS, pdMS_TO_TICKS(1000));
    if (err != ESP_OK) return err;
    err = uart_param_config(port, &cfg);
    if (err == ESP_OK) {
        err = uart_set_pin(port, tx_pin >= 0 ? tx_pin : UART_PIN_NO_CHANGE, rx_pin,
                           UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    }
    if (err != ESP_OK) {
        (void)uart_share_release(port, UART_SHARE_OWNER_GPS);
        return err;
    }
    uart_flush_input(port);
    return ESP_OK;
}

static void rt_gps_uart_close(uart_port_t port) {
    uart_flush_input(port);
    (void)uart_share_release(port, UART_SHARE_OWNER_GPS);
}

static void rt_test_gps_rx(radio_test_result_t *out) {
    uart_port_t port = rt_gps_port();
    int rx_pin = rt_gps_rx_pin();

    if (nmea_hdl != NULL) {
        /* A GPS session owns the UART: watch its update tick instead of
         * stealing bytes from the parser. */
        bool seen = false;
        for (int i = 0; i < 30 && !seen; i++) {
            seen = gps_manager_has_recent_update();
            if (!seen) vTaskDelay(pdMS_TO_TICKS(100));
        }
        out->status = seen ? RADIO_TEST_PASS : RADIO_TEST_FAIL;
        rt_snprintf(out->detail, sizeof(out->detail),
                 "rx=%d baud=%d GPS session active, %s (byte count not available while the manager owns the UART)",
                 rx_pin, rt_gps_baud(),
                 seen ? "parser is receiving updates" : "no parser update within 3 s");
        return;
    }

    esp_err_t err = rt_gps_uart_open(port, rx_pin, -1);
    if (err != ESP_OK) {
        out->status = RADIO_TEST_FAIL;
        rt_snprintf(out->detail, sizeof(out->detail), "uart%d rx=%d open failed: %s", (int)port, rx_pin,
                 esp_err_to_name(err));
        return;
    }
    rt_gps_stats_t st = { 0 };
    rt_gps_listen(port, 3000, true, &st);
    rt_gps_uart_close(port);

    out->status = st.sentences ? RADIO_TEST_PASS : RADIO_TEST_FAIL;
    const char *why = st.sentences ? "ok (fix state unknown: GPS not started)"
                    : (st.bytes ? "bytes but no valid NMEA (wrong baud?)"
                                : "no data (check module TX to this pin, power)");
    rt_snprintf(out->detail, sizeof(out->detail), "uart%d rx=%d baud=%d bytes=%u first=%s %s",
             (int)port, rx_pin, rt_gps_baud(), (unsigned)st.bytes,
             st.first[0] ? st.first : "none", why);
}

static void rt_test_gps_tx(radio_test_result_t *out) {
    uart_port_t port = rt_gps_port();
    int rx_pin = rt_gps_rx_pin();
    int tx_pin = RT_GPS_TX_PIN;

    if (tx_pin < 0) {
        out->status = RADIO_TEST_SKIP;
        rt_snprintf(out->detail, sizeof(out->detail),
                 "rx=%d tx=none: no GPS TX pin configured (CONFIG_GPS_UART_TX_PIN), receive-only build",
                 rx_pin);
        return;
    }
    if (nmea_hdl != NULL) {
        out->status = RADIO_TEST_SKIP;
        rt_snprintf(out->detail, sizeof(out->detail),
                 "rx=%d tx=%d TX not verified: GPS session owns the UART, stop GPS and rerun", rx_pin, tx_pin);
        return;
    }

    esp_err_t err = rt_gps_uart_open(port, rx_pin, tx_pin);
    if (err != ESP_OK) {
        out->status = RADIO_TEST_FAIL;
        rt_snprintf(out->detail, sizeof(out->detail), "uart%d rx=%d tx=%d open failed: %s", (int)port, rx_pin,
                 tx_pin, esp_err_to_name(err));
        return;
    }
    /* Read-only queries: none of them changes module configuration. */
    static const char q_ublox[] = "$PUBX,00*33\r\n";
    static const char q_mtk[] = "$PMTK605*31\r\n";
    static const uint8_t q_ubx_mon_ver[] = { 0xB5, 0x62, 0x0A, 0x04, 0x00, 0x00, 0x0E, 0x34 };
    uart_write_bytes(port, q_ublox, sizeof(q_ublox) - 1);
    uart_write_bytes(port, q_mtk, sizeof(q_mtk) - 1);
    uart_write_bytes(port, (const char *)q_ubx_mon_ver, sizeof(q_ubx_mon_ver));

    rt_gps_stats_t st = { 0 };
    rt_gps_listen(port, 2000, false, &st);
    rt_gps_uart_close(port);
    /* uart_set_pin cannot detach a pin, so reset it: otherwise the UART TX
     * signal stays routed to it. The next GPS start assigns its pins again. */
    gpio_reset_pin((gpio_num_t)tx_pin);

    if (st.reply) {
        out->status = RADIO_TEST_PASS;
        rt_snprintf(out->detail, sizeof(out->detail), "uart%d rx=%d tx=%d reply=%s bytes=%u", (int)port,
                 rx_pin, tx_pin, st.reply, (unsigned)st.bytes);
    } else if (st.sentences) {
        out->status = RADIO_TEST_SKIP;
        rt_snprintf(out->detail, sizeof(out->detail),
                 "uart%d rx=%d tx=%d TX not verified: RX works (bytes=%u) but no query reply recognised",
                 (int)port, rx_pin, tx_pin, (unsigned)st.bytes);
    } else {
        out->status = RADIO_TEST_FAIL;
        rt_snprintf(out->detail, sizeof(out->detail), "uart%d rx=%d tx=%d no valid NMEA at all (bytes=%u)",
                 (int)port, rx_pin, tx_pin, (unsigned)st.bytes);
    }
}

#endif /* CONFIG_HAS_GPS */

/* ------------------------------------------------------------------- NFC */

#ifdef CONFIG_NFC_PN532

static void rt_test_nfc(radio_test_result_t *out) {
    bool hat = rf_pins_hat_active();
    int sda = -1, scl = -1;
    char pins[64];
    bool have_pins = rt_i2c_pins(&sda, &scl);
    rt_snprintf(pins, sizeof(pins), "%si2c sda=%d scl=%d rst=%d irq=%d", hat ? "hat " : "", sda, scl,
             CONFIG_NFC_RST_PIN, CONFIG_NFC_IRQ_PIN);

    if (rt_nfc_app_open()) {
        out->status = RADIO_TEST_SKIP;
        rt_snprintf(out->detail, sizeof(out->detail), "%s busy: NFC app is open, close it first", pins);
        return;
    }
    if (!have_pins) {
        out->status = RADIO_TEST_FAIL;
        rt_snprintf(out->detail, sizeof(out->detail), "%s SDA or SCL pin not assigned", pins);
        return;
    }

    pn532_io_t *io = calloc(1, sizeof(*io));
    if (!io) {
        out->status = RADIO_TEST_FAIL;
        rt_snprintf(out->detail, sizeof(out->detail), "%s out of memory", pins);
        return;
    }
    esp_err_t err = pn532_new_driver_i2c((gpio_num_t)sda, (gpio_num_t)scl, (gpio_num_t)CONFIG_NFC_RST_PIN,
                                         (gpio_num_t)CONFIG_NFC_IRQ_PIN, I2C_NUM_0, io);
    if (err != ESP_OK) {
        pn532_delete_driver(io);
        free(io);
        out->status = RADIO_TEST_FAIL;
        rt_snprintf(out->detail, sizeof(out->detail), "%s driver setup failed: %s", pins, esp_err_to_name(err));
        return;
    }
    uint32_t fw = 0;
    err = pn532_init(io);
    if (err == ESP_OK) err = pn532_get_firmware_version(io, &fw);
    /* release drops the I2C device and bus the driver created. */
    pn532_release(io);
    pn532_delete_driver(io);
    free(io);
    if (hat) {
        rt_release_pin(sda);
        rt_release_pin(scl);
    }

    if (err == ESP_OK && fw != 0) {
        out->status = RADIO_TEST_PASS;
        rt_snprintf(out->detail, sizeof(out->detail), "%s ic=0x%02X (PN5%02X) fw=%u.%u support=0x%02X", pins,
                 (unsigned)((fw >> 24) & 0xFF), (unsigned)((fw >> 24) & 0xFF), (unsigned)((fw >> 16) & 0xFF),
                 (unsigned)((fw >> 8) & 0xFF), (unsigned)(fw & 0xFF));
    } else {
        out->status = RADIO_TEST_FAIL;
        rt_snprintf(out->detail, sizeof(out->detail), "%s no PN532 answer at 0x24: %s (check SDA/SCL, power, I2C mode)",
                 pins, esp_err_to_name(err));
    }
}

#endif /* CONFIG_NFC_PN532 */

/* -------------------------------------------------------------------- SD */

static void rt_test_sd(radio_test_result_t *out) {
    char pins[64];
#if defined(CONFIG_USING_SPI)
    rt_snprintf(pins, sizeof(pins), "spi cs=%d clk=%d miso=%d mosi=%d", sd_card_manager.spi_cs_pin,
             sd_card_manager.spi_clk_pin, sd_card_manager.spi_miso_pin, sd_card_manager.spi_mosi_pin);
#else
    rt_snprintf(pins, sizeof(pins), "mmc clk=%d cmd=%d d0=%d", sd_card_manager.clkpin, sd_card_manager.cmdpin,
             sd_card_manager.d0pin);
#endif
    if (sd_card_manager.is_initialized) {
        out->status = RADIO_TEST_PASS;
        rt_snprintf(out->detail, sizeof(out->detail), "%s mounted", pins);
    } else if (sd_card_needs_jit_mount()) {
        /* These boards only mount around each file access, so "not mounted"
         * right now says nothing about the wiring. */
        out->status = RADIO_TEST_SKIP;
        rt_snprintf(out->detail, sizeof(out->detail), "%s not mounted now (board mounts on demand)", pins);
    } else {
        out->status = RADIO_TEST_FAIL;
        rt_snprintf(out->detail, sizeof(out->detail), "%s not mounted (no card, or check wiring)", pins);
    }
}

/* ----------------------------------------------------------------- AHT20 */

/* Optional on-board sensor on the PN532 lines. Absent is normal, so this
 * never fails: it only reports whether 0x38 ACKs. */
static void rt_test_aht20(radio_test_result_t *out) {
    int sda = -1, scl = -1;
    out->status = RADIO_TEST_SKIP;
#ifdef CONFIG_NM_CYD_C5_RF_HAT
    /* On this board the sensor footprint sits on the hat lines in either mode. */
    sda = NM_RF_HAT_PIN_B;
    scl = NM_RF_HAT_PIN_A;
    bool have_pins = true;
#else
    bool have_pins = rt_i2c_pins(&sda, &scl);
#endif
    if (!have_pins) {
        rt_snprintf(out->detail, sizeof(out->detail), "no I2C pins known on this build");
        return;
    }
    bool hat = rf_pins_hat_active();
    if (rt_nfc_app_open() ||
        (hat && (subghz_remote_manager_is_running() || nrf24_remote_manager_is_running()))) {
        rt_snprintf(out->detail, sizeof(out->detail), "i2c sda=%d scl=%d busy: lines in use, stop the running app first",
                 sda, scl);
        return;
    }

    i2c_master_bus_config_t cfg = {
        .i2c_port = -1, /* any free port: the bus only lives for this probe */
        .sda_io_num = (gpio_num_t)sda,
        .scl_io_num = (gpio_num_t)scl,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t bus = NULL;
    esp_err_t err = i2c_new_master_bus(&cfg, &bus);
    if (err != ESP_OK) {
        rt_snprintf(out->detail, sizeof(out->detail), "i2c sda=%d scl=%d bus unavailable: %s", sda, scl,
                 esp_err_to_name(err));
        return;
    }
    err = i2c_master_probe(bus, 0x38, 50);
    i2c_del_master_bus(bus);
    if (hat) {
        rt_release_pin(sda);
        rt_release_pin(scl);
    }

    if (err == ESP_OK) {
        out->status = RADIO_TEST_PASS;
        rt_snprintf(out->detail, sizeof(out->detail), "i2c sda=%d scl=%d addr 0x38 ACK", sda, scl);
    } else {
        rt_snprintf(out->detail, sizeof(out->detail), "i2c sda=%d scl=%d addr 0x38 no ACK (sensor absent): %s", sda,
                 scl, esp_err_to_name(err));
    }
}

/* ----------------------------------------------------------------------- */

static void rt_skip(radio_test_result_t *out, const char *why) {
    out->status = RADIO_TEST_SKIP;
    rt_snprintf(out->detail, sizeof(out->detail), "%s", why);
}

void radio_test_run(radio_test_id_t id, radio_test_result_t *out) {
    if (!out) return;
    out->status = RADIO_TEST_SKIP;
    out->detail[0] = '\0';

    switch (id) {
    case RADIO_TEST_CC1101:
#ifdef CONFIG_HAS_SUBGHZ
        rt_test_cc1101(out);
#else
        rt_skip(out, "not compiled in (CONFIG_HAS_SUBGHZ off), no pins assigned");
#endif
        break;
    case RADIO_TEST_NRF24:
#ifdef CONFIG_HAS_NRF24
        rt_test_nrf24(out);
#else
        rt_skip(out, "not compiled in (CONFIG_HAS_NRF24 off), no pins assigned");
#endif
        break;
    case RADIO_TEST_NFC:
#ifdef CONFIG_NFC_PN532
        rt_test_nfc(out);
#else
        rt_skip(out, "not compiled in (CONFIG_NFC_PN532 off), no pins assigned");
#endif
        break;
    case RADIO_TEST_HAT:
        rt_skip(out, rf_pins_hat_active() ? "run cc1101, nrf24 or nfc to detect the selected module"
                                          : "RF hat mode is off (separate pins per module)");
        break;
    case RADIO_TEST_GPS_RX:
#ifdef CONFIG_HAS_GPS
        rt_test_gps_rx(out);
#else
        rt_skip(out, "not compiled in (CONFIG_HAS_GPS off), no pins assigned");
#endif
        break;
    case RADIO_TEST_GPS_TX:
#ifdef CONFIG_HAS_GPS
        rt_test_gps_tx(out);
#else
        rt_skip(out, "not compiled in (CONFIG_HAS_GPS off), no pins assigned");
#endif
        break;
    case RADIO_TEST_AHT20:
        rt_test_aht20(out);
        break;
    case RADIO_TEST_SD:
        rt_test_sd(out);
        break;
    default:
        rt_skip(out, "unknown test");
        break;
    }
}

#define RT_BIT(id) (1u << (id))
#define RT_HAT_GROUP (RT_BIT(RADIO_TEST_CC1101) | RT_BIT(RADIO_TEST_NRF24) | RT_BIT(RADIO_TEST_NFC))

/* Hat mode: the three modules share GPIO 9 / 8 and the DIP switch powers one,
 * so they are probed as a group (cc1101, nrf24, nfc) and the first that
 * answers is the selected one. The others are then SKIP, not FAIL. */
static void rt_run_hat_group(radio_test_result_t *res) {
    static const radio_test_id_t order[3] = { RADIO_TEST_CC1101, RADIO_TEST_NRF24, RADIO_TEST_NFC };
    radio_test_result_t *hat = &res[RADIO_TEST_HAT];
    const char *who = NULL;
    if (subghz_remote_manager_is_running()) who = "Sub-GHz";
    else if (nrf24_remote_manager_is_running()) who = "NRF24 analyzer";
    else if (rt_nfc_app_open()) who = "NFC app";

    if (who) {
        for (int i = 0; i < 3; i++) {
            res[order[i]].status = RADIO_TEST_SKIP;
            rt_snprintf(res[order[i]].detail, sizeof(res[order[i]].detail),
                     "hat pins CSN %d / CE %d busy: %s is running, stop it first", NM_RF_HAT_PIN_B,
                     NM_RF_HAT_PIN_A, who);
        }
        hat->status = RADIO_TEST_SKIP;
        rt_snprintf(hat->detail, sizeof(hat->detail), "busy: %s is running on pins %d / %d", who, NM_RF_HAT_PIN_B,
                 NM_RF_HAT_PIN_A);
        return;
    }

    int selected = -1;
    int failed = 0;
    for (int i = 0; i < 3; i++) {
        radio_test_result_t *r = &res[order[i]];
        if (selected >= 0) {
            /* Only one module is powered: do not clock a second protocol into
             * the chip that already answered. */
            r->status = RADIO_TEST_SKIP;
            rt_snprintf(r->detail, sizeof(r->detail), "not selected on hat DIP switch (%s answered; pins CSN %d / CE %d)",
                     radio_test_name((radio_test_id_t)selected), NM_RF_HAT_PIN_B, NM_RF_HAT_PIN_A);
            continue;
        }
        radio_test_run(order[i], r);
        if (r->status == RADIO_TEST_PASS) selected = (int)order[i];
        else if (r->status == RADIO_TEST_FAIL) failed++;
    }

    if (selected >= 0) {
        for (int i = 0; i < 3; i++) {
            radio_test_result_t *r = &res[order[i]];
            if (r->status != RADIO_TEST_FAIL) continue;
            r->status = RADIO_TEST_SKIP;
            rt_snprintf(r->detail, sizeof(r->detail), "not selected on hat DIP switch (%s answered; pins CSN %d / CE %d)",
                     radio_test_name((radio_test_id_t)selected), NM_RF_HAT_PIN_B, NM_RF_HAT_PIN_A);
        }
        hat->status = RADIO_TEST_PASS;
        rt_snprintf(hat->detail, sizeof(hat->detail), "selected=%s pins csn/sda=%d ce/gdo0/scl=%d",
                 radio_test_name((radio_test_id_t)selected), NM_RF_HAT_PIN_B, NM_RF_HAT_PIN_A);
    } else if (failed > 0) {
        hat->status = RADIO_TEST_FAIL;
        rt_snprintf(hat->detail, sizeof(hat->detail),
                 "no module answered, check DIP switches 1-3 and the ribbon (pins csn/sda=%d ce/gdo0/scl=%d)",
                 NM_RF_HAT_PIN_B, NM_RF_HAT_PIN_A);
    } else {
        hat->status = RADIO_TEST_SKIP;
        rt_snprintf(hat->detail, sizeof(hat->detail), "no hat module is compiled in (pins %d / %d)", NM_RF_HAT_PIN_B,
                 NM_RF_HAT_PIN_A);
    }
}

static uint32_t rt_run_set_locked(uint32_t want_mask, radio_test_result_t *results, radio_test_cb_t cb,
                                  void *ctx) {
    uint32_t done = 0;

    /* AHT20 shares the hat lines, so it also waits for the group: that leaves
     * a selected CC1101 with GDO0 high-Z before I2C toggles the same line. */
    if (rf_pins_hat_active() &&
        (want_mask & (RT_HAT_GROUP | RT_BIT(RADIO_TEST_HAT) | RT_BIT(RADIO_TEST_AHT20)))) {
        rt_run_hat_group(results);
        /* The whole group ran, but only report what was asked for, plus the
         * hat verdict that explains any SKIP. */
        want_mask |= RT_BIT(RADIO_TEST_HAT);
        for (int id = RADIO_TEST_CC1101; id <= RADIO_TEST_HAT; id++) {
            if (!(want_mask & RT_BIT(id))) continue;
            done |= RT_BIT(id);
            if (cb) cb((radio_test_id_t)id, &results[id], ctx);
        }
        want_mask &= ~(RT_HAT_GROUP | RT_BIT(RADIO_TEST_HAT));
    }
    want_mask &= ~RT_BIT(RADIO_TEST_HAT); /* nothing to report without the hat */

    for (int id = 0; id < RADIO_TEST_COUNT; id++) {
        if (!(want_mask & RT_BIT(id))) continue;
        radio_test_run((radio_test_id_t)id, &results[id]);
        done |= RT_BIT(id);
        if (cb) cb((radio_test_id_t)id, &results[id], ctx);
    }
    return done;
}

/* The probes share pins, the SPI bus and the GPS UART, so only one run (screen
 * or console) may be active at a time. */
static atomic_flag s_rt_busy = ATOMIC_FLAG_INIT;

uint32_t radio_test_run_set(uint32_t want_mask, radio_test_result_t *results, radio_test_cb_t cb, void *ctx) {
    if (!results) return 0;

    if (atomic_flag_test_and_set(&s_rt_busy)) {
        uint32_t done = 0;
        want_mask &= ~RT_BIT(RADIO_TEST_HAT);
        for (int id = 0; id < RADIO_TEST_COUNT; id++) {
            if (!(want_mask & RT_BIT(id))) continue;
            rt_skip(&results[id], "busy: another radio test is running");
            done |= RT_BIT(id);
            if (cb) cb((radio_test_id_t)id, &results[id], ctx);
        }
        return done;
    }

    uint32_t done = rt_run_set_locked(want_mask, results, cb, ctx);
    atomic_flag_clear(&s_rt_busy);
    return done;
}
