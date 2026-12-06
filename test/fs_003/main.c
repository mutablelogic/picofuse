#include "../../src/picofuse/hw/block/private.h" // to remove its medium
#include <picofuse/fs.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <string.h>
#include <test/test.h>

FS_VOLUME_LINK_FAT();
FS_VOLUME_LINK_LITTLEFS();

// Files and directories on a RAM disk, formatted FAT and then LittleFS, the
// same on each: files written, read back, appended to, emptied, sought in and
// past their end; paths checked; directories made, listed, with a callback
// which stops, or lists another, or opens a file; moved and removed, with
// what's described; not while they're open; as many open as the pool has; and
// once the volume's deinitialized, or lost, streams fail and listings end.

#define SECTOR 512u
#define SECTORS 256u // 128 KB

///////////////////////////////////////////////////////////////////////////////
// HELPERS

#define RW (sys_iostream_event_read | sys_iostream_event_write)
#define W_NEW (sys_iostream_event_write | sys_iostream_event_create | sys_iostream_event_truncate)

static void _put(fs_volume_t *volume, const char *path, sys_iostream_mode_t mode,
                 const char *text) {
  sys_iostream_t *s = fs_file_open(volume, path, mode);
  test_assert(s != NULL);
  test_assert(sys_iostream_write(s, text, strlen(text)) == strlen(text));
  sys_iostream_close(s);
}

// The file's contents are want
static void _has(fs_volume_t *volume, const char *path, const char *want) {
  char buf[64] = {0};
  sys_iostream_t *s = fs_file_open(volume, path, sys_iostream_event_read);
  test_assert(s != NULL);
  size_t n = sys_iostream_read(s, buf, sizeof(buf) - 1);
  test_assert(sys_iostream_eof(s));
  sys_iostream_close(s);
  if (n != strlen(want) || memcmp(buf, want, n) != 0) {
    sys_printf("[fs_003] %s has \"%s\", not \"%s\"\n", path, buf, want);
    test_assert(false);
  }
}

typedef struct {
  char names[8][FS_PATH_MAX + 1];
  bool dirs[8];
  uint32_t sizes[8];
  size_t count;
  size_t stop_after; // 0 for all
  bool nested;       // list each directory found, and open each file
  size_t nested_count;
} _listing_t;

static bool _count(fs_volume_t *volume, const fs_file_t *file, void *userdata) {
  (void)volume;
  _listing_t *listing = userdata;
  listing->nested_count++;
  (void)file;
  return true;
}

static bool _list(fs_volume_t *volume, const fs_file_t *file, void *userdata) {
  _listing_t *listing = userdata;
  test_assert(file->volume == volume && listing->count < 8);
  strcpy(listing->names[listing->count], file->path);
  listing->dirs[listing->count] = file->dir;
  listing->sizes[listing->count] = file->size;
  listing->count++;
  if (listing->nested) {
    if (file->dir) {
      test_assert(fs_file_readdir(volume, file->path, _count, listing));
    } else {
      sys_iostream_t *s = fs_file_open(volume, file->path, sys_iostream_event_read);
      test_assert(s != NULL);
      sys_iostream_close(s);
    }
  }
  return listing->stop_after == 0 || listing->count < listing->stop_after;
}

// Index of path in the listing, or -1
static int _found(const _listing_t *listing, const char *path) {
  for (size_t i = 0; i < listing->count; i++) {
    if (strcmp(listing->names[i], path) == 0) {
      return (int)i;
    }
  }
  return -1;
}

static bool _stop_at_once(fs_volume_t *volume, const fs_file_t *file, void *userdata) {
  (void)file;
  fs_volume_deinit(volume); // ends the listing
  *(bool *)userdata = true;
  return true;
}

///////////////////////////////////////////////////////////////////////////////
// TESTS

static void _files(hw_block_t *block, fs_volume_type_t type) {
  const char *name = type == fs_volume_fat ? "FAT" : "LittleFS";
  fs_volume_t *volume = fs_volume_format(block, type, NULL);
  test_assert(volume != NULL);
  sys_date_t now = {0};
  bool clock = sys_date_get_now(&now) && now.seconds > 0;

  // Modes: reading, writing or both; making, emptying, appending to write
  test_assert(fs_file_open(volume, "/a.txt", sys_iostream_event_read) == NULL); // not there
  test_assert(fs_file_open(volume, "/a.txt", sys_iostream_event_write) == NULL);
  test_assert(fs_file_open(volume, "/a.txt", sys_iostream_event_none) == NULL);
  test_assert(fs_file_open(volume, "/a.txt",
                           sys_iostream_event_read | sys_iostream_event_create) == NULL);
  test_assert(fs_file_open(volume, "/a.txt", (sys_iostream_mode_t)(W_NEW | 32u)) == NULL);
  test_assert(fs_file_open(NULL, "/a.txt", W_NEW) == NULL);

  // Paths: absolute, no "." or "..", not too long, not the root
  test_assert(fs_file_open(volume, "a.txt", W_NEW) == NULL);
  test_assert(fs_file_open(volume, "/./a.txt", W_NEW) == NULL);
  test_assert(fs_file_open(volume, "/../a.txt", W_NEW) == NULL);
  test_assert(fs_file_open(volume, "/", W_NEW) == NULL);
  test_assert(fs_file_open(volume, NULL, W_NEW) == NULL);
  char longest[FS_PATH_MAX + 2];
  longest[0] = '/';
  memset(longest + 1, 'x', FS_PATH_MAX);
  longest[FS_PATH_MAX + 1] = '\0'; // one too many
  test_assert(fs_file_open(volume, longest, W_NEW) == NULL);
  fs_file_t file;
  test_assert(!fs_file_stat(volume, longest, &file));

  // Written, and read back; tidied paths
  _put(volume, "/a.txt", W_NEW, "hello");
  _has(volume, "/a.txt", "hello");
  _has(volume, "//a.txt/", "hello");
  test_assert(fs_file_stat(volume, "/a.txt", &file));
  test_assert(!file.dir && file.size == 5 && file.volume == volume &&
              strcmp(file.path, "/a.txt") == 0);
  if (clock) {
    int64_t diff = file.modified.seconds - now.seconds;
    if (diff < -4 || diff > 4) {
      sys_printf("[fs_003] %s modified %d s from now\n", name, (int)diff);
      test_assert(false);
    }
  }
  test_assert(fs_file_stat(volume, "/", &file) && file.dir && strcmp(file.path, "/") == 0);
  test_assert(fs_file_stat(volume, "//", &file) && file.dir);

  // Appended to, though it's sought to its start
  sys_iostream_t *s = fs_file_open(volume, "/a.txt", sys_iostream_event_write |
                                                         sys_iostream_event_append);
  test_assert(s != NULL);
  test_assert(sys_iostream_seek(s, 0, true) == 0);
  test_assert(sys_iostream_write(s, " world", 6) == 6);
  test_assert(!sys_iostream_set_callback(s, NULL, NULL));
  sys_iostream_close(s);
  _has(volume, "/a.txt", "hello world");

  // Not made, but opened, when it's there: and emptied
  _put(volume, "/a.txt", sys_iostream_event_write | sys_iostream_event_create, "J");
  _has(volume, "/a.txt", "Jello world");
  _put(volume, "/a.txt", sys_iostream_event_write | sys_iostream_event_truncate, "bye");
  _has(volume, "/a.txt", "bye");

  // Sought: absolute, relative, to its end, and not past it, or before it
  s = fs_file_open(volume, "/a.txt", RW);
  test_assert(s != NULL);
  test_assert(sys_iostream_seek(s, 1, true) == 1);
  char c = 0;
  test_assert(sys_iostream_read(s, &c, 1) == 1 && c == 'y');
  test_assert(sys_iostream_seek(s, -2, false) == 0);
  test_assert(sys_iostream_seek(s, 3, true) == 3 && sys_iostream_eof(s));
  test_assert(sys_iostream_seek(s, 4, true) == -1);
  test_assert(sys_iostream_seek(s, -4, false) == -1);
  test_assert(sys_iostream_seek(s, 0, false) == 3);
  test_assert(sys_iostream_write(s, "!", 1) == 1);
  test_assert(sys_iostream_seek(s, 0, true) == 0 && !sys_iostream_eof(s));
  sys_iostream_close(s);
  _has(volume, "/a.txt", "bye!");

  // Read only, and write only
  s = fs_file_open(volume, "/a.txt", sys_iostream_event_read);
  test_assert(s != NULL && sys_iostream_write(s, "x", 1) == 0);
  sys_iostream_close(s);
  s = fs_file_open(volume, "/a.txt", sys_iostream_event_write);
  test_assert(s != NULL && sys_iostream_read(s, &c, 1) == 0);
  sys_iostream_close(s);

  // Directories: made, with what's described, but not twice, or in a file,
  // or where there's no parent; and not opened as files
  test_assert(fs_file_mkdir(volume, "/d", &file) && file.dir && strcmp(file.path, "/d") == 0);
  test_assert(!fs_file_mkdir(volume, "/d", NULL));
  test_assert(!fs_file_mkdir(volume, "/a.txt", NULL));
  test_assert(!fs_file_mkdir(volume, "/a.txt/e", NULL));
  test_assert(!fs_file_mkdir(volume, "/x/y", NULL));
  test_assert(!fs_file_mkdir(volume, "/", NULL));
  test_assert(fs_file_open(volume, "/d", RW) == NULL);
  test_assert(fs_file_mkdir(volume, "/d/e", NULL));
  _put(volume, "/d/b.txt", W_NEW, "bb");
  _put(volume, "/d/e/c.txt", W_NEW, "ccc");

  // Listed: everything in it, described
  static _listing_t listing;
  memset(&listing, 0, sizeof(listing));
  test_assert(fs_file_readdir(volume, "/", _list, &listing));
  test_assert(listing.count == 2);
  int a = _found(&listing, "/a.txt"), d = _found(&listing, "/d");
  test_assert(a >= 0 && d >= 0 && !listing.dirs[a] && listing.sizes[a] == 4 && listing.dirs[d]);
  memset(&listing, 0, sizeof(listing));
  test_assert(fs_file_readdir(volume, "/d/", _list, &listing));
  test_assert(listing.count == 2 && _found(&listing, "/d/b.txt") >= 0 &&
              _found(&listing, "/d/e") >= 0);

  // Stopped by its callback; and listing another, and opening a file, from it
  memset(&listing, 0, sizeof(listing));
  listing.stop_after = 1;
  test_assert(fs_file_readdir(volume, "/d", _list, &listing) && listing.count == 1);
  memset(&listing, 0, sizeof(listing));
  listing.nested = true;
  test_assert(fs_file_readdir(volume, "/d", _list, &listing));
  test_assert(listing.count == 2 && listing.nested_count == 1);

  // Not a file, or what's not there, or without a callback
  test_assert(!fs_file_readdir(volume, "/a.txt", _list, &listing));
  test_assert(!fs_file_readdir(volume, "/nothing", _list, &listing));
  test_assert(!fs_file_readdir(volume, "/", NULL, NULL));

  // Moved: not onto something, into itself, or while it's open
  test_assert(!fs_file_move(volume, "/a.txt", "/d/b.txt", NULL));
  test_assert(!fs_file_move(volume, "/d", "/d/e/f", NULL));
  test_assert(!fs_file_move(volume, "/nothing", "/f", NULL));
  test_assert(!fs_file_move(volume, "/", "/f", NULL));
  s = fs_file_open(volume, "/d/e/c.txt", sys_iostream_event_read);
  test_assert(s != NULL);
  test_assert(!fs_file_move(volume, "/d", "/g", NULL));
  test_assert(!fs_file_remove(volume, "/d/e/c.txt", NULL));
  sys_iostream_close(s);
  test_assert(fs_file_move(volume, "/a.txt", "/d/e/a2.txt", &file));
  test_assert(!file.dir && file.size == 4 && strcmp(file.path, "/d/e/a2.txt") == 0);
  test_assert(!fs_file_stat(volume, "/a.txt", &file));
  _has(volume, "/d/e/a2.txt", "bye!");
  test_assert(fs_file_move(volume, "/d", "/g", &file) && file.dir);
  _has(volume, "/g/e/c.txt", "ccc");

  // Removed: not the root, or a directory with something in it
  test_assert(!fs_file_remove(volume, "/", NULL));
  test_assert(!fs_file_remove(volume, "/g/e", NULL));
  test_assert(!fs_file_remove(volume, "/nothing", NULL));
  test_assert(fs_file_remove(volume, "/g/e/c.txt", &file));
  test_assert(!file.dir && file.size == 3 && strcmp(file.path, "/g/e/c.txt") == 0);
  test_assert(fs_file_remove(volume, "/g/e/a2.txt", NULL));
  test_assert(fs_file_remove(volume, "/g/e", &file) && file.dir);
  test_assert(!fs_file_stat(volume, "/g/e", &file));

  // Mounted again: it's all there
  fs_volume_deinit(volume);
  volume = fs_volume_init(block);
  test_assert(volume != NULL && fs_volume_type(volume) == type);
  _has(volume, "/g/b.txt", "bb");
  if (clock) {
    test_assert(fs_file_stat(volume, "/g/b.txt", &file) && file.modified.seconds != 0);
  }

  // As many open as the pool has
  sys_iostream_t *open[FS_FILE_CAPACITY];
  for (size_t i = 0; i < FS_FILE_CAPACITY; i++) {
    open[i] = fs_file_open(volume, "/g/b.txt", sys_iostream_event_read);
    test_assert(open[i] != NULL);
  }
  test_assert(fs_file_open(volume, "/g/b.txt", sys_iostream_event_read) == NULL);
  test_assert(!fs_file_readdir(volume, "/", _list, &listing));
  for (size_t i = 0; i < FS_FILE_CAPACITY; i++) {
    sys_iostream_close(open[i]);
  }

  // Deinitialized: a stream fails, but can still be closed; and a listing ends
  s = fs_file_open(volume, "/g/b.txt", RW);
  test_assert(s != NULL);
  fs_volume_deinit(volume);
  test_assert(sys_iostream_read(s, &c, 1) == 0 && sys_iostream_write(s, "x", 1) == 0);
  test_assert(sys_iostream_seek(s, 0, true) == -1 && sys_iostream_eof(s));
  sys_iostream_close(s);
  volume = fs_volume_init(block);
  test_assert(volume != NULL);
  bool called = false;
  test_assert(!fs_file_readdir(volume, "/", _stop_at_once, &called) && called);
  volume = fs_volume_init(block);
  test_assert(volume != NULL);
  _has(volume, "/g/b.txt", "bb");

  // Lost: the same, and nothing's written
  s = fs_file_open(volume, "/g/b.txt", RW);
  test_assert(s != NULL);
  __atomic_store_n(&block->count, (size_t)0, __ATOMIC_RELAXED);
  test_assert(sys_iostream_write(s, "x", 1) == 0 && sys_iostream_seek(s, 0, true) == -1);
  test_assert(fs_file_open(volume, "/g/b.txt", sys_iostream_event_read) == NULL);
  test_assert(!fs_file_stat(volume, "/", &file) && !fs_file_mkdir(volume, "/h", NULL));
  sys_iostream_close(s);
  fs_volume_deinit(volume);
  __atomic_store_n(&block->count, (size_t)SECTORS, __ATOMIC_RELAXED);

  sys_printf("[fs_003] %s: ok\n", name);
}

test_main_sys(0) {
  hw_block_t *block = hw_block_init_arena(NULL, SECTORS, SECTOR);
  test_assert(block != NULL);

  _files(block, fs_volume_fat);
  _files(block, fs_volume_littlefs);

  hw_block_deinit(block);
}
