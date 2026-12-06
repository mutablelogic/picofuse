#include "private.h"
#include <ff.h>
#include <diskio.h>
#include <string.h>

// FAT, through FatFs: a volume's one of FatFs's drives, "0:" to "3:", which its
// disk functions, below, map back to the volume. See ffconf.h.

// Formatted exFAT above this, as SD cards are, and FAT32 or smaller up to it
#define FS_FATFS_EXFAT_FROM (32ull << 30)

_Static_assert(FS_VOLUME_CAPACITY <= FF_VOLUMES, "FS_VOLUME_CAPACITY is more than FatFs's FF_VOLUMES");

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

// Each drive's volume, or NULL: under the module's mutex, as is everything
// FatFs does
static fs_volume_t *_fs_fatfs_drive[FF_VOLUMES];

// Paths with their drive, "0:/a/b", for FatFs: two, for a move
static char _fs_fatfs_paths[2][2 + FS_PATH_MAX + 1];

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

// A path on the volume's drive, in one of the buffers
static const char *_fs_fatfs_path(const fs_volume_t *volume, const char *path, size_t buffer) {
  char *buf = _fs_fatfs_paths[buffer];
  memcpy(buf, volume->state.fat.path, 2);
  strcpy(buf + 2, path);
  return buf;
}

// A description from FatFs's: its time's local, in 2-second steps, or none
static void _fs_fatfs_describe(const FILINFO *info, fs_file_t *file) {
  file->dir = (info->fattrib & AM_DIR) != 0;
  file->size = file->dir ? 0 : info->fsize > UINT32_MAX ? UINT32_MAX : (uint32_t)info->fsize;
  if (info->fdate != 0) {
    _fs_date_local(&file->modified, 1980u + (info->fdate >> 9), (info->fdate >> 5) & 15u,
                   info->fdate & 31u, info->ftime >> 11, (info->ftime >> 5) & 63u,
                   (info->ftime & 31u) * 2u);
  }
}

///////////////////////////////////////////////////////////////////////////////
// BACKEND

// Not on a device which erases more than a block, as flash does: FAT writes a
// sector without erasing it
static bool _fs_fatfs_suits(const fs_volume_t *volume) {
  return volume->sector >= FF_MIN_SS && volume->sector <= FF_MAX_SS && volume->erase == 1;
}

// Mounted now, rather than when it's first used, so it's known to be FAT
static bool _fs_fatfs_mount(fs_volume_t *volume) {
  if (!_fs_fatfs_suits(volume) || !_fs_fatfs_claim(volume)) {
    return false;
  }
  return _fs_fatfs_mounted(volume);
}

// FAT12, FAT16, FAT32 or exFAT, as FatFs picks for its size, in a partition
static bool _fs_fatfs_format(fs_volume_t *volume) {
  if (!_fs_fatfs_suits(volume) || !_fs_fatfs_claim(volume)) {
    return false;
  }
  // exFAT above 32 GB, chosen here, as FatFs goes by sectors, not bytes; and
  // its work area's the volume's scratch, of FF_MAX_SS
  uint64_t bytes = (uint64_t)hw_block_count(volume->block) * volume->sector;
  const MKFS_PARM parm = {.fmt = bytes > FS_FATFS_EXFAT_FROM ? FM_EXFAT : FM_FAT | FM_FAT32};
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

static bool _fs_fatfs_stat(fs_volume_t *volume, const char *path, fs_file_t *file) {
  FILINFO info;
  if (f_stat(_fs_fatfs_path(volume, path, 0), &info) != FR_OK) {
    return false;
  }
  _fs_fatfs_describe(&info, file);
  return true;
}

static bool _fs_fatfs_mkdir(fs_volume_t *volume, const char *path) {
  return f_mkdir(_fs_fatfs_path(volume, path, 0)) == FR_OK;
}

// Not a directory with anything in it
static bool _fs_fatfs_remove(fs_volume_t *volume, const char *path) {
  return f_unlink(_fs_fatfs_path(volume, path, 0)) == FR_OK;
}

// Not onto something that's there
static bool _fs_fatfs_move(fs_volume_t *volume, const char *path, const char *new_path) {
  return f_rename(_fs_fatfs_path(volume, path, 0), _fs_fatfs_path(volume, new_path, 1)) == FR_OK;
}

// Emptied, after it's opened, if it's not made empty; and appended to by each
// write seeking to its end
static bool _fs_fatfs_open(fs_file_slot_t *slot, const char *path, sys_iostream_mode_t mode) {
  FIL *fil = &slot->state.fil;
  bool create = (mode & sys_iostream_event_create) != 0;
  bool truncate = (mode & sys_iostream_event_truncate) != 0;
  BYTE flags = ((mode & sys_iostream_event_read) ? FA_READ : 0) |
               ((mode & sys_iostream_event_write) ? FA_WRITE : 0) |
               (create ? (truncate ? FA_CREATE_ALWAYS : FA_OPEN_ALWAYS) : FA_OPEN_EXISTING);
  if (f_open(fil, _fs_fatfs_path(slot->volume, path, 0), flags) != FR_OK) {
    return false;
  }
  if (f_size(fil) > FS_FILE_SIZE_MAX || (truncate && !create && f_truncate(fil) != FR_OK)) {
    f_close(fil);
    return false;
  }
  return true;
}

static void _fs_fatfs_close(fs_file_slot_t *slot) { f_close(&slot->state.fil); }

static size_t _fs_fatfs_read(fs_file_slot_t *slot, void *data, size_t n) {
  UINT read = 0;
  f_read(&slot->state.fil, data, (UINT)n, &read);
  return read;
}

static size_t _fs_fatfs_write(fs_file_slot_t *slot, const void *data, size_t n) {
  FIL *fil = &slot->state.fil;
  UINT written = 0;
  if ((slot->mode & sys_iostream_event_append) && f_lseek(fil, f_size(fil)) != FR_OK) {
    return 0;
  }
  f_write(fil, data, (UINT)n, &written);
  return written;
}

static bool _fs_fatfs_seek(fs_file_slot_t *slot, uint32_t position) {
  return f_lseek(&slot->state.fil, position) == FR_OK;
}

static uint32_t _fs_fatfs_tell(fs_file_slot_t *slot) { return (uint32_t)f_tell(&slot->state.fil); }

static uint32_t _fs_fatfs_size(fs_file_slot_t *slot) { return (uint32_t)f_size(&slot->state.fil); }

static bool _fs_fatfs_opendir(fs_file_slot_t *slot) {
  return f_opendir(&slot->state.fatdir.dir, _fs_fatfs_path(slot->volume, slot->path, 0)) == FR_OK;
}

static int _fs_fatfs_readdir(fs_file_slot_t *slot, fs_file_t *entry) {
  FILINFO *info = &slot->state.fatdir.info;
  while (true) {
    if (f_readdir(&slot->state.fatdir.dir, info) != FR_OK) {
      return -1;
    }
    if (info->fname[0] == '\0') {
      return 0;
    }
    if (_fs_path_join(slot->path, info->fname, entry->path)) {
      _fs_fatfs_describe(info, entry);
      return 1;
    }
  }
}

static void _fs_fatfs_closedir(fs_file_slot_t *slot) { f_closedir(&slot->state.fatdir.dir); }

const fs_volume_backend_t _fs_fatfs_backend = {
    .type = fs_volume_fat,
    .mount = _fs_fatfs_mount,
    .format = _fs_fatfs_format,
    .suits = _fs_fatfs_suits,
    .unmount = _fs_fatfs_unmount,
    .label = _fs_fatfs_label,
    .set_label = _fs_fatfs_set_label,
    .space = _fs_fatfs_space,
    .stat = _fs_fatfs_stat,
    .mkdir = _fs_fatfs_mkdir,
    .remove = _fs_fatfs_remove,
    .move = _fs_fatfs_move,
    .open = _fs_fatfs_open,
    .close = _fs_fatfs_close,
    .read = _fs_fatfs_read,
    .write = _fs_fatfs_write,
    .seek = _fs_fatfs_seek,
    .tell = _fs_fatfs_tell,
    .size = _fs_fatfs_size,
    .opendir = _fs_fatfs_opendir,
    .readdir = _fs_fatfs_readdir,
    .closedir = _fs_fatfs_closedir,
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
