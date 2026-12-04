#pragma once
#include <picofuse/dev/ltr559.h>
#include <stdint.h>

// For a caller which can't block, such as HID (see hid.c), as it measures on
// its own: _dev_ltr559_fetch() reads a new measurement, returning 1 with data,
// 0 if there isn't a new one yet, or -1 on an error, and there's one every
// _dev_ltr559_interval_ms(). dev_ltr559_read() waits for one.
int _dev_ltr559_fetch(dev_ltr559_t *ltr559, dev_ltr559_data_t *data);
uint32_t _dev_ltr559_interval_ms(const dev_ltr559_t *ltr559);
bool _dev_ltr559_has_proximity(const dev_ltr559_t *ltr559);
