/**
 * @file hw.h
 * @brief Hardware abstraction headers for on-board peripherals.
 * @defgroup Hardware Hardware
 * @ingroup Picofuse
 *
 * The Hardware module provides cross-platform abstractions for on-board
 * peripherals such as GPIO and ADC.
 */
#pragma once
#include "hw/adc.h"
#include "hw/block.h"
#include "hw/buzzer.h"
#include "hw/deviceio.h"
#include "hw/flash.h"
#include "hw/gpio.h"
#include "hw/i2c.h"
#include "hw/i2s.h"
#include "hw/infrared.h"
#include "hw/init.h"
#include "hw/led.h"
#include "hw/memory.h"
#include "hw/pwm.h"
#include "hw/sdcard.h"
#include "hw/spi.h"
#include "hw/uart.h"
#include "hw/usb.h"
#include "hw/watchdog.h"
#include "hw/wifi.h"
