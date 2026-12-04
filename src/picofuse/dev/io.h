#pragma once

// How long a driver's register transfer can take, in milliseconds, before
// it's given up on, so a device which holds the bus, such as by keeping SCL
// low, fails the call rather than stalling it, and whatever polls it, for ever.
// Only a Pico's I2C has a timeout: on SPI, and on Linux, it's ignored.
#define DEV_IO_TIMEOUT_MS 100u
