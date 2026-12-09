#include "managers/rf_pins.h"

#ifdef CONFIG_NM_CYD_C5_RF_HAT
/* Provided by the settings manager: the saved "NM RF Hat" setting. */
extern bool nm_rf_hat_active(void);
#endif

bool rf_pins_hat_active(void) {
#ifdef CONFIG_NM_CYD_C5_RF_HAT
    return nm_rf_hat_active();
#else
    return false;
#endif
}

int rf_pins_nrf24_csn(void) {
#ifdef CONFIG_HAS_NRF24
    return rf_pins_hat_active() ? NM_RF_HAT_PIN_B : CONFIG_NRF24_CSN_PIN;
#else
    return -1;
#endif
}

int rf_pins_nrf24_ce(void) {
#ifdef CONFIG_HAS_NRF24
    return rf_pins_hat_active() ? NM_RF_HAT_PIN_A : CONFIG_NRF24_CE_PIN;
#else
    return -1;
#endif
}

int rf_pins_subghz_csn(void) {
#ifdef CONFIG_HAS_SUBGHZ
    return rf_pins_hat_active() ? NM_RF_HAT_PIN_B : CONFIG_SUBGHZ_CSN_PIN;
#else
    return -1;
#endif
}

int rf_pins_subghz_gdo0(void) {
#ifdef CONFIG_HAS_SUBGHZ
    return rf_pins_hat_active() ? NM_RF_HAT_PIN_A : CONFIG_SUBGHZ_GDO0_PIN;
#else
    return -1;
#endif
}

int rf_pins_subghz_gdo2(void) {
#ifdef CONFIG_HAS_SUBGHZ
    /* The hat leaves GDO2 on a test point only. */
    return rf_pins_hat_active() ? -1 : CONFIG_SUBGHZ_GDO2_PIN;
#else
    return -1;
#endif
}
