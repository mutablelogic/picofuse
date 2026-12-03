/**
 * @file file.h
 * @brief Files and directories on volumes.
 * @defgroup File Files
 * @ingroup Filesystem
 *
 * Files on a volume (see volume.h) are opened as streams with fs_file_open(),
 * and read, written, sought and closed with sys_iostream_read(),
 * sys_iostream_write(), sys_iostream_seek() and sys_iostream_close(). What's
 * written is on the device once it's closed.
 *
 * Paths are absolute, from the volume's root, such as `/music/a.mp3`, with
 * `/` between names, of up to @ref FS_PATH_MAX bytes in UTF-8, without `.` or
 * `..`. A file or directory is described by an @ref fs_file_t, which
 * fs_file_stat() fills in, and fs_file_readdir() passes for each in a
 * directory.
 *
 * Files can be up to 2 GB (@ref FS_FILE_SIZE_MAX) on every filesystem, so
 * sizes and positions fit in 32 bits: larger ones, which FAT and exFAT allow,
 * are listed but can't be opened, and a write stops at 2 GB. FAT keeps when each was modified, in 2-second steps; LittleFS doesn't,
 * so picofuse keeps it in an attribute, and those it didn't write have none.
 *
 * Once a volume's deinitialized, or lost, its files' streams fail, and its
 * directories' listings end.
 *
 * @code
 *   sys_iostream_t *out = fs_file_open(volume, "/hello.txt",
 *       sys_iostream_event_write | sys_iostream_event_create | sys_iostream_event_truncate);
 *   sys_iostream_write(out, "hello\n", 6);
 *   sys_iostream_close(out);
 *
 *   static bool list(fs_volume_t *volume, const fs_file_t *file, void *userdata) {
 *     sys_printf("%s %s\n", file->path, file->dir ? "(dir)" : "");
 *     return true; // false to stop
 *   }
 *   fs_file_readdir(volume, "/", list, NULL);
 * @endcode
 */
#pragma once
#include "../sys/date.h"
#include "../sys/io.h"
#include "volume.h"
#include <stdbool.h>
#include <stdint.h>

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

/**
 * @brief The longest path, in bytes, without its terminating zero.
 * @ingroup File
 */
#define FS_PATH_MAX 255u

/**
 * @brief The largest file, in bytes: 2 GB less a byte.
 * @ingroup File
 */
#define FS_FILE_SIZE_MAX 0x7FFFFFFFu

/**
 * @brief How many files can be open, and directories listed, at once, across
 * all volumes.
 * @ingroup File
 *
 * Each takes a fixed amount of memory, not the heap: about 1 KB on a Pico.
 * Each open file also takes a stream (@ref SYS_IOSTREAM_CAPACITY). Override by
 * defining `FS_FILE_CAPACITY` at compile time.
 */
#ifndef FS_FILE_CAPACITY
#define FS_FILE_CAPACITY 4u
#endif

///////////////////////////////////////////////////////////////////////////////
// TYPES

/**
 * @brief A file or directory.
 * @ingroup File
 */
typedef struct {
  fs_volume_t *volume;         ///< Its volume.
  bool dir;                    ///< Whether it's a directory.
  char path[FS_PATH_MAX + 1];  ///< Its path, from the volume's root.
  uint32_t size;               ///< A file's size in bytes, or 0 for a directory: @c UINT32_MAX if it's 4 GB or more.
  sys_date_t modified;         ///< When it was modified, or zero if it's not known.
} fs_file_t;

/**
 * @brief Called for each file and directory in a directory.
 * @ingroup File
 * @param volume The volume.
 * @param file The file or directory, which is only valid until it returns.
 * @param userdata As given to fs_file_readdir().
 * @return `true` for the next, or `false` to stop.
 *
 * It may use the volume, such as to list a directory it finds, or open a
 * file, but changing the directory it's in may skip, or repeat, others.
 */
typedef bool (*fs_file_readdir_callback_t)(fs_volume_t *volume, const fs_file_t *file,
                                          void *userdata);

///////////////////////////////////////////////////////////////////////////////
// FILES

/** @name Files
 * @{ */

/**
 * @brief Open a file as a stream.
 * @ingroup File
 * @param volume The volume.
 * @param path The file's path.
 * @param mode @ref sys_iostream_event_read, @ref sys_iostream_event_write, or
 * both, OR'd; and to write, with @ref sys_iostream_event_create to make it if
 * it doesn't exist, @ref sys_iostream_event_truncate to empty it, or
 * @ref sys_iostream_event_append to write at its end (see sys_file_open()).
 * @return The stream, or `NULL` if it doesn't exist and isn't made, is a
 * directory, is larger than @ref FS_FILE_SIZE_MAX, the mode isn't one of those, the volume's lost, or
 * @ref FS_FILE_CAPACITY files are open, or every stream is.
 *
 * Reads and writes don't wait for anything but the device; a write stops at
 * @ref FS_FILE_SIZE_MAX. A file can be sought to anywhere up to its end; sys_iostream_set_callback() fails, as a
 * file's always ready. Close it with sys_iostream_close().
 */
sys_iostream_t *fs_file_open(fs_volume_t *volume, const char *path, sys_iostream_mode_t mode);

/** @} */

///////////////////////////////////////////////////////////////////////////////
// DIRECTORIES

/** @name Directories
 * @{ */

/**
 * @brief Describe a file or directory.
 * @ingroup File
 * @param volume The volume.
 * @param path Its path: `/` is the root.
 * @param file Where it's described.
 * @return `false` if it doesn't exist, the path isn't valid, or the volume's
 * lost.
 */
bool fs_file_stat(fs_volume_t *volume, const char *path, fs_file_t *file);

/**
 * @brief List a directory.
 * @ingroup File
 * @param volume The volume.
 * @param path The directory's path.
 * @param callback Called for each file and directory in it, in the order
 * they're stored, without `.` and `..`, or those whose paths would be longer
 * than @ref FS_PATH_MAX.
 * @param userdata Passed to @p callback.
 * @return `false` if it isn't a directory, the volume's lost, reading it
 * fails, or @ref FS_FILE_CAPACITY files are open; `true` once it's listed,
 * or the callback stops it.
 */
bool fs_file_readdir(fs_volume_t *volume, const char *path,
                     fs_file_readdir_callback_t callback, void *userdata);

/**
 * @brief Make a directory.
 * @ingroup File
 * @param volume The volume.
 * @param path Its path, whose parent exists.
 * @param file Where it's described, or `NULL`.
 * @return `false` if something's there already, its parent isn't a directory,
 * the path isn't valid, or the volume's lost.
 */
bool fs_file_mkdir(fs_volume_t *volume, const char *path, fs_file_t *file);

/**
 * @brief Remove a file, or an empty directory.
 * @ingroup File
 * @param volume The volume.
 * @param path Its path.
 * @param file Where what was removed is described, or `NULL`.
 * @return `false` if it doesn't exist, is a directory which isn't empty, is
 * the root, or the volume's lost.
 */
bool fs_file_remove(fs_volume_t *volume, const char *path, fs_file_t *file);

/**
 * @brief Move, or rename, a file or directory.
 * @ingroup File
 * @param volume The volume.
 * @param path Its path.
 * @param new_path Where it's moved to, which mustn't exist, in a directory
 * which does.
 * @param file Where it's described, at its new path, or `NULL`.
 * @return `false` if it doesn't exist, something's at @p new_path, a
 * directory would be moved into itself, or the volume's lost.
 */
bool fs_file_move(fs_volume_t *volume, const char *path, const char *new_path,
                  fs_file_t *file);

/** @} */
