#pragma once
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

// A volume, in the pool: everything it needs, so nothing's allocated
struct fs_volume_t {
  const fs_volume_backend_t *backend; // NULL while it's free
  hw_block_t *block;
  uint32_t generation; // the device's medium when it was mounted
  size_t sector;       // the device's block size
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
  void (*unmount)(fs_volume_t *volume);

  bool (*label)(fs_volume_t *volume, char *label, size_t size);
  bool (*set_label)(fs_volume_t *volume, const char *label);
  bool (*space)(fs_volume_t *volume, uint64_t *total, uint64_t *free);
};

///////////////////////////////////////////////////////////////////////////////
// BACKENDS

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

// Reads or writes count of the device's blocks from index, unless it's lost
bool _fs_volume_read(const fs_volume_t *volume, uint64_t index, void *data, size_t count);
bool _fs_volume_write(fs_volume_t *volume, uint64_t index, const void *data, size_t count);
