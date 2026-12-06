/**
 * @file flash.h
 * @brief Flash storage helpers.
 * @defgroup Flash Flash
 * @ingroup Block
 *
 * A @ref Block backend for the Pico's own on-chip flash - the same
 * physical flash the running program itself is stored in, not an
 * external SPI/QSPI flash chip. @ref hw_block_init_flash reserves whole
 * erase sectors from whatever's left after the program image's own end
 * (`__flash_binary_end`) and any regions already reserved by an earlier
 * call, so it never overlaps the running program; @ref
 * hw_block_flash_get_capacity reports how much of that remaining space
 * is still available. Because it's the same flash the CPU executes from,
 * erasing/programming it takes the whole system offline for the
 * duration (see @ref hw_block_init_flash's own doc) - reading is
 * unaffected.
 *
 * Pico-only. On every other platform, @ref hw_block_init_flash always
 * returns `NULL` and @ref hw_block_flash_get_capacity always returns `0`
 * - there's no equivalent concept of "the program's own on-chip flash"
 * on a host OS.
 */
#pragma once
#include "block.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

///////////////////////////////////////////////////////////////////////////////
// METHODS

/** @name Methods
 * @{ */

/**
 * @brief Initialize a flash-backed block region.
 * @ingroup Flash
 *
 * Allocates a block region from the free flash area. Requested size is
 * rounded down to the flash erase-size granularity.
 *
 * @param size_bytes Requested region size in bytes.
 * @return A block descriptor on success, or `NULL` on failure.
 *
 * @note On Pico, `hw_block_erase()` and `hw_block_write()` work from either
 * core. The other core is stopped for each, by an interrupt (the Pico SDK's
 * multicore lockout), and waits in RAM until it's done. One which doesn't
 * take interrupts within a second, as in a long critical section, fails the
 * erase or write, which returns `false`. Call them from a thread, not an
 * interrupt.
 */
hw_block_t *hw_block_init_flash(size_t size_bytes);

/**
 * @brief Return the maximum currently available flash block size.
 * @ingroup Flash
 *
 * The returned value is aligned to the flash erase-size granularity.
 *
 * @return Maximum allocatable size in bytes.
 */
size_t hw_block_flash_get_capacity(void);

/** @} */