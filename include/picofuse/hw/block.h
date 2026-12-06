/**
 * @file block.h
 * @brief Generic block device interface.
 * @defgroup Block Block I/O
 * @ingroup Hardware
 *
 * A block-oriented read/write/erase abstraction: storage is addressed as
 * a fixed number of equally-sized blocks (@ref hw_block_count,
 * @ref hw_block_size), rather than a flat byte stream - the natural shape
 * for media that can only be written a block at a time and, for some
 * backends, must be explicitly erased before it can be rewritten at all
 * (@ref hw_block_erase). This module only provides that raw block
 * transport; it's meant to sit underneath higher-level systems that need
 * one - a filesystem - not to be used as a storage format in its own
 * right.
 *
 * @ref hw_block_t is a generic handle - @ref hw_block_read,
 * @ref hw_block_write, @ref hw_block_erase and @ref hw_block_deinit all
 * dispatch through a backend-supplied `hw_block_callbacks_t` (see
 * `src/picofuse/hw/block/private.h`), so the same four calls work
 * regardless of what's actually backing the handle: on-chip flash
 * (`hw/flash.h`'s @ref hw_block_init_flash), SD cards (`hw/sdcard.h`), block
 * devices and disk images on a host (hw_block_init_device()), and memory
 * (hw_block_init_arena()). Handles come from a small fixed-size pool
 * (@ref BLOCK_MAX_CAPACITY) with a fixed amount of backend-private state
 * embedded in each one (@ref BLOCK_CONTEXT_SIZE), not the heap.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "../sys/arena.h"

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

/**
 * @brief Maximum number of concurrently active block handles.
 * @ingroup Block
 *
 * Override by defining `BLOCK_MAX_CAPACITY` at compile time.
 */
#ifndef BLOCK_MAX_CAPACITY
#define BLOCK_MAX_CAPACITY 4u
#endif

/**
 * @brief Size in bytes of backend-private state embedded in each block handle.
 * @ingroup Block
 *
 * Override by defining `BLOCK_CONTEXT_SIZE` at compile time.
 */
#ifndef BLOCK_CONTEXT_SIZE
#define BLOCK_CONTEXT_SIZE 64u
#endif

///////////////////////////////////////////////////////////////////////////////
// TYPES

typedef struct hw_block_t hw_block_t;

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/** @name Lifecycle
 * @{ */

/**
 * @brief Open a block device, or a disk image, by its path.
 * @ingroup Block
 * @param path A block device, such as `/dev/sdb` or `/dev/mmcblk0` on Linux,
 * or `/dev/rdisk4` on macOS, or a disk image file.
 * @param write `true` to write to it as well, or `false` for reading only, when
 * writes fail.
 * @return The block device, or `NULL` if it can't be opened (it doesn't exist,
 * needs permission, or is mounted and opened to write), its size can't be
 * read, or the block pool is full. Always `NULL` on a Pico.
 *
 * A block device's blocks are its sectors, of the size it reports, and a disk
 * image's are 512 bytes, with any part block at its end left out. Erasing does
 * nothing and succeeds. Writes are flushed to the device by hw_block_deinit().
 *
 * Opening a disk usually needs root, or membership of the group which owns it
 * (`disk` on Linux, `operator` for reading on macOS). On Linux, a block device
 * opened to write is opened exclusively, so it fails while it's mounted; macOS
 * fails writes to a mounted disk (`diskutil unmountDisk` it first).
 */
hw_block_t *hw_block_init_device(const char *path, bool write);

/**
 * @defgroup BlockArena Arena
 * @ingroup Block
 * @brief Block devices in memory, from an arena or the heap.
 *
 * A RAM disk, for a filesystem which needn't outlive the program, or for
 * testing one: its blocks come from an arena (see sys/arena.h), such as
 * PSRAM's, or the heap.
 */

/**
 * @brief Make a block device in memory: a RAM disk.
 * @ingroup BlockArena
 * @param arena Where its memory comes from, such as sys_mem_psram(), or
 * `NULL` for the heap (sys_malloc()).
 * @param count How many blocks it has.
 * @param size Each block's size, in bytes, such as 512.
 * @return The block device, zeroed, or `NULL` if count or size is 0, there
 * isn't the memory, or the block pool is full.
 *
 * Erasing does nothing and succeeds. Its memory's freed by hw_block_deinit(),
 * and whatever was on it is gone.
 *
 * @code
 *   hw_block_t *disk = hw_block_init_arena(NULL, 256, 512); // 128 KB
 *   fs_volume_t *volume = fs_volume_format(disk, fs_volume_littlefs, NULL);
 * @endcode
 */
hw_block_t *hw_block_init_arena(sys_mem_arena_t *arena, size_t count, size_t size);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// PROPERTIES

/** @name Properties
 * @{ */

/**
 * @brief Return the number of addressable blocks.
 * @ingroup Block
 * @param block Block handle.
 * @return Number of blocks, or `0` when invalid, or when a removable device,
 * such as an SD card, has no medium.
 */
size_t hw_block_count(const hw_block_t *block);

/**
 * @brief Return which medium a removable device has.
 * @ingroup Block
 * @param block Block handle.
 * @return A number which changes each time a medium is inserted, such as an SD
 * card, or `0` when invalid, or for a device which can't be changed.
 *
 * Something which keeps state about what's on the device, such as a mounted
 * filesystem, takes it when it starts, and stops writing once it changes: the
 * medium may be another one, even if a card was swapped between polls.
 */
uint32_t hw_block_generation(const hw_block_t *block);

/**
 * @brief Return the block size in bytes.
 * @ingroup Block
 * @param block Block handle.
 * @return Block size in bytes, which is read and written at once, or `0` when
 * invalid.
 */
size_t hw_block_size(const hw_block_t *block);

/**
 * @brief Return how many bytes one erase clears.
 * @ingroup Block
 * @param block Block handle.
 * @return A multiple of @ref hw_block_size, which is larger where the device
 * erases more than it writes at once, as flash does, or `0` when invalid.
 */
size_t hw_block_erase_size(const hw_block_t *block);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// METHODS

/** @name Methods
 * @{ */

/**
 * @brief Read one block into @p dst.
 * @ingroup Block
 * @param block Block handle.
 * @param index Block index to read.
 * @param dst Destination buffer of at least @ref hw_block_size bytes.
 * @retval true Read succeeded.
 * @retval false Invalid arguments or backend failure.
 */
bool hw_block_read(const hw_block_t *block, size_t index, void *dst);

/**
 * @brief Erase the blocks of one erase, from @p index.
 * @ingroup Block
 * @param block Block handle.
 * @param index The first block of an erase: a multiple of
 * @ref hw_block_erase_size over @ref hw_block_size, which is any block where
 * they're the same.
 * @retval true Erase succeeded.
 * @retval false Invalid arguments, an index which isn't the first block of an
 * erase, or backend failure.
 *
 * Flash needs its blocks erased before they're written again, and other
 * devices don't, so erasing them does nothing.
 */
bool hw_block_erase(hw_block_t *block, size_t index);

/**
 * @brief Write one block from @p src.
 * @ingroup Block
 * @param block Block handle.
 * @param index Block index to write.
 * @param src Source buffer of at least @ref hw_block_size bytes.
 * @retval true Write succeeded.
 * @retval false Invalid arguments or backend failure.
 */
bool hw_block_write(hw_block_t *block, size_t index, const void *src);

/**
 * @brief Deinitialize a block handle.
 * @ingroup Block
 * @param block Block handle.
 */
void hw_block_deinit(hw_block_t *block);

/** @} */