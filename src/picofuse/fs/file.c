#include "../sys/iostream/iostream.h"
#include "private.h"
#include <string.h>

// Files as streams, and directories, on any volume, through its backend:
// paths checked and made tidy here, so a backend has an absolute path, and an
// open file, or a directory being listed, in a slot of the pool. Everything's
// with the module's mutex held, but a listing's callback, which may use the
// volume itself.

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

static fs_file_slot_t _fs_file_pool[FS_FILE_CAPACITY];

///////////////////////////////////////////////////////////////////////////////
// PATHS

// A path made tidy into clean: absolute, with one '/' between names and none
// at the end ("/" is the root), and no "." or "..". False if it isn't one, or
// it's too long.
static bool _fs_path_clean(const char *path, char *clean) {
  if (path == NULL || path[0] != '/') {
    return false;
  }
  size_t len = 0;
  const char *p = path;
  while (*p != '\0') {
    while (*p == '/') {
      p++;
    }
    const char *name = p;
    while (*p != '\0' && *p != '/') {
      p++;
    }
    size_t n = (size_t)(p - name);
    if (n == 0) {
      break;
    }
    if ((n == 1 && name[0] == '.') || (n == 2 && name[0] == '.' && name[1] == '.') ||
        len + 1 + n > FS_PATH_MAX) {
      return false;
    }
    clean[len++] = '/';
    memcpy(clean + len, name, n);
    len += n;
  }
  if (len == 0) {
    clean[len++] = '/';
  }
  clean[len] = '\0';
  return true;
}

static bool _fs_path_root(const char *path) { return path[0] == '/' && path[1] == '\0'; }

// Whether path is dir, or in it
static bool _fs_path_within(const char *path, const char *dir) {
  size_t n = strlen(dir);
  return strncmp(path, dir, n) == 0 && (path[n] == '\0' || path[n] == '/');
}

bool _fs_path_join(const char *dir, const char *name, char *path) {
  size_t d = _fs_path_root(dir) ? 0 : strlen(dir), n = strlen(name);
  if (n == 0 || (n == 1 && name[0] == '.') || (n == 2 && name[0] == '.' && name[1] == '.') ||
      d + 1 + n > FS_PATH_MAX) {
    return false;
  }
  memmove(path, dir, d);
  path[d] = '/';
  memcpy(path + d + 1, name, n + 1);
  return true;
}

///////////////////////////////////////////////////////////////////////////////
// DATES

// Days since 1970 of a date in the Gregorian calendar
static int64_t _fs_date_days(int64_t year, unsigned month, unsigned day) {
  year -= month <= 2;
  int64_t era = (year >= 0 ? year : year - 399) / 400;
  int64_t yoe = year - era * 400;
  int64_t doy = (153 * (month > 2 ? month - 3 : month + 9) + 2) / 5 + day - 1;
  int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}

void _fs_date_local(sys_date_t *date, unsigned year, unsigned month, unsigned day,
                    unsigned hours, unsigned minutes, unsigned seconds) {
  sys_date_t now = {0};
  int32_t offset = sys_date_get_now(&now) ? now.tzoffset : 0;
  int64_t local = _fs_date_days(year, month, day) * 86400 + hours * 3600 + minutes * 60 + seconds;
  *date = (sys_date_t){.seconds = local - offset, .tzoffset = offset};
}

void _fs_date_utc(sys_date_t *date, int64_t seconds) {
  sys_date_t now = {0};
  int32_t offset = sys_date_get_now(&now) ? now.tzoffset : 0;
  *date = (sys_date_t){.seconds = seconds, .tzoffset = offset};
}

int64_t _fs_date_now(void) {
  sys_date_t now = {0};
  return sys_date_get_now(&now) ? now.seconds : 0;
}

///////////////////////////////////////////////////////////////////////////////
// THE POOL

// A slot for the volume, with the mutex held, or NULL if they're all used
static fs_file_slot_t *_fs_file_alloc(fs_volume_t *volume, const char *path, bool dir) {
  for (size_t i = 0; i < FS_FILE_CAPACITY; i++) {
    fs_file_slot_t *slot = &_fs_file_pool[i];
    if (slot->volume == NULL) {
      memset(slot, 0, sizeof(*slot));
      slot->volume = volume;
      slot->dir = dir;
      strcpy(slot->path, path);
      return slot;
    }
  }
  return NULL;
}

static void _fs_file_free(fs_file_slot_t *slot) { slot->volume = NULL; }

// Whether a file's open at path, or in it, if it's a directory
static bool _fs_file_busy(const fs_volume_t *volume, const char *path) {
  for (size_t i = 0; i < FS_FILE_CAPACITY; i++) {
    const fs_file_slot_t *slot = &_fs_file_pool[i];
    if (slot->volume == volume && !slot->closed && !slot->dir &&
        _fs_path_within(slot->path, path)) {
      return true;
    }
  }
  return false;
}

void _fs_file_close_all(fs_volume_t *volume) {
  for (size_t i = 0; i < FS_FILE_CAPACITY; i++) {
    fs_file_slot_t *slot = &_fs_file_pool[i];
    if (slot->volume == volume && !slot->closed) {
      if (slot->dir) {
        volume->backend->closedir(slot);
      } else {
        volume->backend->close(slot);
      }
      slot->closed = true; // freed by the stream's close, or the listing
    }
  }
}

///////////////////////////////////////////////////////////////////////////////
// STREAMS

// The stream's file, with the mutex held, unless it's closed, or its volume's
// lost
static fs_file_slot_t *_fs_file_take(sys_iostream_t *s) {
  fs_file_slot_t *slot = s->backend.fs.instance;
  if (slot == NULL || !_fs_volume_lock()) {
    return NULL;
  }
  if (slot->closed || _fs_volume_lost(slot->volume)) {
    _fs_volume_unlock();
    return NULL;
  }
  return slot;
}

static size_t _fs_file_read(sys_iostream_t *s, char *buf, size_t n) {
  fs_file_slot_t *slot = _fs_file_take(s);
  if (slot == NULL) {
    return 0;
  }
  size_t read = (slot->mode & sys_iostream_event_read) ? slot->volume->backend->read(slot, buf, n) : 0;
  _fs_volume_unlock();
  return read;
}

static size_t _fs_file_write(sys_iostream_t *s, const char *buf, size_t n) {
  fs_file_slot_t *slot = _fs_file_take(s);
  if (slot == NULL) {
    return 0;
  }
  // No further than the largest file: from its end, if it's appended to
  const fs_volume_backend_t *backend = slot->volume->backend;
  uint32_t at = (slot->mode & sys_iostream_event_append) ? backend->size(slot) : backend->tell(slot);
  if (n > FS_FILE_SIZE_MAX - at) {
    n = FS_FILE_SIZE_MAX - at;
  }
  size_t written = (slot->mode & sys_iostream_event_write) && n > 0 ? backend->write(slot, buf, n) : 0;
  _fs_volume_unlock();
  return written;
}

// Anywhere from its start to its end
static ptrdiff_t _fs_file_seek(sys_iostream_t *s, ptrdiff_t offset, bool abs) {
  fs_file_slot_t *slot = _fs_file_take(s);
  if (slot == NULL) {
    return -1;
  }
  const fs_volume_backend_t *backend = slot->volume->backend;
  uint32_t here = backend->tell(slot), size = backend->size(slot);
  int64_t position = abs ? (int64_t)offset : (int64_t)here + offset;
  bool ok = position >= 0 && position <= (int64_t)size &&
            ((uint32_t)position == here || backend->seek(slot, (uint32_t)position));
  _fs_volume_unlock();
  return ok ? (ptrdiff_t)position : -1;
}

static bool _fs_file_eof(sys_iostream_t *s) {
  fs_file_slot_t *slot = _fs_file_take(s);
  if (slot == NULL) {
    return true;
  }
  bool eof = slot->volume->backend->tell(slot) >= slot->volume->backend->size(slot);
  _fs_volume_unlock();
  return eof;
}

// A file's always ready
static bool _fs_file_set_callback(sys_iostream_t *s, sys_iostream_callback_t callback,
                                  void *userdata) {
  (void)s;
  (void)callback;
  (void)userdata;
  return false;
}

// Written, if its volume's still there, and let go of
static void _fs_file_close(sys_iostream_t *s) {
  fs_file_slot_t *slot = s->backend.fs.instance;
  if (slot == NULL || !_fs_volume_lock()) {
    return;
  }
  if (!slot->closed) {
    slot->volume->backend->close(slot);
  }
  _fs_file_free(slot);
  s->backend.fs.instance = NULL;
  _fs_volume_unlock();
}

static const sys_iostream_ops_t _fs_file_ops = {
    .read = _fs_file_read,
    .write = _fs_file_write,
    .seek = _fs_file_seek,
    .set_callback = _fs_file_set_callback,
    .close = _fs_file_close,
    .eof = _fs_file_eof,
};

///////////////////////////////////////////////////////////////////////////////
// PUBLIC METHODS

sys_iostream_t *fs_file_open(fs_volume_t *volume, const char *path, sys_iostream_mode_t mode) {
  // Reading, writing or both; and making, emptying and appending to write
  unsigned m = (unsigned)mode;
  if ((m & ~(unsigned)SYS_IOSTREAM_FILE_MODES) != 0 ||
      (m & (sys_iostream_event_read | sys_iostream_event_write)) == 0 ||
      (!(m & sys_iostream_event_write) &&
       (m & (sys_iostream_event_create | sys_iostream_event_truncate | sys_iostream_event_append)))) {
    return NULL;
  }
  char clean[FS_PATH_MAX + 1];
  if (!_fs_path_clean(path, clean) || _fs_path_root(clean)) {
    return NULL;
  }
  sys_iostream_t *stream = _sys_iostream_alloc(&_fs_file_ops);
  if (stream == NULL) {
    return NULL;
  }
  stream->backend.fs.instance = NULL;
  fs_file_slot_t *slot = NULL;
  if (_fs_volume_take(volume)) {
    slot = _fs_file_alloc(volume, clean, false);
    if (slot != NULL) {
      slot->mode = mode;
      if (volume->backend->open(slot, clean, mode)) {
        stream->backend.fs.instance = slot;
      } else {
        _fs_file_free(slot);
        slot = NULL;
      }
    }
    _fs_volume_unlock();
  }
  if (slot == NULL) {
    sys_iostream_close(stream);
    return NULL;
  }
  return stream;
}

bool fs_file_stat(fs_volume_t *volume, const char *path, fs_file_t *file) {
  char clean[FS_PATH_MAX + 1];
  if (file == NULL || !_fs_path_clean(path, clean) || !_fs_volume_take(volume)) {
    return false;
  }
  memset(file, 0, sizeof(*file));
  file->volume = volume;
  strcpy(file->path, clean);
  bool ok = true;
  if (_fs_path_root(clean)) {
    file->dir = true;
  } else {
    ok = volume->backend->stat(volume, clean, file);
  }
  _fs_volume_unlock();
  return ok;
}

bool fs_file_readdir(fs_volume_t *volume, const char *path,
                     fs_file_readdir_callback_t callback, void *userdata) {
  char clean[FS_PATH_MAX + 1];
  if (callback == NULL || !_fs_path_clean(path, clean) || !_fs_volume_take(volume)) {
    return false;
  }
  fs_file_slot_t *slot = _fs_file_alloc(volume, clean, true);
  if (slot == NULL || !volume->backend->opendir(slot)) {
    if (slot != NULL) {
      _fs_file_free(slot);
    }
    _fs_volume_unlock();
    return false;
  }

  // Each, to the callback without the mutex, so it can use the volume; and
  // the end, once it's deinitialized or lost meanwhile
  bool ok = true;
  while (true) {
    if (slot->closed || _fs_volume_lost(volume)) {
      ok = false;
      break;
    }
    memset(&slot->entry, 0, sizeof(slot->entry));
    slot->entry.volume = volume;
    int next = volume->backend->readdir(slot, &slot->entry);
    if (next <= 0) {
      ok = next == 0;
      break;
    }
    _fs_volume_unlock();
    bool more = callback(volume, &slot->entry, userdata);
    if (!_fs_volume_lock()) {
      return false; // can't happen once it's been locked
    }
    if (!more) {
      break;
    }
  }
  if (!slot->closed) {
    volume->backend->closedir(slot);
  }
  _fs_file_free(slot);
  _fs_volume_unlock();
  return ok;
}

bool fs_file_mkdir(fs_volume_t *volume, const char *path, fs_file_t *file) {
  char clean[FS_PATH_MAX + 1];
  if (!_fs_path_clean(path, clean) || _fs_path_root(clean) || !_fs_volume_take(volume)) {
    return false;
  }
  bool ok = volume->backend->mkdir(volume, clean);
  _fs_volume_unlock();
  return ok && (file == NULL || fs_file_stat(volume, clean, file));
}

// Not while it's open, or a file in it is
bool fs_file_remove(fs_volume_t *volume, const char *path, fs_file_t *file) {
  char clean[FS_PATH_MAX + 1];
  fs_file_t removed;
  if (!_fs_path_clean(path, clean) || _fs_path_root(clean) ||
      !fs_file_stat(volume, clean, &removed) || !_fs_volume_take(volume)) {
    return false;
  }
  bool ok = !_fs_file_busy(volume, clean) && volume->backend->remove(volume, clean);
  _fs_volume_unlock();
  if (ok && file != NULL) {
    *file = removed;
  }
  return ok;
}

// Not onto something, into itself, or while it's open, or a file in it is
bool fs_file_move(fs_volume_t *volume, const char *path, const char *new_path,
                  fs_file_t *file) {
  char from[FS_PATH_MAX + 1], to[FS_PATH_MAX + 1];
  fs_file_t there;
  if (!_fs_path_clean(path, from) || !_fs_path_clean(new_path, to) || _fs_path_root(from) ||
      _fs_path_root(to) || _fs_path_within(to, from) || fs_file_stat(volume, to, &there) ||
      !_fs_volume_take(volume)) {
    return false;
  }
  bool ok = !_fs_file_busy(volume, from) && volume->backend->move(volume, from, to);
  _fs_volume_unlock();
  return ok && (file == NULL || fs_file_stat(volume, to, file));
}
