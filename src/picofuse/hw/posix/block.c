// Offsets past 2 GB on 32-bit Linux
#define _FILE_OFFSET_BITS 64

#include "../block/private.h"
#include <fcntl.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <stdint.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__linux__)
#include <linux/fs.h>
#elif defined(__APPLE__)
#include <sys/disk.h>
#endif

// A block device or disk image, by its path, read and written with pread()
// and pwrite(), which don't share a file position, so need no lock.

#define IMAGE_BLOCK_SIZE 512u

///////////////////////////////////////////////////////////////////////////////
// TYPES

typedef struct {
  int fd;
  bool write;
} _hw_block_device_t;

_Static_assert(sizeof(_hw_block_device_t) <= BLOCK_CONTEXT_SIZE,
               "_hw_block_device_t too large for hw_block_t's embedded context");

///////////////////////////////////////////////////////////////////////////////
// FORWARD DECLARATIONS

static bool _hw_block_device_read(const hw_block_t *block, void *userdata, size_t index,
                                  void *dst);
static bool _hw_block_device_erase(hw_block_t *block, void *userdata, size_t index);
static bool _hw_block_device_write(hw_block_t *block, void *userdata, size_t index,
                                   const void *src);
static void _hw_block_device_deinit(hw_block_t *block, void *userdata);

static const hw_block_callbacks_t _hw_block_device_callbacks = {
    .read = _hw_block_device_read,
    .erase = _hw_block_device_erase,
    .write = _hw_block_device_write,
    .deinit = _hw_block_device_deinit,
};

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

static _hw_block_device_t *_hw_block_device_context(const hw_block_t *block) {
  _hw_block_device_t *device = _hw_block_context(block);
  return device != NULL && block->callbacks == &_hw_block_device_callbacks ? device : NULL;
}

// A number of blocks, or false if size_t can't hold it (over 2 TiB of
// 512-byte blocks, on 32-bit Linux)
static bool _hw_block_device_count(uint64_t blocks, size_t *count) {
  if (blocks > SIZE_MAX) {
    return false;
  }
  *count = (size_t)blocks;
  return true;
}

// Its blocks and their size: a disk's sectors, or a disk image's 512 bytes
static bool _hw_block_device_geometry(int fd, size_t *count, size_t *size) {
  struct stat st;
  if (fstat(fd, &st) != 0) {
    return false;
  }
  if (S_ISREG(st.st_mode)) {
    *size = IMAGE_BLOCK_SIZE;
    return _hw_block_device_count((uint64_t)st.st_size / IMAGE_BLOCK_SIZE, count);
  }
  if (!S_ISBLK(st.st_mode) && !S_ISCHR(st.st_mode)) {
    return false;
  }
#if defined(__linux__)
  int sector = 0;
  uint64_t bytes = 0;
  if (ioctl(fd, BLKSSZGET, &sector) != 0 || ioctl(fd, BLKGETSIZE64, &bytes) != 0 || sector <= 0) {
    return false;
  }
  *size = (size_t)sector;
  return _hw_block_device_count(bytes / (uint64_t)sector, count);
#elif defined(__APPLE__)
  uint32_t sector = 0;
  uint64_t blocks = 0;
  if (ioctl(fd, DKIOCGETBLOCKSIZE, &sector) != 0 || ioctl(fd, DKIOCGETBLOCKCOUNT, &blocks) != 0 ||
      sector == 0) {
    return false;
  }
  *size = sector;
  return _hw_block_device_count(blocks, count);
#else
  return false;
#endif
}

// A block's offset, or false if it's past the end
static bool _hw_block_device_offset(const hw_block_t *block, size_t index, off_t *offset) {
  if (index >= block->count) {
    return false;
  }
  *offset = (off_t)index * (off_t)block->size;
  return true;
}

static bool _hw_block_device_read(const hw_block_t *block, void *userdata, size_t index,
                                  void *dst) {
  (void)userdata;
  _hw_block_device_t *device = _hw_block_device_context(block);
  off_t offset;
  if (device == NULL || !_hw_block_device_offset(block, index, &offset)) {
    return false;
  }
  return pread(device->fd, dst, block->size, offset) == (ssize_t)block->size;
}

static bool _hw_block_device_erase(hw_block_t *block, void *userdata, size_t index) {
  (void)userdata;
  return _hw_block_device_context(block) != NULL && index < block->count;
}

static bool _hw_block_device_write(hw_block_t *block, void *userdata, size_t index,
                                   const void *src) {
  (void)userdata;
  _hw_block_device_t *device = _hw_block_device_context(block);
  off_t offset;
  if (device == NULL || !device->write || !_hw_block_device_offset(block, index, &offset)) {
    return false;
  }
  return pwrite(device->fd, src, block->size, offset) == (ssize_t)block->size;
}

static void _hw_block_device_deinit(hw_block_t *block, void *userdata) {
  (void)userdata;
  _hw_block_device_t *device = _hw_block_device_context(block);
  if (device == NULL) {
    return;
  }
  if (device->write) {
    fsync(device->fd);
  }
  close(device->fd);
  device->fd = -1;
}

///////////////////////////////////////////////////////////////////////////////
// PUBLIC METHODS

hw_block_t *hw_block_init_device(const char *path, bool write) {
  if (path == NULL || path[0] == '\0') {
    return NULL;
  }
  int fd = open(path, (write ? O_RDWR : O_RDONLY) | O_CLOEXEC);
  if (fd < 0) {
    sys_debugf("block", "can't open %s", path);
    return NULL;
  }

#if defined(__linux__)
  // A disk opened to write, exclusively, which fails while it's mounted
  struct stat st;
  if (write && fstat(fd, &st) == 0 && S_ISBLK(st.st_mode)) {
    int exclusive = open(path, O_RDWR | O_EXCL | O_CLOEXEC);
    close(fd);
    if (exclusive < 0) {
      sys_debugf("block", "can't open %s to write: is it mounted?", path);
      return NULL;
    }
    fd = exclusive;
  }
#endif

  size_t count = 0, size = 0;
  if (!_hw_block_device_geometry(fd, &count, &size)) {
    sys_debugf("block", "can't read the size of %s", path);
    close(fd);
    return NULL;
  }
  hw_block_t *block = _hw_block_alloc_handle(&_hw_block_device_callbacks, NULL, count, size);
  if (block == NULL) {
    close(fd);
    return NULL;
  }
  _hw_block_device_t *device = _hw_block_context(block);
  device->fd = fd;
  device->write = write;
  return block;
}
