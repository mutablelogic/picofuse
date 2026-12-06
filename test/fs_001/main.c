#include "../../src/picofuse/hw/block/private.h"
#include <picofuse/fs.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <string.h>
#include <test/test.h>

FS_VOLUME_LINK_FAT();
FS_VOLUME_LINK_LITTLEFS();

// fs_volume_*() on a RAM disk: nothing on it; FAT and LittleFS formatted, FAT
// larger than its device refused,
// labelled, mounted again and found, each over the other; labels set, upper
// case on FAT, removed, and refused; space; and a volume lost when its medium's
// changed or removed, which then fails, and writes nothing, even to deinit; and
// as many at once as the pool has. On
// a host, too: FAT without a partition table, and disk images of FAT16, FAT32
// and exFAT, as SD cards of their sizes are, which are kept with FS_001_KEEP
// set, to check with the system's fsck.

#define SECTOR 512u
#define SECTORS 256u // 128 KB

///////////////////////////////////////////////////////////////////////////////
// A RAM DISK

typedef struct {
  uint8_t *data;
  size_t writes;
} _ram_t;

static bool _ram_read(const hw_block_t *block, void *userdata, size_t index, void *dst) {
  _ram_t *ram = userdata;
  if (index >= hw_block_count(block)) {
    return false;
  }
  memcpy(dst, ram->data + index * SECTOR, SECTOR);
  return true;
}

static bool _ram_write(hw_block_t *block, void *userdata, size_t index, const void *src) {
  _ram_t *ram = userdata;
  if (index >= hw_block_count(block)) {
    return false;
  }
  memcpy(ram->data + index * SECTOR, src, SECTOR);
  ram->writes++;
  return true;
}

static bool _ram_erase(hw_block_t *block, void *userdata, size_t index) {
  (void)userdata;
  return index < hw_block_count(block);
}

static void _ram_deinit(hw_block_t *block, void *userdata) {
  (void)block;
  (void)userdata;
}

static const hw_block_callbacks_t _ram_callbacks = {
    .read = _ram_read, .write = _ram_write, .erase = _ram_erase, .deinit = _ram_deinit};

static hw_block_t *_ram_init(_ram_t *ram, size_t sectors) {
  ram->data = sys_calloc(sectors, SECTOR);
  test_assert(ram->data != NULL);
  ram->writes = 0;
  hw_block_t *block = _hw_block_alloc_handle(&_ram_callbacks, ram, sectors, SECTOR);
  test_assert(block != NULL);
  return block;
}

static void _ram_deinit_all(hw_block_t *block, _ram_t *ram) {
  hw_block_deinit(block);
  sys_free(ram->data);
}

///////////////////////////////////////////////////////////////////////////////
// CHECKS

static void _labelled(fs_volume_t *volume, const char *want) {
  char label[FS_VOLUME_LABEL_SIZE];
  test_assert(fs_volume_label(volume, label, sizeof(label)));
  if (strcmp(label, want) != 0) {
    sys_printf("[fs_001] label \"%s\", not \"%s\"\n", label, want);
    test_assert(false);
  }
}

static void _spacious(fs_volume_t *volume, uint64_t at_least) {
  uint64_t total = 0, free = 0;
  test_assert(fs_volume_space(volume, &total, &free));
  test_assert(total >= at_least && free > 0 && free <= total);
}

// Unmounted, and found again
static fs_volume_t *_again(fs_volume_t *volume, hw_block_t *block, fs_volume_type_t type) {
  fs_volume_deinit(volume);
  volume = fs_volume_init(block);
  test_assert(volume != NULL && fs_volume_type(volume) == type);
  return volume;
}

///////////////////////////////////////////////////////////////////////////////
// ON A HOST

#ifndef SYSTEM_NAME_PICO
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

// A sparse disk image of size bytes
static void _image(char *path, size_t len, uint64_t size) {
  const char *dir = getenv("TMPDIR");
  snprintf(path, len, "%s/fs_001_XXXXXX", dir != NULL ? dir : "/tmp");
  int fd = mkstemp(path);
  test_assert(fd >= 0 && ftruncate(fd, (off_t)size) == 0);
  close(fd);
}

// The filesystem's name in its boot sector, in its partition
static void _fat_named(hw_block_t *block, size_t at, const char *name) {
  uint8_t sector[SECTOR];
  test_assert(hw_block_read(block, 0, sector) && sector[510] == 0x55 && sector[511] == 0xAA);
  uint32_t start = (uint32_t)sector[454] | (uint32_t)sector[455] << 8 |
                   (uint32_t)sector[456] << 16 | (uint32_t)sector[457] << 24;
  test_assert(start > 0 && hw_block_read(block, start, sector));
  test_assert(memcmp(sector + at, name, strlen(name)) == 0);
}

// An image of size bytes, formatted FAT, which is named name at at
static void _fat_image(uint64_t size, size_t at, const char *name) {
  char path[256];
  _image(path, sizeof(path), size);
  hw_block_t *block = hw_block_init_device(path, true);
  test_assert(block != NULL);
  fs_volume_t *volume = fs_volume_format(block, fs_volume_fat, "BIG");
  test_assert(volume != NULL);
  _fat_named(block, at, name);
  volume = _again(volume, block, fs_volume_fat);
  _labelled(volume, "BIG");
  _spacious(volume, size / 2);
  fs_volume_deinit(volume);
  hw_block_deinit(block);
  if (getenv("FS_001_KEEP") != NULL) {
    sys_printf("[fs_001] kept %s\n", path);
  } else {
    unlink(path);
  }
  sys_printf("[fs_001] %.5s, on a %llu MB image\n", name, (unsigned long long)(size >> 20));
}

// FAT without a partition table, as some cards and floppies are: a FAT
// volume's partition, copied to the start of another disk
static void _fat_unpartitioned(void) {
  _ram_t ram, bare;
  hw_block_t *block = _ram_init(&ram, SECTORS);
  fs_volume_t *volume = fs_volume_format(block, fs_volume_fat, "BARE");
  test_assert(volume != NULL);
  fs_volume_deinit(volume);
  uint32_t start = (uint32_t)ram.data[454] | (uint32_t)ram.data[455] << 8 |
                   (uint32_t)ram.data[456] << 16 | (uint32_t)ram.data[457] << 24;
  test_assert(start > 0 && start < SECTORS);
  hw_block_t *other = _ram_init(&bare, SECTORS - start);
  memcpy(bare.data, ram.data + start * SECTOR, (SECTORS - start) * SECTOR);
  volume = fs_volume_init(other);
  test_assert(volume != NULL && fs_volume_type(volume) == fs_volume_fat);
  _labelled(volume, "BARE");
  fs_volume_deinit(volume);
  _ram_deinit_all(other, &bare);
  _ram_deinit_all(block, &ram);
  sys_printf("[fs_001] FAT without a partition table\n");
}
#endif

///////////////////////////////////////////////////////////////////////////////
// TESTS

test_main_sys(0) {
  _ram_t ram;
  hw_block_t *block = _ram_init(&ram, SECTORS);

  // Nothing on it, and not a device, or a type
  test_assert(fs_volume_init(block) == NULL);
  test_assert(fs_volume_init(NULL) == NULL);
  test_assert(fs_volume_format(block, fs_volume_none, NULL) == NULL);
  test_assert(fs_volume_format(NULL, fs_volume_fat, NULL) == NULL);
  test_assert(fs_volume_type(NULL) == fs_volume_none);
  fs_volume_deinit(NULL);
  sys_printf("[fs_001] nothing on it\n");

  // FAT, labelled: found again, with its label, which is upper case, can be
  // removed, and refuses characters FAT doesn't allow, or more than 11
  fs_volume_t *volume = fs_volume_format(block, fs_volume_fat, "PICOFUSE");
  test_assert(volume != NULL && fs_volume_type(volume) == fs_volume_fat);
  // Not mounted, or formatted, twice
  test_assert(fs_volume_init(block) == NULL);
  test_assert(fs_volume_format(block, fs_volume_littlefs, NULL) == NULL);
  volume = _again(volume, block, fs_volume_fat);
  _labelled(volume, "PICOFUSE");
  _spacious(volume, SECTORS * SECTOR / 2);
  test_assert(fs_volume_set_label(volume, "Data"));
  _labelled(volume, "DATA");
  test_assert(!fs_volume_set_label(volume, "a*b"));
  test_assert(!fs_volume_set_label(volume, "ABCDEFGHIJKL"));
  _labelled(volume, "DATA");
  test_assert(fs_volume_set_label(volume, ""));
  _labelled(volume, "");
  volume = _again(volume, block, fs_volume_fat);
  _labelled(volume, "");
  sys_printf("[fs_001] FAT, labelled\n");

  // Larger than the device it's on, as a card formatted for the wrong size is:
  // not mounted
  fs_volume_deinit(volume);
  hw_block_t *smaller = _hw_block_alloc_handle(&_ram_callbacks, &ram, SECTORS - 16, SECTOR);
  test_assert(smaller != NULL);
  test_assert(fs_volume_init(smaller) == NULL);
  hw_block_deinit(smaller);
  volume = fs_volume_init(block);
  test_assert(volume != NULL);
  sys_printf("[fs_001] not FAT larger than its device\n");

  // LittleFS over it, labelled as it likes, found rather than FAT
  fs_volume_deinit(volume);
  volume = fs_volume_format(block, fs_volume_littlefs, "pico data");
  test_assert(volume != NULL && fs_volume_type(volume) == fs_volume_littlefs);
  volume = _again(volume, block, fs_volume_littlefs);
  _labelled(volume, "pico data");
  _spacious(volume, SECTORS * SECTOR / 2);
  test_assert(!fs_volume_set_label(volume, "twelve bytes"));
  test_assert(fs_volume_set_label(volume, ""));
  _labelled(volume, "");
  test_assert(fs_volume_set_label(volume, NULL));
  test_assert(fs_volume_set_label(volume, "x"));
  volume = _again(volume, block, fs_volume_littlefs);
  _labelled(volume, "x");
  sys_printf("[fs_001] LittleFS over FAT, labelled\n");

  // FAT over LittleFS, found rather than LittleFS; and a label it won't take,
  // which fails the format
  fs_volume_deinit(volume);
  volume = fs_volume_format(block, fs_volume_fat, NULL);
  test_assert(volume != NULL);
  volume = _again(volume, block, fs_volume_fat);
  _labelled(volume, "");
  fs_volume_deinit(volume);
  test_assert(fs_volume_format(block, fs_volume_fat, "a:b") == NULL);
  sys_printf("[fs_001] FAT over LittleFS\n");

  // Lost when the medium changes, or goes: every call fails, and nothing's
  // written, even to deinitialize it
  fs_volume_type_t types[] = {fs_volume_fat, fs_volume_littlefs};
  for (size_t i = 0; i < 2; i++) {
    volume = fs_volume_format(block, types[i], "LOST");
    test_assert(volume != NULL);
    char label[FS_VOLUME_LABEL_SIZE];
    size_t writes = ram.writes;
    __atomic_add_fetch(&block->generation, 1u, __ATOMIC_RELAXED);
    test_assert(!fs_volume_label(volume, label, sizeof(label)));
    test_assert(!fs_volume_set_label(volume, "NEW"));
    test_assert(!fs_volume_space(volume, NULL, NULL));
    fs_volume_deinit(volume);
    test_assert(ram.writes == writes);

    // Back, and mounted again; then gone, with no blocks
    volume = fs_volume_init(block);
    test_assert(volume != NULL && fs_volume_type(volume) == types[i]);
    _labelled(volume, "LOST");
    size_t count = hw_block_count(block);
    __atomic_store_n(&block->count, (size_t)0, __ATOMIC_RELAXED);
    test_assert(!fs_volume_set_label(volume, "NEW"));
    test_assert(fs_volume_init(block) == NULL);
    fs_volume_deinit(volume);
    test_assert(ram.writes == writes);
    __atomic_store_n(&block->count, count, __ATOMIC_RELAXED);
  }
  sys_printf("[fs_001] lost, when the medium changes or goes\n");

  // As many as the pool has, and no more, until one's let go of
  fs_volume_t *volumes[FS_VOLUME_CAPACITY];
  _ram_t rams[FS_VOLUME_CAPACITY];
  hw_block_t *blocks[FS_VOLUME_CAPACITY];
  for (size_t i = 0; i < FS_VOLUME_CAPACITY; i++) {
    blocks[i] = _ram_init(&rams[i], 64); // 32 KB, as LittleFS
    volumes[i] = fs_volume_format(blocks[i], fs_volume_littlefs, NULL);
    test_assert(volumes[i] != NULL);
  }
  test_assert(fs_volume_init(block) == NULL);
  fs_volume_deinit(volumes[0]);
  volume = fs_volume_init(block);
  test_assert(volume != NULL);
  fs_volume_deinit(volume);
  for (size_t i = 0; i < FS_VOLUME_CAPACITY; i++) {
    if (i > 0) {
      fs_volume_deinit(volumes[i]);
    }
    _ram_deinit_all(blocks[i], &rams[i]);
  }
  sys_printf("[fs_001] %u at once\n", (unsigned)FS_VOLUME_CAPACITY);
  _ram_deinit_all(block, &ram);

#ifndef SYSTEM_NAME_PICO
  _fat_unpartitioned();
  _fat_image(256ull << 20, 54, "FAT     "); // FAT12 or FAT16, as FatFs writes it
  _fat_image(4ull << 30, 82, "FAT32");
  _fat_image(40ull << 30, 3, "EXFAT");
#endif
}
