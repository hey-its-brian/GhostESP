#ifndef RADIO_TEST_VIEW_H
#define RADIO_TEST_VIEW_H

#include "lvgl.h"
#include "managers/display_manager.h"

/* "Radio Test" screen: a Run button and one result row per add-on module.
 * Tap a row to read its full detail line (pins and raw register values). */
void radio_test_view_create(void);
void radio_test_view_destroy(void);

extern View radio_test_view;

#endif /* RADIO_TEST_VIEW_H */
