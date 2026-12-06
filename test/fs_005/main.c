#include <picofuse/fs.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <string.h>
#include <test/test.h>

// On a Pico, only the filesystems a program names: built with one of them,
// FS_005_FAT or FS_005_LITTLEFS, linked with FS_VOLUME_LINK_FAT() or
// FS_VOLUME_LINK_LITTLEFS(), a RAM disk's formatted with it, written, and
// mounted again as it, while the other's refused.

#define SECTOR 512u
#define SECTORS 256u // 128 KB

#if defined(FS_005_FAT)
FS_VOLUME_LINK_FAT();
#define LINKED fs_volume_fat
#define UNLINKED fs_volume_littlefs
#elif defined(FS_005_LITTLEFS)
FS_VOLUME_LINK_LITTLEFS();
#define LINKED fs_volume_littlefs
#define UNLINKED fs_volume_fat
#else
#error "FS_005_FAT or FS_005_LITTLEFS"
#endif

#define W_NEW (sys_iostream_event_write | sys_iostream_event_create | sys_iostream_event_truncate)

test_main_hw(0) {
  hw_block_t *block = hw_block_init_arena(NULL, SECTORS, SECTOR);
  test_assert(block != NULL);

  // The other isn't linked, so it isn't formatted
  test_assert(fs_volume_format(block, UNLINKED, NULL) == NULL);

  // This one is, and is found again when it's mounted
  fs_volume_t *volume = fs_volume_format(block, LINKED, NULL);
  test_assert(volume != NULL && fs_volume_type(volume) == LINKED);
  sys_iostream_t *s = fs_file_open(volume, "/hello.txt", W_NEW);
  test_assert(s != NULL && sys_iostream_write(s, "hello", 5) == 5);
  sys_iostream_close(s);
  fs_volume_deinit(volume);

  volume = fs_volume_init(block);
  test_assert(volume != NULL && fs_volume_type(volume) == LINKED);
  char buf[8] = {0};
  s = fs_file_open(volume, "/hello.txt", sys_iostream_event_read);
  test_assert(s != NULL && sys_iostream_read(s, buf, sizeof(buf) - 1) == 5);
  sys_iostream_close(s);
  test_assert(strcmp(buf, "hello") == 0);
  sys_printf("[fs_005] %s linked, %s not\n", LINKED == fs_volume_fat ? "FAT" : "LittleFS",
             UNLINKED == fs_volume_fat ? "FAT" : "LittleFS");

  fs_volume_deinit(volume);
  hw_block_deinit(block);
}
