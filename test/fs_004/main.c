#include <picofuse/fs.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <stdio.h>
#include <string.h>
#include <test/test.h>

FS_VOLUME_LINK_FAT();
FS_VOLUME_LINK_LITTLEFS();

// LittleFS on the Pico's own flash (#201), whose blocks are smaller than its
// erases: LittleFS formatted, with files written, read back and listed, and in
// a directory; FAT refused, as it writes without erasing, before it's wiped
// anything; the files there again once it's mounted again, on a new block
// handle for the same flash, as after a reset; a file of each core's written
// and read back from event handlers on both, as each locks out the other to
// erase and write (#113); and filled, when a write stops short, with room
// again once a file's removed.

#define REGION (64u * 1024u) // 16 sectors
#define ROUNDS 24u
#define CHUNK 512u

///////////////////////////////////////////////////////////////////////////////
// HELPERS

#define W_NEW (sys_iostream_event_write | sys_iostream_event_create | sys_iostream_event_truncate)

static void _put(fs_volume_t *volume, const char *path, const char *text) {
  sys_iostream_t *s = fs_file_open(volume, path, W_NEW);
  test_assert(s != NULL);
  test_assert(sys_iostream_write(s, text, strlen(text)) == strlen(text));
  sys_iostream_close(s);
}

// Whether the file's contents are want
static bool _has(fs_volume_t *volume, const char *path, const char *want) {
  char buf[64] = {0};
  sys_iostream_t *s = fs_file_open(volume, path, sys_iostream_event_read);
  if (s == NULL) {
    return false;
  }
  size_t n = sys_iostream_read(s, buf, sizeof(buf) - 1);
  sys_iostream_close(s);
  return n == strlen(want) && memcmp(buf, want, n) == 0;
}

static bool _count(fs_volume_t *volume, const fs_file_t *file, void *userdata) {
  (void)volume;
  (void)file;
  (*(size_t *)userdata)++;
  return true;
}

static size_t _entries(fs_volume_t *volume, const char *path) {
  size_t count = 0;
  test_assert(fs_file_readdir(volume, path, _count, &count));
  return count;
}

///////////////////////////////////////////////////////////////////////////////
// FROM BOTH CORES

static fs_volume_t *_volume;
static sys_event_queue_t *_queue;
static sys_atomic_t _rounds;
static sys_atomic_t _core_seen[2];
static sys_atomic_t _worker_ready;
static char _core_text[2][32]; // what each core last wrote to its file

static void on_init(uint8_t worker_index) {
  if (worker_index == 1u) {
    sys_atomic_set(&_worker_ready, 1);
  }
}

static void on_timer(sys_timer_t *timer) {
  (void)timer;
  if (sys_atomic_get(&_worker_ready) != 0u) {
    (void)sys_event_queue_try_push(_queue, (sys_event_t)(uintptr_t)1);
  }
}

// Each core's own file, written and read back by whichever has the event
static void on_event(sys_event_t event) {
  (void)event;
  uint32_t round = sys_atomic_inc(&_rounds);
  if (round > ROUNDS) {
    return;
  }
  uint8_t core = sys_thread_core() & 1u;
  char path[32], text[32];
  snprintf(path, sizeof(path), "/cores/%u.txt", (unsigned)core);
  snprintf(text, sizeof(text), "round %u on core %u", (unsigned)round, (unsigned)core);
  sys_iostream_t *s = fs_file_open(_volume, path, W_NEW);
  bool ok = s != NULL && sys_iostream_write(s, text, strlen(text)) == strlen(text);
  sys_iostream_close(s);
  ok = ok && _has(_volume, path, text);
  if (ok) {
    strcpy(_core_text[core], text);
  } else {
    sys_printf("[fs_004] round %u on core %u couldn't write %s\n", (unsigned)round,
               (unsigned)core, path);
  }
  test_assert(ok);
  sys_atomic_set(&_core_seen[core], 1);
}

static void on_poll(void) {
  if (sys_atomic_get(&_rounds) >= ROUNDS) {
    sys_runloop_shutdown(0);
  }
}

static void _both_cores(void) {
  test_assert(fs_file_mkdir(_volume, "/cores", NULL));
  sys_atomic_init(&_rounds, 0);
  sys_atomic_init(&_core_seen[0], 0);
  sys_atomic_init(&_core_seen[1], 0);
  sys_atomic_init(&_worker_ready, 0);
  _queue = sys_event_queue_init(8);
  test_assert(_queue != NULL);
  sys_timer_t *timer = sys_timer_init(10, on_timer, NULL);
  test_assert(timer != NULL && sys_timer_start(timer));
  test_assert(sys_runloop_run(2, _queue, on_init, on_event, on_poll, NULL) == 0);
  sys_timer_deinit(timer);
  sys_event_queue_deinit(_queue);
  sys_printf("[fs_004] %u rounds, on core 0 %d, on core 1 %d\n",
             (unsigned)sys_atomic_get(&_rounds), sys_atomic_get(&_core_seen[0]),
             sys_atomic_get(&_core_seen[1]));
  test_assert(sys_atomic_get(&_core_seen[0]) != 0u);
  test_assert(sys_atomic_get(&_core_seen[1]) != 0u);
  test_assert(_entries(_volume, "/cores") == 2);
  test_assert(_has(_volume, "/cores/0.txt", _core_text[0]));
  test_assert(_has(_volume, "/cores/1.txt", _core_text[1]));
}

///////////////////////////////////////////////////////////////////////////////

test_main_hw(0) {
  hw_block_t *block = hw_block_init_flash(REGION);
  test_assert(block != NULL);
  test_assert(hw_block_erase_size(block) > hw_block_size(block));

  // LittleFS formats
  fs_volume_t *volume = fs_volume_format(block, fs_volume_littlefs, "flash");
  test_assert(volume != NULL);
  test_assert(fs_volume_type(volume) == fs_volume_littlefs);
  uint64_t total = 0, free = 0;
  test_assert(fs_volume_space(volume, &total, &free));
  sys_printf("[fs_004] %u of %u bytes free\n", (unsigned)free, (unsigned)total);
  test_assert(total == REGION && free > 0 && free <= total);

  // Files, read back, listed, and in a directory
  _put(volume, "/hello.txt", "hello, world");
  test_assert(fs_file_mkdir(volume, "/dir", NULL));
  _put(volume, "/dir/inner.txt", "inside");
  test_assert(_has(volume, "/hello.txt", "hello, world"));
  test_assert(_has(volume, "/dir/inner.txt", "inside"));
  test_assert(_entries(volume, "/") == 2);
  test_assert(_entries(volume, "/dir") == 1);

  // FAT's refused before it wipes anything; there again, mounted again, on a
  // new handle for the same flash
  fs_volume_deinit(volume);
  hw_block_deinit(block);
  block = hw_block_init_flash(REGION);
  test_assert(block != NULL);
  test_assert(fs_volume_format(block, fs_volume_fat, NULL) == NULL);
  volume = fs_volume_init(block);
  test_assert(volume != NULL);
  test_assert(fs_volume_type(volume) == fs_volume_littlefs);
  char label[16] = {0};
  test_assert(fs_volume_label(volume, label, sizeof(label)) && strcmp(label, "flash") == 0);
  test_assert(_has(volume, "/hello.txt", "hello, world"));
  test_assert(_has(volume, "/dir/inner.txt", "inside"));
  sys_printf("[fs_004] files there once mounted again\n");

  // From both cores
  _volume = volume;
  _both_cores();

  // Filled, until a write stops short, then room again once it's removed
  static char chunk[CHUNK];
  memset(chunk, 'x', sizeof(chunk));
  sys_iostream_t *s = fs_file_open(volume, "/big.bin", W_NEW);
  test_assert(s != NULL);
  size_t written = 0, n;
  while ((n = sys_iostream_write(s, chunk, sizeof(chunk))) == sizeof(chunk)) {
    written += n;
    test_assert(written <= REGION);
  }
  sys_iostream_close(s);
  sys_printf("[fs_004] full after %u bytes\n", (unsigned)written);
  test_assert(written > REGION / 2);
  test_assert(fs_file_remove(volume, "/big.bin", NULL));
  _put(volume, "/after.txt", "room again");
  test_assert(_has(volume, "/after.txt", "room again"));
  test_assert(_has(volume, "/hello.txt", "hello, world"));

  fs_volume_deinit(volume);
  hw_block_deinit(block);
}
