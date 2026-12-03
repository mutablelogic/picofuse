#include "private.h"
#include <lfs.h>
#include <string.h>

// LittleFS: its blocks are several of the device's, 4 KB at least, read and
// written a device block at a time

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

#define FS_LITTLEFS_BLOCK 4096u         // its blocks, unless the device's are larger
#define FS_LITTLEFS_BLOCK_MAX 65536u    // the largest it looks for, mounting
#define FS_LITTLEFS_LABEL 'L'           // the root's attribute with the label
#define FS_LITTLEFS_MAGIC "littlefs"    // at the start of its first blocks
#define FS_LITTLEFS_MAGIC_AT 8u         // after a revision and a tag

///////////////////////////////////////////////////////////////////////////////
// LITTLEFS'S BLOCK DEVICE

static int _fs_littlefs_read(const struct lfs_config *c, lfs_block_t block, lfs_off_t off,
                             void *buffer, lfs_size_t size) {
  fs_volume_t *volume = c->context;
  uint64_t index = (uint64_t)block * (c->block_size / volume->sector) + off / volume->sector;
  return _fs_volume_read(volume, index, buffer, size / volume->sector) ? LFS_ERR_OK : LFS_ERR_IO;
}

static int _fs_littlefs_prog(const struct lfs_config *c, lfs_block_t block, lfs_off_t off,
                             const void *buffer, lfs_size_t size) {
  fs_volume_t *volume = c->context;
  uint64_t index = (uint64_t)block * (c->block_size / volume->sector) + off / volume->sector;
  return _fs_volume_write(volume, index, buffer, size / volume->sector) ? LFS_ERR_OK : LFS_ERR_IO;
}

// Each of the device's blocks in it: nothing, for most but flash
static int _fs_littlefs_erase(const struct lfs_config *c, lfs_block_t block) {
  fs_volume_t *volume = c->context;
  size_t per = c->block_size / volume->sector;
  for (size_t i = 0; i < per; i++) {
    if (_fs_volume_lost(volume) || !hw_block_erase(volume->block, (size_t)block * per + i)) {
      return LFS_ERR_IO;
    }
  }
  return LFS_ERR_OK;
}

static int _fs_littlefs_sync(const struct lfs_config *c) {
  (void)c;
  return LFS_ERR_OK;
}

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

// Its configuration, for blocks of block_size bytes, and block_count of them,
// or 0 to read that from the superblock, with the volume's caches
static void _fs_littlefs_configure(fs_volume_t *volume, size_t block_size, size_t block_count) {
  _fs_littlefs_t *fs = &volume->state.littlefs;
  memset(fs, 0, sizeof(*fs));
  fs->config = (struct lfs_config){
      .context = volume,
      .read = _fs_littlefs_read,
      .prog = _fs_littlefs_prog,
      .erase = _fs_littlefs_erase,
      .sync = _fs_littlefs_sync,
      .read_size = (lfs_size_t)volume->sector,
      .prog_size = (lfs_size_t)volume->sector,
      .block_size = (lfs_size_t)block_size,
      .block_count = (lfs_size_t)block_count,
      .block_cycles = 500,
      .cache_size = (lfs_size_t)volume->sector,
      .lookahead_size = FS_LITTLEFS_LOOKAHEAD,
      .read_buffer = fs->read,
      .prog_buffer = fs->prog,
      .lookahead_buffer = fs->lookahead,
  };
}

// Whether the device block at index starts with LittleFS's magic
static bool _fs_littlefs_magic(const fs_volume_t *volume, uint8_t *buffer, size_t index) {
  return index < hw_block_count(volume->block) && _fs_volume_read(volume, index, buffer, 1) &&
         memcmp(buffer + FS_LITTLEFS_MAGIC_AT, FS_LITTLEFS_MAGIC, sizeof(FS_LITTLEFS_MAGIC) - 1) == 0;
}

// Mounted with blocks of block_size, if they're right
static bool _fs_littlefs_try(fs_volume_t *volume, size_t block_size) {
  _fs_littlefs_configure(volume, block_size, 0);
  _fs_littlefs_t *fs = &volume->state.littlefs;
  return lfs_mount(&fs->lfs, &fs->config) == LFS_ERR_OK;
}

///////////////////////////////////////////////////////////////////////////////
// BACKEND

// Its superblock's in its first two blocks, whose size it says: for each size
// they might be, it's mounted if either starts with the magic
static bool _fs_littlefs_mount(fs_volume_t *volume) {
  if (volume->sector < 2 * FS_LITTLEFS_MAGIC_AT) {
    return false;
  }
  uint8_t *buffer = volume->scratch;
  bool first = _fs_littlefs_magic(volume, buffer, 0);
  bool mounted = false;
  for (size_t size = volume->sector; !mounted && size <= FS_LITTLEFS_BLOCK_MAX; size *= 2) {
    if (first || _fs_littlefs_magic(volume, buffer, size / volume->sector)) {
      mounted = _fs_littlefs_try(volume, size);
    }
  }
  return mounted;
}

static bool _fs_littlefs_format(fs_volume_t *volume) {
  size_t block_size = volume->sector > FS_LITTLEFS_BLOCK ? volume->sector : FS_LITTLEFS_BLOCK;
  if (block_size % volume->sector != 0) {
    return false;
  }
  uint64_t bytes = (uint64_t)hw_block_count(volume->block) * volume->sector;
  uint64_t count = bytes / block_size;
  if (count < 2 || count > UINT32_MAX) {
    return false;
  }
  _fs_littlefs_configure(volume, block_size, (size_t)count);
  _fs_littlefs_t *fs = &volume->state.littlefs;
  return lfs_format(&fs->lfs, &fs->config) == LFS_ERR_OK &&
         lfs_mount(&fs->lfs, &fs->config) == LFS_ERR_OK;
}

// LittleFS writes what it changes as each call returns, so there's nothing
// left to write
static void _fs_littlefs_unmount(fs_volume_t *volume) {
  lfs_unmount(&volume->state.littlefs.lfs);
}

// The root's attribute, or none
static bool _fs_littlefs_label(fs_volume_t *volume, char *label, size_t size) {
  _fs_littlefs_t *fs = &volume->state.littlefs;
  char buf[FS_VOLUME_LABEL_MAX];
  lfs_ssize_t len = lfs_getattr(&fs->lfs, "/", FS_LITTLEFS_LABEL, buf, sizeof(buf));
  if (len == LFS_ERR_NOATTR) {
    len = 0;
  } else if (len < 0 || (size_t)len > sizeof(buf)) {
    return false;
  }
  if ((size_t)len >= size) {
    return false;
  }
  memcpy(label, buf, (size_t)len);
  label[len] = '\0';
  return true;
}

static bool _fs_littlefs_set_label(fs_volume_t *volume, const char *label) {
  _fs_littlefs_t *fs = &volume->state.littlefs;
  size_t len = strlen(label);
  if (len > FS_VOLUME_LABEL_MAX) {
    return false;
  }
  if (len == 0) {
    int err = lfs_removeattr(&fs->lfs, "/", FS_LITTLEFS_LABEL);
    return err == LFS_ERR_OK || err == LFS_ERR_NOATTR;
  }
  return lfs_setattr(&fs->lfs, "/", FS_LITTLEFS_LABEL, label, (lfs_size_t)len) == LFS_ERR_OK;
}

static bool _fs_littlefs_space(fs_volume_t *volume, uint64_t *total, uint64_t *free) {
  _fs_littlefs_t *fs = &volume->state.littlefs;
  struct lfs_fsinfo info;
  if (lfs_fs_stat(&fs->lfs, &info) != LFS_ERR_OK) {
    return false;
  }
  lfs_ssize_t used = lfs_fs_size(&fs->lfs);
  if (used < 0) {
    return false;
  }
  *total = (uint64_t)info.block_count * info.block_size;
  *free = (uint64_t)(info.block_count - (lfs_size_t)used) * info.block_size;
  return true;
}

const fs_volume_backend_t _fs_littlefs_backend = {
    .type = fs_volume_littlefs,
    .mount = _fs_littlefs_mount,
    .format = _fs_littlefs_format,
    .unmount = _fs_littlefs_unmount,
    .label = _fs_littlefs_label,
    .set_label = _fs_littlefs_set_label,
    .space = _fs_littlefs_space,
};
