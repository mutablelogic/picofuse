/**
 * @file tca9555.h
 * @brief TI TCA9555 (and NXP PCA9555) 16-bit I2C GPIO expander.
 * @defgroup TCA9555 TCA9555
 * @ingroup DeviceGPIO
 *
 * Sixteen pins, as two ports of eight, each an input or an output. Bit n of
 * a 16-bit value is port 0's pin n for n < 8, and port 1's pin n - 8 after.
 * The chip's interrupt output isn't used, so inputs are read when they're
 * wanted, such as by a poll.
 */
#pragma once

#include <picofuse/hw.h>
#include <stdbool.h>
#include <stdint.h>

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

/**
 * @def DEV_TCA9555_I2C_ADDR
 * @ingroup TCA9555
 * @brief 7-bit I2C address with A0, A1 and A2 tied low. Each of them tied
 * high adds 1, 2 and 4, up to 0x27.
 */
#define DEV_TCA9555_I2C_ADDR 0x20

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief An opaque TCA9555 handle.
 * @ingroup TCA9555
 */
typedef struct dev_tca9555_t dev_tca9555_t;

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/** @name Lifecycle
 * @{ */

/**
 * @brief Initialize a TCA9555.
 * @ingroup TCA9555
 * @param device I2C device for the chip, such as from hw_i2c_init_default()
 * with its address. It isn't released by dev_tca9555_deinit().
 * @return A handle, or `NULL` if the chip doesn't answer, or isn't a TCA9555,
 * or there's no memory. Its pins are as they were: after power-on, every one
 * an input. It has no ID, so it's checked by writing its polarity registers,
 * which are put back as they were.
 */
dev_tca9555_t *dev_tca9555_init(hw_deviceio_t *device);

/**
 * @brief Release a TCA9555's handle. Its pins stay as they are.
 * @ingroup TCA9555
 * @param tca9555 The handle, or `NULL`.
 */
void dev_tca9555_deinit(dev_tca9555_t *tca9555);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// METHODS

/** @name Methods
 * @{ */

/**
 * @brief Set which pins are inputs, which inputs are inverted, and the
 * outputs' levels.
 * @ingroup TCA9555
 * @param tca9555 The handle.
 * @param inputs A bit set for each input. The others are outputs.
 * @param invert A bit set for each input read as 1 when its pin is low, such
 * as a button which connects it to ground.
 * @param outputs The outputs' levels, which are set before they're outputs.
 * @return `true`, or `false` if a transfer failed.
 */
bool dev_tca9555_configure(dev_tca9555_t *tca9555, uint16_t inputs,
                           uint16_t invert, uint16_t outputs);

/**
 * @brief Read every pin.
 * @ingroup TCA9555
 * @param tca9555 The handle.
 * @param value Set to the pins' levels, with inputs inverted as configured,
 * in one transfer.
 * @return `true`, or `false` if the transfer failed.
 */
bool dev_tca9555_read(dev_tca9555_t *tca9555, uint16_t *value);

/**
 * @brief Set some of the outputs, leaving the others as they are.
 * @ingroup TCA9555
 * @param tca9555 The handle.
 * @param mask A bit set for each output to set.
 * @param value Their levels.
 * @return `true`, or `false` if the transfer failed.
 */
bool dev_tca9555_write(dev_tca9555_t *tca9555, uint16_t mask, uint16_t value);

/** @} */
