/**
 * @file dev.h
 * @brief Driver headers for external peripherals.
 * @defgroup Device Device
 * @ingroup Picofuse
 *
 * The Device module provides drivers for external peripherals connected
 * over the buses exposed by the Hardware module (see hw.h). Drivers are
 * built against the bus-agnostic hw_deviceio_t interface (see
 * hw/deviceio.h), so the same driver works unchanged whether the peripheral
 * is wired over I2C or SPI.
 */

/**
 * @defgroup Touch Touch
 * @ingroup Device
 * @brief Touch panel controller drivers - capacitive (FT6236) and
 * resistive (STMPE610).
 */

/**
 * @defgroup Sensor Sensor
 * @ingroup Device
 * @brief Environmental, light and motion sensor drivers (BME280, BME680,
 * LSM6DS3 and LTR559).
 */

/**
 * @defgroup DeviceGPIO GPIO
 * @ingroup Device
 * @brief GPIO expander drivers (TCA9555), and boards with them.
 */

/**
 * @defgroup Display Display
 * @ingroup Device
 * @brief Display controller drivers (ILI9341, ST7789, and the IT8951, SSD1677 and
 * UC8151 e-paper ones), boards with them, and SDL and DRM on a host.
 */

#pragma once
#include "dev/bme280.h"
#include "dev/bme680.h"
#include "dev/drm.h"
#include "dev/ft6236.h"
#include "dev/ili9341.h"
#include "dev/it8951.h"
#include "dev/lsm6ds3.h"
#include "dev/ltr559.h"
#include "dev/pimoroni/inkypack.h"
#include "dev/pimoroni/picodisplay.h"
#include "dev/pimoroni/presto.h"
#include "dev/pimoroni/qwstpad.h"
#include "dev/sdl.h"
#include "dev/ssd1677.h"
#include "dev/st7789.h"
#include "dev/stmpe610.h"
#include "dev/tca9555.h"
#include "dev/uc8151.h"
