#include "private.h"
#include <lfs.h>
#include <string.h>

// LittleFS: its blocks are several of the device's, 4 KB at least, and whole
// erases, read and written a device block at a time

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

#define FS_LITTLEFS_BLOCK 4096u         // its blocks, unless the device's are larger
#define FS_LITTLEFS_BLOCK_MAX 65536u    // the largest it looks for, mounting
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

// The erases in it: nothing, for most but flash
static int _fs_littlefs_erase(const struct lfs_config *c, lfs_block_t block) {
  fs_volume_t *volume = c->context;
  size_t per = c->block_size / volume->sector;
  return _fs_volume_erase(volume, (uint64_t)block * per, per) ? LFS_ERR_OK : LFS_ERR_IO;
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

// When it was modified, from its attribute, if it has one
static void _fs_littlefs_modified(fs_volume_t *volume, const char *path, fs_file_t *file) {
  int64_t seconds = 0;
  if (lfs_getattr(&volume->state.littlefs.lfs, path, FS_LITTLEFS_MODIFIED, &seconds,
                  sizeof(seconds)) == (lfs_ssize_t)sizeof(seconds) &&
      seconds != 0) {
    _fs_date_utc(&file->modified, seconds);
  }
}

static void _fs_littlefs_describe(fs_volume_t *volume, const struct lfs_info *info,
                                  const char *path, fs_file_t *file) {
  file->dir = info->type == LFS_TYPE_DIR;
  file->size = file->dir ? 0 : (uint32_t)info->size;
  _fs_littlefs_modified(volume, path, file);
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
  size_t erase = volume->sector * volume->erase;
  for (size_t size = erase; !mounted && size <= FS_LITTLEFS_BLOCK_MAX; size *= 2) {
    if (first || _fs_littlefs_magic(volume, buffer, size / volume->sector)) {
      mounted = _fs_littlefs_try(volume, size);
    }
  }
  return mounted;
}

// Its blocks for a format: at least an erase, and two of them or more
static bool _fs_littlefs_geometry(const fs_volume_t *volume, size_t *block_size, size_t *count) {
  size_t erase = volume->sector * volume->erase;
  size_t size = erase > FS_LITTLEFS_BLOCK ? erase : FS_LITTLEFS_BLOCK;
  uint64_t blocks = (uint64_t)hw_block_count(volume->block) * volume->sector / size;
  if (volume->sector < 2 * FS_LITTLEFS_MAGIC_AT || size % erase != 0 || blocks < 2 ||
      blocks > UINT32_MAX) {
    return false;
  }
  *block_size = size;
  *count = (size_t)blocks;
  return true;
}

static bool _fs_littlefs_suits(const fs_volume_t *volume) {
  size_t block_size, count;
  return _fs_littlefs_geometry(volume, &block_size, &count);
}

static bool _fs_littlefs_format(fs_volume_t *volume) {
  size_t block_size, count;
  if (!_fs_littlefs_geometry(volume, &block_size, &count)) {
    return false;
  }
  _fs_littlefs_configure(volume, block_size, count);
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

static bool _fs_littlefs_stat(fs_volume_t *volume, const char *path, fs_file_t *file) {
  struct lfs_info info;
  if (lfs_stat(&volume->state.littlefs.lfs, path, &info) != LFS_ERR_OK) {
    return false;
  }
  _fs_littlefs_describe(volume, &info, path, file);
  return true;
}

// With when it was made, if the clock's set
static bool _fs_littlefs_mkdir(fs_volume_t *volume, const char *path) {
  lfs_t *lfs = &volume->state.littlefs.lfs;
  if (lfs_mkdir(lfs, path) != LFS_ERR_OK) {
    return false;
  }
  int64_t now = _fs_date_now();
  if (now != 0) {
    lfs_setattr(lfs, path, FS_LITTLEFS_MODIFIED, &now, sizeof(now));
  }
  return true;
}

// Not a directory with anything in it
static bool _fs_littlefs_remove(fs_volume_t *volume, const char *path) {
  return lfs_remove(&volume->state.littlefs.lfs, path) == LFS_ERR_OK;
}

// Which would replace what's at new_path, so that's checked first
static bool _fs_littlefs_move(fs_volume_t *volume, const char *path, const char *new_path) {
  return lfs_rename(&volume->state.littlefs.lfs, path, new_path) == LFS_ERR_OK;
}

// With its attribute for when it was modified, which is read when it's opened
// to read, and written as it's closed, if it's been changed: so it's the time
// it was opened to write
static bool _fs_littlefs_file_open(fs_file_slot_t *slot, const char *path, sys_iostream_mode_t mode) {
  lfs_t *lfs = &slot->volume->state.littlefs.lfs;
  __typeof__(slot->state.lfile) *lfile = &slot->state.lfile;
  lfile->attr = (struct lfs_attr){
      .type = FS_LITTLEFS_MODIFIED, .buffer = &lfile->modified, .size = sizeof(lfile->modified)};
  lfile->config = (struct lfs_file_config){
      .buffer = lfile->cache, .attrs = &lfile->attr, .attr_count = 1};
  bool read = (mode & sys_iostream_event_read) != 0, write = (mode & sys_iostream_event_write) != 0;
  int flags = (read && write ? LFS_O_RDWR : write ? LFS_O_WRONLY : LFS_O_RDONLY) |
              ((mode & sys_iostream_event_create) ? LFS_O_CREAT : 0) |
              ((mode & sys_iostream_event_truncate) ? LFS_O_TRUNC : 0) |
              ((mode & sys_iostream_event_append) ? LFS_O_APPEND : 0);
  if (lfs_file_opencfg(lfs, &lfile->file, path, flags, &lfile->config) != LFS_ERR_OK) {
    return false;
  }
  if (write) {
    lfile->modified = _fs_date_now();
  }
  return true;
}

static void _fs_littlefs_file_close(fs_file_slot_t *slot) {
  lfs_file_close(&slot->volume->state.littlefs.lfs, &slot->state.lfile.file);
}

static size_t _fs_littlefs_file_read(fs_file_slot_t *slot, void *data, size_t n) {
  lfs_ssize_t read = lfs_file_read(&slot->volume->state.littlefs.lfs, &slot->state.lfile.file,
                                   data, (lfs_size_t)n);
  return read > 0 ? (size_t)read : 0;
}

static size_t _fs_littlefs_file_write(fs_file_slot_t *slot, const void *data, size_t n) {
  lfs_ssize_t written = lfs_file_write(&slot->volume->state.littlefs.lfs, &slot->state.lfile.file,
                                       data, (lfs_size_t)n);
  return written > 0 ? (size_t)written : 0;
}

static bool _fs_littlefs_file_seek(fs_file_slot_t *slot, uint32_t position) {
  return lfs_file_seek(&slot->volume->state.littlefs.lfs, &slot->state.lfile.file,
                       (lfs_soff_t)position, LFS_SEEK_SET) >= 0;
}

static uint32_t _fs_littlefs_file_tell(fs_file_slot_t *slot) {
  lfs_soff_t at = lfs_file_tell(&slot->volume->state.littlefs.lfs, &slot->state.lfile.file);
  return at > 0 ? (uint32_t)at : 0;
}

static uint32_t _fs_littlefs_file_size(fs_file_slot_t *slot) {
  lfs_soff_t size = lfs_file_size(&slot->volume->state.littlefs.lfs, &slot->state.lfile.file);
  return size > 0 ? (uint32_t)size : 0;
}

static bool _fs_littlefs_opendir(fs_file_slot_t *slot) {
  return lfs_dir_open(&slot->volume->state.littlefs.lfs, &slot->state.ldir.dir, slot->path) ==
         LFS_ERR_OK;
}

static int _fs_littlefs_readdir(fs_file_slot_t *slot, fs_file_t *entry) {
  struct lfs_info *info = &slot->state.ldir.info;
  while (true) {
    int next = lfs_dir_read(&slot->volume->state.littlefs.lfs, &slot->state.ldir.dir, info);
    if (next <= 0) {
      return next < 0 ? -1 : 0;
    }
    if (_fs_path_join(slot->path, info->name, entry->path)) {
      _fs_littlefs_describe(slot->volume, info, entry->path, entry);
      return 1;
    }
  }
}

static void _fs_littlefs_closedir(fs_file_slot_t *slot) {
  lfs_dir_close(&slot->volume->state.littlefs.lfs, &slot->state.ldir.dir);
}

const fs_volume_backend_t _fs_littlefs_backend = {
    .type = fs_volume_littlefs,
    .mount = _fs_littlefs_mount,
    .format = _fs_littlefs_format,
    .suits = _fs_littlefs_suits,
    .unmount = _fs_littlefs_unmount,
    .label = _fs_littlefs_label,
    .set_label = _fs_littlefs_set_label,
    .space = _fs_littlefs_space,
    .stat = _fs_littlefs_stat,
    .mkdir = _fs_littlefs_mkdir,
    .remove = _fs_littlefs_remove,
    .move = _fs_littlefs_move,
    .open = _fs_littlefs_file_open,
    .close = _fs_littlefs_file_close,
    .read = _fs_littlefs_file_read,
    .write = _fs_littlefs_file_write,
    .seek = _fs_littlefs_file_seek,
    .tell = _fs_littlefs_file_tell,
    .size = _fs_littlefs_file_size,
    .opendir = _fs_littlefs_opendir,
    .readdir = _fs_littlefs_readdir,
    .closedir = _fs_littlefs_closedir,
};
