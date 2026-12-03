#include "private.h"
#include <ff.h>
#include <diskio.h>
#include <string.h>

// FAT, through FatFs: a volume's one of FatFs's drives, "0:" to "3:", which its
// disk functions, below, map back to the volume. See ffconf.h.

_Static_assert(FS_VOLUME_CAPACITY <= FF_VOLUMES, "FS_VOLUME_CAPACITY is more than FatFs's FF_VOLUMES");

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

// Each drive's volume, or NULL: under the module's mutex, as is everything
// FatFs does
static fs_volume_t *_fs_fatfs_drive[FF_VOLUMES];

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

// A drive for the volume
static bool _fs_fatfs_claim(fs_volume_t *volume) {
  _fs_fatfs_t *fat = &volume->state.fat;
  for (int i = 0; i < FF_VOLUMES; i++) {
    if (_fs_fatfs_drive[i] == NULL) {
      _fs_fatfs_drive[i] = volume;
      fat->path[0] = (char)('0' + i);
      fat->path[1] = ':';
      fat->path[2] = '\0';
      return true;
    }
  }
  return false;
}

static void _fs_fatfs_release(fs_volume_t *volume) {
  _fs_fatfs_drive[volume->state.fat.path[0] - '0'] = NULL;
}

static fs_volume_t *_fs_fatfs_volume(BYTE drive) {
  return drive < FF_VOLUMES ? _fs_fatfs_drive[drive] : NULL;
}

// Whether its clusters end within the device: a card formatted for a size it
// isn't, as through a reader which got it wrong, says it's larger, and writing
// past its end would fail part way
static bool _fs_fatfs_fits(const fs_volume_t *volume) {
  const FATFS *fs = &volume->state.fat.fs;
  uint64_t end = (uint64_t)fs->database + (uint64_t)(fs->n_fatent - 2) * fs->csize;
  return end <= hw_block_count(volume->block);
}

// Mounted now, rather than when it's first used, so it's known to be FAT, and
// to fit the device
static bool _fs_fatfs_mounted(fs_volume_t *volume) {
  _fs_fatfs_t *fat = &volume->state.fat;
  if (f_mount(&fat->fs, fat->path, 1) != FR_OK || !_fs_fatfs_fits(volume)) {
    f_mount(NULL, fat->path, 0);
    _fs_fatfs_release(volume);
    return false;
  }
  return true;
}

///////////////////////////////////////////////////////////////////////////////
// BACKEND

// Mounted now, rather than when it's first used, so it's known to be FAT
static bool _fs_fatfs_mount(fs_volume_t *volume) {
  if (volume->sector < FF_MIN_SS || volume->sector > FF_MAX_SS || !_fs_fatfs_claim(volume)) {
    return false;
  }
  return _fs_fatfs_mounted(volume);
}

// FAT12, FAT16, FAT32 or exFAT, as FatFs picks for its size, in a partition
static bool _fs_fatfs_format(fs_volume_t *volume) {
  if (volume->sector < FF_MIN_SS || volume->sector > FF_MAX_SS || !_fs_fatfs_claim(volume)) {
    return false;
  }
  // Its work area's the volume's scratch, of FF_MAX_SS
  const MKFS_PARM parm = {.fmt = FM_ANY};
  if (f_mkfs(volume->state.fat.path, &parm, volume->scratch, sizeof(volume->scratch)) != FR_OK) {
    _fs_fatfs_release(volume);
    return false;
  }
  return _fs_fatfs_mounted(volume);
}

// FatFs writes what it changes as each call returns, so there's nothing left
// to write
static void _fs_fatfs_unmount(fs_volume_t *volume) {
  f_mount(NULL, volume->state.fat.path, 0);
  _fs_fatfs_release(volume);
}

static bool _fs_fatfs_label(fs_volume_t *volume, char *label, size_t size) {
  _fs_fatfs_t *fat = &volume->state.fat;
  char buf[FS_VOLUME_LABEL_SIZE];
  if (f_getlabel(fat->path, buf, NULL) != FR_OK || strlen(buf) >= size) {
    return false;
  }
  strcpy(label, buf);
  return true;
}

// The label after the drive, "0:LABEL"; FatFs checks its characters, and
// removes it if it's empty
static bool _fs_fatfs_set_label(fs_volume_t *volume, const char *label) {
  _fs_fatfs_t *fat = &volume->state.fat;
  char buf[2 + FS_VOLUME_LABEL_SIZE];
  size_t len = strlen(label);
  if (len > FS_VOLUME_LABEL_SIZE - 1) {
    return false;
  }
  memcpy(buf, fat->path, 2);
  memcpy(buf + 2, label, len + 1);
  return f_setlabel(buf) == FR_OK;
}

static bool _fs_fatfs_space(fs_volume_t *volume, uint64_t *total, uint64_t *free) {
  _fs_fatfs_t *fat = &volume->state.fat;
  FATFS *fs;
  DWORD clusters;
  if (f_getfree(fat->path, &clusters, &fs) != FR_OK) {
    return false;
  }
  uint64_t cluster = (uint64_t)fs->csize * volume->sector;
  *total = (uint64_t)(fs->n_fatent - 2) * cluster;
  *free = (uint64_t)clusters * cluster;
  return true;
}

const fs_volume_backend_t _fs_fatfs_backend = {
    .type = fs_volume_fat,
    .mount = _fs_fatfs_mount,
    .format = _fs_fatfs_format,
    .unmount = _fs_fatfs_unmount,
    .label = _fs_fatfs_label,
    .set_label = _fs_fatfs_set_label,
    .space = _fs_fatfs_space,
};

///////////////////////////////////////////////////////////////////////////////
// FATFS'S DISK FUNCTIONS (diskio.h)

// Not ready once the volume's lost, so FatFs stops using it
DSTATUS disk_status(BYTE drive) {
  fs_volume_t *volume = _fs_fatfs_volume(drive);
  return volume == NULL || _fs_volume_lost(volume) ? STA_NOINIT : 0;
}

DSTATUS disk_initialize(BYTE drive) { return disk_status(drive); }

DRESULT disk_read(BYTE drive, BYTE *buff, LBA_t sector, UINT count) {
  fs_volume_t *volume = _fs_fatfs_volume(drive);
  if (volume == NULL || _fs_volume_lost(volume)) {
    return RES_NOTRDY;
  }
  return _fs_volume_read(volume, sector, buff, count) ? RES_OK : RES_ERROR;
}

DRESULT disk_write(BYTE drive, const BYTE *buff, LBA_t sector, UINT count) {
  fs_volume_t *volume = _fs_fatfs_volume(drive);
  if (volume == NULL || _fs_volume_lost(volume)) {
    return RES_NOTRDY;
  }
  return _fs_volume_write(volume, sector, buff, count) ? RES_OK : RES_ERROR;
}

// Each block's written as it's given, so there's nothing to sync. A device of
// 1 GB or more is taken to be an SD card, with 4 MB erase blocks, which
// formatting aligns its data to, as an SD card formatter does; others aren't.
#define FS_FATFS_ALIGN_FROM (1ull << 30)
#define FS_FATFS_ALIGN (4ull << 20)

DRESULT disk_ioctl(BYTE drive, BYTE cmd, void *buff) {
  fs_volume_t *volume = _fs_fatfs_volume(drive);
  if (volume == NULL || _fs_volume_lost(volume)) {
    return RES_NOTRDY;
  }
  switch (cmd) {
  case CTRL_SYNC:
    return RES_OK;
  case GET_SECTOR_COUNT:
    *(LBA_t *)buff = (LBA_t)hw_block_count(volume->block);
    return RES_OK;
  case GET_SECTOR_SIZE:
    *(WORD *)buff = (WORD)volume->sector;
    return RES_OK;
  case GET_BLOCK_SIZE:
    *(DWORD *)buff = (uint64_t)hw_block_count(volume->block) * volume->sector >= FS_FATFS_ALIGN_FROM
                         ? (DWORD)(FS_FATFS_ALIGN / volume->sector)
                         : 1;
    return RES_OK;
  default:
    return RES_PARERR;
  }
}

///////////////////////////////////////////////////////////////////////////////
// FATFS'S SYSTEM FUNCTIONS (ffsystem.c upstream)

// Files' times: local, or FatFs's default date where the clock's not set
DWORD get_fattime(void) {
  sys_date_t now;
  uint16_t year;
  uint8_t month, day, weekday, hours, minutes, seconds;
  if (!sys_date_get_now(&now) ||
      !sys_date_get_date_local(&now, &year, &month, &day, &weekday) ||
      !sys_date_get_time_local(&now, &hours, &minutes, &seconds) || year < 1980 ||
      year > 2107) {
    return ((DWORD)(FF_NORTC_YEAR - 1980) << 25) | ((DWORD)FF_NORTC_MON << 21) |
           ((DWORD)FF_NORTC_MDAY << 16);
  }
  return ((DWORD)(year - 1980) << 25) | ((DWORD)month << 21) | ((DWORD)day << 16) |
         ((DWORD)hours << 11) | ((DWORD)minutes << 5) | ((DWORD)seconds >> 1);
}
