#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <test/test.h>
#include <unistd.h>

// hw_block_init_device() on a disk image: 512-byte blocks, with a part block
// at the end left out, read from the file, and written to it only when it's
// opened to write; out of range, erasing, an empty image, and paths which
// aren't one. Hosts only.
//
// With HW_038_DEVICE set to a disk, such as /dev/sdb or /dev/rdisk4, it's read
// too, without writing: its size, and its first and last blocks. With
// HW_038_SCRATCH_DEVICE set to a disk which can be overwritten, such as a RAM
// disk, its first blocks are written and read back.

#define BLOCK 512
#define BLOCKS 10

static void _pattern(uint8_t *block, size_t index, uint8_t seed) {
  for (size_t i = 0; i < BLOCK; i++) {
    block[i] = (uint8_t)(index * 13 + i + seed);
  }
}

// A disk image of BLOCKS blocks and a part block, patterned, at path
static void _image(char *path, size_t len) {
  const char *dir = getenv("TMPDIR");
  snprintf(path, len, "%s/hw_038_XXXXXX", dir != NULL ? dir : "/tmp");
  int fd = mkstemp(path);
  test_assert(fd >= 0);
  uint8_t block[BLOCK];
  for (size_t i = 0; i < BLOCKS; i++) {
    _pattern(block, i, 0);
    test_assert(write(fd, block, BLOCK) == BLOCK);
  }
  test_assert(write(fd, block, 100) == 100);
  close(fd);
}

// Block index of the file at path, as it is on disk
static void _file_block(const char *path, size_t index, uint8_t *block) {
  FILE *f = fopen(path, "rb");
  test_assert(f != NULL);
  test_assert(fseek(f, (long)(index * BLOCK), SEEK_SET) == 0);
  test_assert(fread(block, 1, BLOCK, f) == BLOCK);
  fclose(f);
}

// A disk, read only
static void _device(const char *path) {
  hw_block_t *disk = hw_block_init_device(path, false);
  test_assert(disk != NULL);
  size_t count = hw_block_count(disk), size = hw_block_size(disk);
  sys_printf("[hw_038] %s: %zu blocks of %zu bytes (%llu MiB)\n", path, count, size,
             (unsigned long long)count * size / (1024 * 1024));
  test_assert(count > 0 && size >= BLOCK && size <= 4096);
  uint8_t *block = malloc(size);
  test_assert(block != NULL);
  test_assert(hw_block_read(disk, 0, block) && hw_block_read(disk, count - 1, block));
  test_assert(!hw_block_read(disk, count, block));
  test_assert(!hw_block_write(disk, 0, block));
  free(block);
  hw_block_deinit(disk);
}

// A disk which can be overwritten: its first blocks written and read back
static void _scratch(const char *path) {
  hw_block_t *disk = hw_block_init_device(path, true);
  test_assert(disk != NULL);
  size_t size = hw_block_size(disk);
  test_assert(hw_block_count(disk) >= 4 && size <= 4096);
  uint8_t out[4096], in[4096];
  for (size_t i = 0; i < 4; i++) {
    for (size_t j = 0; j < size; j++) {
      out[j] = (uint8_t)(i * 31 + j);
    }
    test_assert(hw_block_write(disk, i, out));
    test_assert(hw_block_read(disk, i, in) && memcmp(in, out, size) == 0);
  }
  hw_block_deinit(disk);
  sys_printf("[hw_038] %s: 4 blocks of %zu bytes written and read back\n", path, size);
}

test_main_sys(0) {
  char path[256];
  _image(path, sizeof(path));
  uint8_t in[BLOCK], out[BLOCK], file[BLOCK];

  // Read only: the part block left out, and writes fail
  hw_block_t *image = hw_block_init_device(path, false);
  test_assert(image != NULL);
  test_assert(hw_block_count(image) == BLOCKS && hw_block_size(image) == BLOCK);
  for (size_t i = 0; i < BLOCKS; i++) {
    _pattern(out, i, 0);
    test_assert(hw_block_read(image, i, in) && memcmp(in, out, BLOCK) == 0);
  }
  _pattern(out, 3, 99);
  test_assert(!hw_block_write(image, 3, out));
  _file_block(path, 3, file);
  _pattern(out, 3, 0);
  test_assert(memcmp(file, out, BLOCK) == 0);
  test_assert(!hw_block_read(image, BLOCKS, in));
  test_assert(hw_block_erase(image, 0) && !hw_block_erase(image, BLOCKS));
  hw_block_deinit(image);
  sys_printf("[hw_038] read only: %d blocks\n", BLOCKS);

  // To write: the first, a middle and the last block, read back, and on disk
  image = hw_block_init_device(path, true);
  test_assert(image != NULL);
  size_t indexes[] = {0, 4, BLOCKS - 1};
  for (size_t i = 0; i < 3; i++) {
    _pattern(out, indexes[i], 42);
    test_assert(hw_block_write(image, indexes[i], out));
    test_assert(hw_block_read(image, indexes[i], in) && memcmp(in, out, BLOCK) == 0);
  }
  _pattern(out, BLOCKS, 42);
  test_assert(!hw_block_write(image, BLOCKS, out));
  hw_block_deinit(image);
  for (size_t i = 0; i < 3; i++) {
    _file_block(path, indexes[i], file);
    _pattern(out, indexes[i], 42);
    test_assert(memcmp(file, out, BLOCK) == 0);
  }
  _file_block(path, 5, file);
  _pattern(out, 5, 0);
  test_assert(memcmp(file, out, BLOCK) == 0);
  sys_printf("[hw_038] written, and on disk\n");

  // An empty image has no blocks
  test_assert(truncate(path, 0) == 0);
  image = hw_block_init_device(path, false);
  test_assert(image != NULL && hw_block_count(image) == 0);
  test_assert(!hw_block_read(image, 0, in));
  hw_block_deinit(image);
  unlink(path);

  // Not an image: missing, a directory, or no path
  test_assert(hw_block_init_device(path, false) == NULL);
  test_assert(hw_block_init_device("/", false) == NULL);
  test_assert(hw_block_init_device("", false) == NULL);
  test_assert(hw_block_init_device(NULL, false) == NULL);
  sys_printf("[hw_038] empty, and not an image\n");

  const char *device = getenv("HW_038_DEVICE");
  if (device != NULL && device[0] != '\0') {
    _device(device);
  }
  const char *scratch = getenv("HW_038_SCRATCH_DEVICE");
  if (scratch != NULL && scratch[0] != '\0') {
    _scratch(scratch);
  }
}
