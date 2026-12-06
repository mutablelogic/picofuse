#pragma once
#include <picofuse/fs/file.h>
#include <picofuse/fs/volume.h>
#include <picofuse/sys.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef PICOFUSE_FATFS
#include <ff.h>
#endif
#ifdef PICOFUSE_LITTLEFS
#include <lfs.h>
#endif

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

// The largest device block a volume takes: SD cards' and disk images' 512
// bytes on a Pico, and on a host, disks' 4 KB too
#ifdef SYSTEM_NAME_PICO
#define FS_VOLUME_SECTOR_MAX 512u
#else
#define FS_VOLUME_SECTOR_MAX 4096u
#endif

// LittleFS's lookahead, in bytes, each a bit for a free block
#define FS_LITTLEFS_LOOKAHEAD 128u

// LittleFS's attributes: a root's label, and when each file and directory was
// modified, as seconds since 1970 in UTC, an int64_t
#define FS_LITTLEFS_LABEL 'L'
#define FS_LITTLEFS_MODIFIED 'T'

///////////////////////////////////////////////////////////////////////////////
// TYPES

typedef struct fs_volume_backend_t fs_volume_backend_t;

#ifdef PICOFUSE_FATFS
typedef struct {
  FATFS fs;
  char path[3]; // its drive, such as "0:"
} _fs_fatfs_t;
#endif

#ifdef PICOFUSE_LITTLEFS
typedef struct {
  lfs_t lfs;
  struct lfs_config config;
  uint8_t read[FS_VOLUME_SECTOR_MAX];
  uint8_t prog[FS_VOLUME_SECTOR_MAX];
  uint32_t lookahead[FS_LITTLEFS_LOOKAHEAD / sizeof(uint32_t)];
} _fs_littlefs_t;
#endif

// An open file, or a directory being listed, in the pool
typedef struct {
  fs_volume_t *volume;  // NULL while it's free
  bool closed;          // its volume's been deinitialized: everything fails
  bool dir;
  sys_iostream_mode_t mode;
  char path[FS_PATH_MAX + 1];
  fs_file_t entry; // a directory's, for its callback
  union {
#ifdef PICOFUSE_FATFS
    FIL fil;
    struct {
      DIR dir;
      FILINFO info;
    } fatdir;
#endif
#ifdef PICOFUSE_LITTLEFS
    struct {
      lfs_file_t file;
      struct lfs_file_config config;
      struct lfs_attr attr;
      int64_t modified;
      uint8_t cache[FS_VOLUME_SECTOR_MAX];
    } lfile;
    struct {
      lfs_dir_t dir;
      struct lfs_info info;
    } ldir;
#endif
    uint8_t none;
  } state;
} fs_file_slot_t;

// A volume, in the pool: everything it needs, so nothing's allocated
struct fs_volume_t {
  const fs_volume_backend_t *backend; // NULL while it's free
  hw_block_t *block;
  uint32_t generation; // the device's medium when it was mounted
  size_t sector;       // the device's block size
  size_t erase;        // its blocks to an erase, 1 but for flash
  union {
#ifdef PICOFUSE_FATFS
    _fs_fatfs_t fat;
#endif
#ifdef PICOFUSE_LITTLEFS
    _fs_littlefs_t littlefs;
#endif
    uint8_t none;
  } state;
  _Alignas(uint32_t) uint8_t scratch[FS_VOLUME_SECTOR_MAX]; // a device block, for a while
};

// A filesystem, which a volume's calls go to with the module's mutex held,
// once it's checked the volume's not lost
struct fs_volume_backend_t {
  fs_volume_type_t type;

  // Mounts the device's filesystem, if it's this one, or formats the device
  // with it and mounts that; false otherwise
  bool (*mount)(fs_volume_t *volume);
  bool (*format)(fs_volume_t *volume);
  // Whether it can format the device, checked before it's wiped
  bool (*suits)(const fs_volume_t *volume);
  void (*unmount)(fs_volume_t *volume);

  bool (*label)(fs_volume_t *volume, char *label, size_t size);
  bool (*set_label)(fs_volume_t *volume, const char *label);
  bool (*space)(fs_volume_t *volume, uint64_t *total, uint64_t *free);

  // Paths are valid, and absolute: "/" is the root. A description has its
  // path set already, and is otherwise zero; a size of 4 GB or more is
  // UINT32_MAX.
  bool (*stat)(fs_volume_t *volume, const char *path, fs_file_t *file);
  bool (*mkdir)(fs_volume_t *volume, const char *path);
  bool (*remove)(fs_volume_t *volume, const char *path);
  bool (*move)(fs_volume_t *volume, const char *path, const char *new_path);

  // A file, with a mode that's valid: one larger than FS_FILE_SIZE_MAX isn't
  // opened, and a write's no more than what takes it to that
  bool (*open)(fs_file_slot_t *slot, const char *path, sys_iostream_mode_t mode);
  void (*close)(fs_file_slot_t *slot);
  size_t (*read)(fs_file_slot_t *slot, void *data, size_t n);
  size_t (*write)(fs_file_slot_t *slot, const void *data, size_t n);
  bool (*seek)(fs_file_slot_t *slot, uint32_t position); // within its size
  uint32_t (*tell)(fs_file_slot_t *slot);
  uint32_t (*size)(fs_file_slot_t *slot);

  // A directory: its next, described, with its path joined to the slot's
  // (_fs_path_join()), skipping those whose paths are too long: 1, or 0 at
  // its end, or -1 if it can't be read
  bool (*opendir)(fs_file_slot_t *slot);
  int (*readdir)(fs_file_slot_t *slot, fs_file_t *entry);
  void (*closedir)(fs_file_slot_t *slot);
};

///////////////////////////////////////////////////////////////////////////////
// BACKENDS

// volume.c refers to them weakly on a Pico (see FS_VOLUME_LINK_FAT())
#ifdef PICOFUSE_FATFS
extern const fs_volume_backend_t _fs_fatfs_backend;
#endif
#ifdef PICOFUSE_LITTLEFS
extern const fs_volume_backend_t _fs_littlefs_backend;
#endif

///////////////////////////////////////////////////////////////////////////////
// METHODS

// Whether the device's medium has gone, or changed, since it was mounted: a
// backend's reads and writes fail once it is, so it's not written to
bool _fs_volume_lost(const fs_volume_t *volume);

// The path of a name in a directory: false if it's too long, or "." or ".."
bool _fs_path_join(const char *dir, const char *name, char *path);

// A date from a local time, or seconds since 1970 in UTC, in the system's time
// zone; or the time now, as seconds since 1970 in UTC, or 0 if it's not set
void _fs_date_local(sys_date_t *date, unsigned year, unsigned month, unsigned day,
                    unsigned hours, unsigned minutes, unsigned seconds);
void _fs_date_utc(sys_date_t *date, int64_t seconds);
int64_t _fs_date_now(void);

// The module's mutex, which every call holds; and that, unless the volume's
// invalid or lost, when it's not held, and false
bool _fs_volume_lock(void);
void _fs_volume_unlock(void);
bool _fs_volume_take(fs_volume_t *volume);

// Closes the volume's open files, and ends its listings: from deinit
void _fs_file_close_all(fs_volume_t *volume);

// Reads, writes or erases count of the device's blocks from index, unless
// it's lost, or they're not all on it: with the device held, so its medium
// can't change meanwhile
bool _fs_volume_read(const fs_volume_t *volume, uint64_t index, void *data, size_t count);
bool _fs_volume_write(fs_volume_t *volume, uint64_t index, const void *data, size_t count);
bool _fs_volume_erase(fs_volume_t *volume, uint64_t index, size_t count);
