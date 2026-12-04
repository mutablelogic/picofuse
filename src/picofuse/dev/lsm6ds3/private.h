#pragma once
#include <picofuse/dev/lsm6ds3.h>
#include <stdint.h>

// For a caller which can't block, such as HID (see hid.c), as it measures on
// its own: _dev_lsm6ds3_fetch() reads a new measurement, returning 1 with
// data, 0 if there isn't a new one yet, or -1 on an error, and there's one
// every _dev_lsm6ds3_interval_ms(). dev_lsm6ds3_read() waits for one.
int _dev_lsm6ds3_fetch(dev_lsm6ds3_t *lsm6ds3, dev_lsm6ds3_data_t *data);
uint32_t _dev_lsm6ds3_interval_ms(const dev_lsm6ds3_t *lsm6ds3);
bool _dev_lsm6ds3_has_accel(const dev_lsm6ds3_t *lsm6ds3);
bool _dev_lsm6ds3_has_gyro(const dev_lsm6ds3_t *lsm6ds3);
