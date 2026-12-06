#include "../hw/block/private.h"
#include "private.h"
#include <string.h>

// What's cleared at the start of a device before it's formatted: anything
// that says another filesystem's there, which mounting would find before the
// new one - a partition table, a FAT boot sector, or LittleFS's first blocks,
// of up to 32 KB
#define FS_VOLUME_WIPE_BYTES (64u * 1024u)

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

// Weak on a Pico, so a filesystem's code is linked only when the program refers
// to it as well, with FS_VOLUME_LINK_FAT() or FS_VOLUME_LINK_LITTLEFS(), and is
// NULL otherwise. A host links both: macOS's linker can't leave a weak
// reference to an archive's symbol unresolved.
#ifdef SYSTEM_NAME_PICO
#ifdef PICOFUSE_FATFS
#pragma weak _fs_fatfs_backend
#endif
#ifdef PICOFUSE_LITTLEFS
#pragma weak _fs_littlefs_backend
#endif
#endif

// The filesystems mounting looks for, in order: FAT first, as a card that's
// been LittleFS keeps some of it until it's overwritten, while LittleFS, and
// formatting, overwrite FAT's partition table and boot sector. On a Pico, each
// is NULL unless the program links it (see FS_VOLUME_LINK_FAT()).
static const fs_volume_backend_t *const _fs_volume_backends[] = {
#ifdef PICOFUSE_FATFS
    &_fs_fatfs_backend,
#endif
#ifdef PICOFUSE_LITTLEFS
    &_fs_littlefs_backend,
#endif
    NULL, // so it's never empty
};
#define FS_VOLUME_BACKENDS (sizeof(_fs_volume_backends) / sizeof(_fs_volume_backends[0]))

// The volumes, and the mutex every call on them holds, made when it's first
// needed: one at a time, as FatFs's buffer for long names is shared
static fs_volume_t _fs_volume_pool[FS_VOLUME_CAPACITY];
static sys_mutex_t *_fs_volume_mutex = NULL;

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

bool _fs_volume_lost(const fs_volume_t *volume) {
  return hw_block_generation(volume->block) != volume->generation ||
         hw_block_count(volume->block) == 0;
}

// What a read, write or erase does to each block
typedef enum { _fs_volume_reading, _fs_volume_writing, _fs_volume_erasing } _fs_volume_io_t;

// Count blocks from index, all on the device, with it held, so its medium
// can't change between checking it's not lost and using it
static bool _fs_volume_io(const fs_volume_t *volume, _fs_volume_io_t io, uint64_t index,
                          uint8_t *data, size_t count) {
  hw_block_t *block = volume->block;
  if (!_hw_block_hold(block)) {
    return false;
  }
  uint64_t blocks = hw_block_count(block);
  bool ok = !_fs_volume_lost(volume) && index <= blocks && count <= blocks - index;
  size_t step = io == _fs_volume_erasing ? volume->erase : 1;
  ok = ok && index % step == 0 && count % step == 0;
  for (size_t i = 0; ok && i < count; i += step) {
    size_t at = (size_t)(index + i); // within the device, so a size_t
    switch (io) {
    case _fs_volume_reading:
      ok = hw_block_read(block, at, data + i * volume->sector);
      break;
    case _fs_volume_writing:
      ok = hw_block_write(block, at, data + i * volume->sector);
      break;
    case _fs_volume_erasing:
      ok = hw_block_erase(block, at);
      break;
    }
  }
  _hw_block_release(block);
  return ok;
}

bool _fs_volume_read(const fs_volume_t *volume, uint64_t index, void *data, size_t count) {
  return _fs_volume_io(volume, _fs_volume_reading, index, data, count);
}

bool _fs_volume_write(fs_volume_t *volume, uint64_t index, const void *data, size_t count) {
  return _fs_volume_io(volume, _fs_volume_writing, index, (uint8_t *)data, count);
}

// Whole erases: index and count are multiples of the volume's erase
bool _fs_volume_erase(fs_volume_t *volume, uint64_t index, size_t count) {
  return _fs_volume_io(volume, _fs_volume_erasing, index, NULL, count);
}

// The module's mutex, held, made by whichever thread gets here first
bool _fs_volume_lock(void) {
  sys_mutex_t *mutex = __atomic_load_n(&_fs_volume_mutex, __ATOMIC_ACQUIRE);
  if (mutex == NULL) {
    sys_mutex_t *made = sys_mutex_init();
    if (made == NULL) {
      return false;
    }
    if (__atomic_compare_exchange_n(&_fs_volume_mutex, &mutex, made, false, __ATOMIC_ACQ_REL,
                                    __ATOMIC_ACQUIRE)) {
      mutex = made;
    } else {
      sys_mutex_deinit(made); // another thread's was first
    }
  }
  return sys_mutex_lock(mutex);
}

void _fs_volume_unlock(void) { sys_mutex_unlock(_fs_volume_mutex); }

// A volume from the pool for the device, with the mutex held, not yet mounted:
// the medium's taken first, so one that's changed while it's mounted is
// noticed. NULL if there's no medium, its blocks are too large, it's mounted
// already, or the pool's full.
static fs_volume_t *_fs_volume_alloc(hw_block_t *block, const fs_volume_backend_t *backend) {
  size_t sector = hw_block_size(block);
  if (hw_block_count(block) == 0 || sector == 0 || sector > FS_VOLUME_SECTOR_MAX) {
    return NULL;
  }
  for (size_t i = 0; i < FS_VOLUME_CAPACITY; i++) {
    if (_fs_volume_pool[i].backend != NULL && _fs_volume_pool[i].block == block) {
      return NULL; // mounted already: each would have its own caches
    }
  }
  for (size_t i = 0; i < FS_VOLUME_CAPACITY; i++) {
    fs_volume_t *volume = &_fs_volume_pool[i];
    if (volume->backend == NULL) {
      memset(volume, 0, sizeof(*volume));
      volume->backend = backend;
      volume->block = block;
      volume->generation = hw_block_generation(block);
      volume->sector = sector;
      volume->erase = hw_block_erase_size(block) / sector;
      return volume;
    }
  }
  return NULL;
}

static void _fs_volume_free(fs_volume_t *volume) { volume->backend = NULL; }

// Clears the start of the device, a whole erase at a time, erased first, as
// flash needs
static bool _fs_volume_wipe(fs_volume_t *volume) {
  memset(volume->scratch, 0, volume->sector);
  size_t count = hw_block_count(volume->block);
  size_t blocks = (FS_VOLUME_WIPE_BYTES + volume->sector - 1) / volume->sector;
  for (size_t i = 0; i < blocks && i + volume->erase <= count; i += volume->erase) {
    if (!_fs_volume_erase(volume, i, volume->erase)) {
      return false;
    }
    for (size_t j = i; j < i + volume->erase; j++) {
      if (!_fs_volume_write(volume, j, volume->scratch, 1)) {
        return false;
      }
    }
  }
  return true;
}

// Takes the mutex, unless the volume's invalid, or lost: false then
bool _fs_volume_take(fs_volume_t *volume) {
  if (volume == NULL || !_fs_volume_lock()) {
    return false;
  }
  if (volume->backend == NULL || _fs_volume_lost(volume)) {
    _fs_volume_unlock();
    return false;
  }
  return true;
}

///////////////////////////////////////////////////////////////////////////////
// PUBLIC METHODS

fs_volume_t *fs_volume_init(hw_block_t *block) {
  if (!_fs_volume_lock()) {
    return NULL;
  }
  fs_volume_t *volume = NULL;
  for (size_t i = 0; volume == NULL && i < FS_VOLUME_BACKENDS; i++) {
    if (_fs_volume_backends[i] == NULL) {
      continue;
    }
    volume = _fs_volume_alloc(block, _fs_volume_backends[i]);
    if (volume == NULL) {
      break;
    }
    if (!volume->backend->mount(volume)) {
      _fs_volume_free(volume);
      volume = NULL;
    }
  }
  _fs_volume_unlock();
  return volume;
}

fs_volume_t *fs_volume_format(hw_block_t *block, fs_volume_type_t type, const char *label) {
  const fs_volume_backend_t *backend = NULL;
  for (size_t i = 0; i < FS_VOLUME_BACKENDS; i++) {
    if (_fs_volume_backends[i] != NULL && _fs_volume_backends[i]->type == type) {
      backend = _fs_volume_backends[i];
    }
  }
  if (backend == NULL || (label != NULL && strlen(label) > FS_VOLUME_LABEL_SIZE - 1) ||
      !_fs_volume_lock()) {
    return NULL;
  }
  fs_volume_t *volume = _fs_volume_alloc(block, backend);
  if (volume != NULL &&
      (!backend->suits(volume) || !_fs_volume_wipe(volume) || !backend->format(volume))) {
    _fs_volume_free(volume);
    volume = NULL;
  }
  if (volume != NULL && label != NULL && label[0] != '\0' && !backend->set_label(volume, label)) {
    backend->unmount(volume);
    _fs_volume_free(volume);
    volume = NULL;
  }
  _fs_volume_unlock();
  return volume;
}

void fs_volume_deinit(fs_volume_t *volume) {
  if (volume == NULL || !_fs_volume_lock()) {
    return;
  }
  if (volume->backend != NULL) {
    _fs_file_close_all(volume);
    volume->backend->unmount(volume);
    _fs_volume_free(volume);
  }
  _fs_volume_unlock();
}

fs_volume_type_t fs_volume_type(const fs_volume_t *volume) {
  const fs_volume_backend_t *backend = volume != NULL ? volume->backend : NULL;
  return backend != NULL ? backend->type : fs_volume_none;
}

bool fs_volume_label(fs_volume_t *volume, char *label, size_t size) {
  if (label == NULL || size == 0 || !_fs_volume_take(volume)) {
    return false;
  }
  bool ok = volume->backend->label(volume, label, size);
  _fs_volume_unlock();
  return ok;
}

bool fs_volume_set_label(fs_volume_t *volume, const char *label) {
  if (label != NULL && strlen(label) > FS_VOLUME_LABEL_SIZE - 1) {
    return false;
  }
  if (!_fs_volume_take(volume)) {
    return false;
  }
  bool ok = volume->backend->set_label(volume, label != NULL ? label : "");
  _fs_volume_unlock();
  return ok;
}

bool fs_volume_space(fs_volume_t *volume, uint64_t *total, uint64_t *free) {
  if (!_fs_volume_take(volume)) {
    return false;
  }
  uint64_t t = 0, f = 0;
  bool ok = volume->backend->space(volume, &t, &f);
  _fs_volume_unlock();
  if (ok && total != NULL) {
    *total = t;
  }
  if (ok && free != NULL) {
    *free = f;
  }
  return ok;
}
