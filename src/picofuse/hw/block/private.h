#pragma once

#include <picofuse/hw/block.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

///////////////////////////////////////////////////////////////////////////////
// TYPES

typedef struct hw_block_callbacks_t {
  bool (*read)(const hw_block_t *block, void *userdata, size_t index,
               void *dst);
  bool (*erase)(hw_block_t *block, void *userdata, size_t index);
  bool (*write)(hw_block_t *block, void *userdata, size_t index,
                const void *src);
  void (*deinit)(hw_block_t *block, void *userdata);
  // Optional: called from hw_poll(), from any core, for a device which checks
  // itself, such as an SD card for removal and insertion. The device must not
  // be deinitialised while hw_poll() runs.
  void (*poll)(hw_block_t *block, void *userdata);
  // Optional: for a removable device, holds it, so its medium doesn't change
  // until it's released, while the thread holding it still reads and writes
  // it - an SD card's SPI device, which polling needs too
  bool (*hold)(hw_block_t *block, void *userdata);
  void (*release)(hw_block_t *block, void *userdata);
} hw_block_callbacks_t;

struct hw_block_t {
  const hw_block_callbacks_t *callbacks;
  void *userdata;
  size_t count; // read and written atomically, as a removable device's changes
  uint32_t generation; // atomic: changed each time a removable device's medium is
  size_t size;
  size_t erase_size; // how many bytes an erase clears, a multiple of size
  _Alignas(max_align_t) uint8_t context[BLOCK_CONTEXT_SIZE];
};

/**
 * @brief Claim a block handle from the fixed pool.
 *
 * The returned handle has a zeroed context buffer. @p callbacks must stay
 * valid until hw_block_deinit() releases the handle. @p count may be 0, for a
 * removable device without a medium.
 */
hw_block_t *_hw_block_alloc_handle(const hw_block_callbacks_t *callbacks,
                                   void *userdata, size_t count, size_t size);

/** @brief Set how many bytes one erase clears, a multiple of the block size,
 * for a device whose erases are larger than its reads and writes, such as
 * flash. It's the block size otherwise. False if it's not a multiple. */
bool _hw_block_set_erase_size(hw_block_t *block, size_t erase_size);

/** @brief Return a block handle's backend-private context, or NULL when the
 * handle is invalid. */
void *_hw_block_context(const hw_block_t *block);

/** @brief Hold a device, so its medium, and generation, don't change until
 * it's released: re-entrant, for the thread holding it, which can still read,
 * write and erase it. A device which isn't removable is always held. */
bool _hw_block_hold(hw_block_t *block);
void _hw_block_release(hw_block_t *block);

/** @brief Calls each block device's poll callback: from hw_poll(). */
void _hw_block_poll(void);