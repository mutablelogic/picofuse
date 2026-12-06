/**
 * @file volume.h
 * @brief Filesystem volumes on block devices.
 * @defgroup Volume Volumes
 * @ingroup Filesystem
 *
 * A filesystem on a block device (see hw/block.h), such as an SD card, a disk
 * image, or on-chip flash: FAT (FAT12, FAT16, FAT32 and exFAT, with or without
 * a partition table) through FatFs, and LittleFS. fs_volume_init() finds which
 * is on the device, and mounts it; fs_volume_format() makes one.
 *
 * On a Pico, a program has only the filesystems it names, once, in any of its
 * source files, with FS_VOLUME_LINK_FAT() and FS_VOLUME_LINK_LITTLEFS(). Those
 * it doesn't name aren't mounted or formatted, and take no flash: FatFs is
 * about 20 KB, and LittleFS about 15 KB. On a host, it has both. Each is built
 * with `PICOFUSE_FATFS` and `PICOFUSE_LITTLEFS`.
 *
 * @code
 *   FS_VOLUME_LINK_LITTLEFS();
 *
 *   fs_volume_t *volume = fs_volume_init(hw_block_init_flash(64 * 1024));
 * @endcode
 *
 * FAT is what cards come with, and what computers read: FAT32 up to 32 GB,
 * and exFAT above. LittleFS survives losing power while it's written, which
 * FAT doesn't, but only picofuse reads it.
 *
 * A volume on a removable device is lost once its medium's removed or changed
 * (hw_block_generation()), even if it's put back: every call on it then fails,
 * without touching the device, until it's deinitialized, and another volume
 * initialized on the device. Whatever wasn't written to it before is lost.
 * An SD card's callback (hw_sdcard_set_callback()) mustn't use a volume when
 * it's called from a read or write which fails, as that's from inside a
 * call on a volume, which would wait for itself: deinitialize the volume once
 * the card's removed, which is reported from hw_poll(), or from a thread of
 * your own.
 *
 * Volumes can be used from any thread: calls on them are made one at a time,
 * across all of them.
 *
 * @code
 *   fs_volume_t *volume = fs_volume_init(card);
 *   if (volume == NULL) {
 *     volume = fs_volume_format(card, fs_volume_fat, "PICOFUSE");
 *   }
 *   char label[FS_VOLUME_LABEL_SIZE];
 *   if (fs_volume_label(volume, label, sizeof(label))) {
 *     sys_printf("%s\n", label);
 *   }
 *   fs_volume_deinit(volume);
 * @endcode
 */
#pragma once
#include "../hw/block.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

/**
 * @brief How many volumes can be mounted at once.
 * @ingroup Volume
 *
 * Each takes a fixed amount of memory, not the heap: about 2 KB on a Pico.
 * Override by defining `FS_VOLUME_CAPACITY` at compile time, up to 4.
 */
#ifndef FS_VOLUME_CAPACITY
#define FS_VOLUME_CAPACITY 2u
#endif

/**
 * @brief The longest label, in bytes, without its terminating zero.
 * @ingroup Volume
 *
 * FAT's limit: 11 bytes, in code page 437. exFAT's is 11 characters, which
 * may take more bytes in UTF-8, so @ref FS_VOLUME_LABEL_SIZE allows for those.
 */
#define FS_VOLUME_LABEL_MAX 11u

/**
 * @brief The size of a buffer which holds any volume's label, with its
 * terminating zero.
 * @ingroup Volume
 */
#define FS_VOLUME_LABEL_SIZE 34u

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief A mounted filesystem.
 * @ingroup Volume
 */
typedef struct fs_volume_t fs_volume_t;

/**
 * @brief Which filesystem a volume has.
 * @ingroup Volume
 */
typedef enum {
  fs_volume_none = 0,     ///< None, or an invalid volume.
  fs_volume_fat = 1,      ///< FAT12, FAT16, FAT32 or exFAT, with FS_VOLUME_LINK_FAT().
  fs_volume_littlefs = 2, ///< LittleFS, with FS_VOLUME_LINK_LITTLEFS().
} fs_volume_type_t;

/**
 * @brief Links FAT into the program, on a Pico: once, outside a function, in
 * any source file. On a host, it's always linked.
 * @ingroup Volume
 */
#define FS_VOLUME_LINK_FAT() _FS_VOLUME_LINK(_fs_fatfs_backend)

/**
 * @brief Links LittleFS into the program, on a Pico: once, outside a function,
 * in any source file. On a host, it's always linked.
 * @ingroup Volume
 */
#define FS_VOLUME_LINK_LITTLEFS() _FS_VOLUME_LINK(_fs_littlefs_backend)

// A reference to a filesystem, which links it, kept by the compiler though
// nothing reads it
#define _FS_VOLUME_LINK(backend)                                                   \
  extern const struct fs_volume_backend_t backend;                                 \
  __attribute__((used)) static const struct fs_volume_backend_t *const             \
      _fs_volume_link##backend = &backend

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/** @name Lifecycle
 * @{ */

/**
 * @brief Mount the filesystem on a block device.
 * @ingroup Volume
 * @param block The device, which stays the caller's, and must outlive the
 * volume.
 * @return The volume, or `NULL` if there's no medium, no filesystem picofuse
 * is built with is on it, its blocks are larger than 512 bytes on a Pico (4 KB
 * on a host), a volume's mounted on it already, or @ref FS_VOLUME_CAPACITY
 * are mounted.
 *
 * FAT is looked for first, then LittleFS. A FAT filesystem which says it's
 * larger than the device isn't mounted, as writing to it would fail part way:
 * a card formatted for the wrong size, such as through a reader which got its
 * size wrong, needs formatting again.
 */
fs_volume_t *fs_volume_init(hw_block_t *block);

/**
 * @brief Make a filesystem on a block device, and mount it.
 * @ingroup Volume
 * @param block The device, which stays the caller's, and must outlive the
 * volume. Everything on it is lost.
 * @param type The filesystem: @ref fs_volume_fat, or @ref fs_volume_littlefs.
 * @param label Its label, or `NULL` or `""` for none.
 * @return The volume, or `NULL` if the type isn't one picofuse is built with,
 * the label's too long, the device can't be written, or has blocks which are
 * too large, a volume's mounted on it, @ref FS_VOLUME_CAPACITY are mounted,
 * or the label can't be set, such as a FAT label with characters FAT doesn't
 * allow, when the device is formatted without one.
 *
 * FAT is FAT12, FAT16 or FAT32 up to 32 GB, as suits its size, and exFAT
 * above, in one partition, as a card comes; LittleFS has 4 KB blocks, or the
 * device's, if they're larger.
 */
fs_volume_t *fs_volume_format(hw_block_t *block, fs_volume_type_t type, const char *label);

/**
 * @brief Unmount a volume.
 * @ingroup Volume
 * @param volume The volume, or `NULL`, when it does nothing.
 *
 * Once it's lost, nothing's written: what wasn't written before is lost.
 */
void fs_volume_deinit(fs_volume_t *volume);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// PROPERTIES

/** @name Properties
 * @{ */

/**
 * @brief Which filesystem a volume has.
 * @ingroup Volume
 * @param volume The volume.
 * @return Its type, or @ref fs_volume_none if it's `NULL`.
 */
fs_volume_type_t fs_volume_type(const fs_volume_t *volume);

/**
 * @brief A volume's label.
 * @ingroup Volume
 * @param volume The volume.
 * @param label Where it's put, in UTF-8: `""` if it has none.
 * @param size The size of @p label, which @ref FS_VOLUME_LABEL_SIZE is enough
 * for.
 * @return `false` if it's lost, can't be read, or doesn't fit.
 *
 * LittleFS has no label of its own: it's kept in an attribute of its root.
 */
bool fs_volume_label(fs_volume_t *volume, char *label, size_t size);

/**
 * @brief Set a volume's label.
 * @ingroup Volume
 * @param volume The volume.
 * @param label Its label, in UTF-8, of up to @ref FS_VOLUME_LABEL_MAX bytes
 * (exFAT: characters), or `NULL` or `""` to remove it.
 * @return `false` if it's lost, can't be written, or the label's too long, or,
 * on FAT, has characters it doesn't allow, such as `"`, `*`, `/`, `:` or
 * `?`. FAT labels are upper case.
 */
bool fs_volume_set_label(fs_volume_t *volume, const char *label);

/**
 * @brief A volume's size, and how much of it's free.
 * @ingroup Volume
 * @param volume The volume.
 * @param total Its size in bytes, for files and directories, or `NULL`.
 * @param free How many of those are free, or `NULL`.
 * @return `false` if it's lost, or can't be read.
 */
bool fs_volume_space(fs_volume_t *volume, uint64_t *total, uint64_t *free);

/** @} */
