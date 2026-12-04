#pragma once
#include <picofuse/dev/bme280.h>
#include <stdint.h>

// A measurement in two halves, for a caller which can't block for it, such
// as HID (see hid.c): _dev_bme280_start() starts one in forced mode, which
// takes _dev_bme280_duration_ms() at most, and _dev_bme280_fetch() reads it
// once it's done, returning 1 with data, 0 if it isn't done yet, or -1 on an
// error. dev_bme280_read() is the two, waiting in between.
bool _dev_bme280_start(dev_bme280_t *bme280);
uint32_t _dev_bme280_duration_ms(const dev_bme280_t *bme280);
int _dev_bme280_fetch(dev_bme280_t *bme280, dev_bme280_data_t *data);

// Whether a sample has a measurement: it isn't skipped, and the sensor has it
bool _dev_bme280_has_pressure(const dev_bme280_t *bme280);
bool _dev_bme280_has_humidity(const dev_bme280_t *bme280);
