#include <picofuse/sys.h>

#include "../iostream/iostream.h"
#include "watch.h"
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <termios.h>
#include <unistd.h>

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

sys_iostream_t *sys_stdout = NULL;
sys_iostream_t *sys_stdin = NULL;

// Only set when stdin is an interactive tty and its original settings were
// captured, so _sys_stdio_module_exit() knows whether to restore them.
static struct termios _sys_stdio_orig_termios;
static bool _sys_stdio_termios_saved = false;

// Guards file descriptor streams' readiness callbacks, which the watcher's
// thread reads
static pthread_mutex_t _sys_stdio_callback_lock = PTHREAD_MUTEX_INITIALIZER;

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

// A read of nothing is its end, unlike one that would block, which fails
static size_t _sys_stdio_read(sys_iostream_t *stream, char *buf, size_t n) {
  ssize_t got;
  do {
    got = read(stream->backend.fd.value, buf, n);
  } while (got < 0 && errno == EINTR);
  if (n > 0 && got >= 0) {
    stream->backend.fd.ended = got == 0;
  }
  return got > 0 ? (size_t)got : 0;
}

static bool _sys_stdio_eof(sys_iostream_t *stream) {
  return stream->backend.fd.ended;
}

static size_t _sys_stdio_write(sys_iostream_t *stream, const char *buf,
                               size_t n) {
  ssize_t put;
  do {
    put = write(stream->backend.fd.value, buf, n);
  } while (put < 0 && errno == EINTR);
  return put > 0 ? (size_t)put : 0;
}

static ptrdiff_t _sys_stdio_seek(sys_iostream_t *stream, ptrdiff_t offset,
                                 bool abs) {
  off_t position =
      lseek(stream->backend.fd.value, (off_t)offset, abs ? SEEK_SET : SEEK_CUR);
  if (position >= 0) {
    stream->backend.fd.ended = false;
  }
  return position < 0 ? -1 : (ptrdiff_t)position;
}

// On the watcher's thread, when the descriptor's become readable
static void _sys_stdio_ready(void *context) {
  sys_iostream_t *stream = context;
  pthread_mutex_lock(&_sys_stdio_callback_lock);
  sys_iostream_callback_t callback = stream->backend.fd.callback;
  void *userdata = stream->backend.fd.userdata;
  pthread_mutex_unlock(&_sys_stdio_callback_lock);
  if (callback != NULL) {
    callback(stream, sys_iostream_event_read, userdata);
  }
}

// Made non-blocking while it's watched, as its callback reads all that's waiting,
// and put back as it was after, which is stdin's case
static void _sys_stdio_nonblocking(sys_iostream_t *stream) {
  int flags = fcntl(stream->backend.fd.value, F_GETFL);
  if (flags >= 0 && (flags & O_NONBLOCK) == 0 &&
      fcntl(stream->backend.fd.value, F_SETFL, flags | O_NONBLOCK) == 0) {
    stream->backend.fd.restore_flags = flags;
  }
}

static void _sys_stdio_restore_flags(sys_iostream_t *stream) {
  if (stream->backend.fd.restore_flags >= 0) {
    fcntl(stream->backend.fd.value, F_SETFL, stream->backend.fd.restore_flags);
    stream->backend.fd.restore_flags = -1;
  }
}

// A readable stream is watched while it has a callback. The watch and the
// callback change together, under the callback lock, so a callback which runs at
// once, as it's readable already, sees it watched, and a removal and an addition
// at the same time can't leave them apart. Removing it then always waits, outside
// the lock, which the callback takes, for its callback, if it's running, even one
// which removed itself, so it's not called once this returns.
static bool _sys_stdio_set_callback(sys_iostream_t *stream,
                                    sys_iostream_callback_t callback,
                                    void *userdata) {
  if (!stream->backend.fd.readable) {
    return false;
  }
  if (callback == NULL) {
    pthread_mutex_lock(&_sys_stdio_callback_lock);
    if (stream->backend.fd.watched) {
      _sys_watch_cancel(stream->backend.fd.value);
      stream->backend.fd.watched = false;
    }
    stream->backend.fd.callback = NULL;
    stream->backend.fd.userdata = NULL;
    pthread_mutex_unlock(&_sys_stdio_callback_lock);
    _sys_watch_wait(stream->backend.fd.value);

    // Blocking again, once a callback which was reading has finished, unless
    // it's watched again since
    pthread_mutex_lock(&_sys_stdio_callback_lock);
    if (!stream->backend.fd.watched) {
      _sys_stdio_restore_flags(stream);
    }
    pthread_mutex_unlock(&_sys_stdio_callback_lock);
    return true;
  }
  pthread_mutex_lock(&_sys_stdio_callback_lock);
  stream->backend.fd.callback = callback;
  stream->backend.fd.userdata = userdata;
  if (!stream->backend.fd.watched) {
    _sys_stdio_nonblocking(stream);
    stream->backend.fd.watched =
        _sys_watch_add(stream->backend.fd.value, _sys_stdio_ready, stream);
    if (!stream->backend.fd.watched) {
      stream->backend.fd.callback = NULL;
      stream->backend.fd.userdata = NULL;
      _sys_stdio_restore_flags(stream);
    }
  }
  bool watched = stream->backend.fd.watched;
  pthread_mutex_unlock(&_sys_stdio_callback_lock);
  return watched;
}

// A file's own stream closes its descriptor, once it's not watched
static void _sys_stdio_file_close(sys_iostream_t *stream) {
  _sys_stdio_set_callback(stream, NULL, NULL);
  close(stream->backend.fd.value);
}

static const sys_iostream_ops_t _sys_iostream_fd_ops = {
    .read = _sys_stdio_read,
    .write = _sys_stdio_write,
    .seek = _sys_stdio_seek,
    .set_callback = _sys_stdio_set_callback,
    .close = NULL,
    .eof = _sys_stdio_eof,
};

static const sys_iostream_ops_t _sys_iostream_file_ops = {
    .read = _sys_stdio_read,
    .write = _sys_stdio_write,
    .seek = _sys_stdio_seek,
    .set_callback = _sys_stdio_set_callback,
    .close = _sys_stdio_file_close,
    .eof = _sys_stdio_eof,
};

static sys_iostream_t *_sys_iostream_fd_open(const sys_iostream_ops_t *ops, int fd,
                                             bool readable) {
  sys_iostream_t *stream = _sys_iostream_alloc(ops);
  if (stream != NULL) {
    stream->backend.fd.value = fd;
    stream->backend.fd.readable = readable;
    stream->backend.fd.watched = false;
    stream->backend.fd.ended = false;
    stream->backend.fd.restore_flags = -1;
    stream->backend.fd.callback = NULL;
    stream->backend.fd.userdata = NULL;
  }
  return stream;
}

///////////////////////////////////////////////////////////////////////////////
// METHODS

sys_iostream_t *sys_file_open(const char *path, sys_iostream_mode_t mode) {
  if (path == NULL) {
    return NULL;
  }
  int flags;
  switch ((unsigned)mode & (sys_iostream_event_read | sys_iostream_event_write)) {
  case sys_iostream_event_read:
    flags = O_RDONLY;
    break;
  case sys_iostream_event_write:
    flags = O_WRONLY;
    break;
  case sys_iostream_event_read | sys_iostream_event_write:
    flags = O_RDWR;
    break;
  default:
    return NULL;
  }
  // Making, emptying and appending need writing
  bool writing = (mode & sys_iostream_event_write) != 0;
  if ((mode & ~(unsigned)SYS_IOSTREAM_FILE_MODES) != 0 ||
      (!writing && (mode & (sys_iostream_event_create | sys_iostream_event_truncate |
                            sys_iostream_event_append)) != 0)) {
    return NULL;
  }
  flags |= (mode & sys_iostream_event_create) ? O_CREAT : 0;
  flags |= (mode & sys_iostream_event_truncate) ? O_TRUNC : 0;
  flags |= (mode & sys_iostream_event_append) ? O_APPEND : 0;
  int fd;
  do {
    fd = open(path, flags | O_NONBLOCK | O_CLOEXEC | O_NOCTTY, 0666);
  } while (fd < 0 && errno == EINTR);
  if (fd < 0) {
    return NULL;
  }
  sys_iostream_t *stream =
      _sys_iostream_fd_open(&_sys_iostream_file_ops, fd, (mode & sys_iostream_event_read) != 0);
  if (stream == NULL) {
    close(fd);
  }
  return stream;
}

///////////////////////////////////////////////////////////////////////////////
// MODULE METHODS

void _sys_stdio_module_init(sys_stdio_t type) {
  (void)type; // sys_stdio_none selects the POSIX file descriptor default.
  sys_stdout = _sys_iostream_fd_open(&_sys_iostream_fd_ops, STDOUT_FILENO, false);
  sys_stdin = _sys_iostream_fd_open(&_sys_iostream_fd_ops, STDIN_FILENO, true);

  // When stdin is an interactive tty, take it out of canonical mode and
  // disable local echo: on Pico, sys_stdin is a raw byte stream with no
  // line discipline and nothing echoes unless the app does it, and callers
  // registering a read callback (see sys_iostream_set_callback()) expect it
  // to fire per-byte, not only once a full line has been entered. Left in
  // the tty's default canonical mode, a POSIX host wouldn't match either of
  // those - reads (and read-readiness callbacks) would only unblock after
  // Enter, and every keystroke would be echoed twice.
  if (isatty(STDIN_FILENO)) {
    struct termios raw;
    if (tcgetattr(STDIN_FILENO, &_sys_stdio_orig_termios) == 0) {
      raw = _sys_stdio_orig_termios;
      raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
      raw.c_cc[VMIN] = 1;
      raw.c_cc[VTIME] = 0;
      if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) == 0) {
        _sys_stdio_termios_saved = true;
      }
    }
  }

  // The watcher, for readiness callbacks
  _sys_watch_init();
}

/** @brief Restores the tty's original settings if _sys_stdio_module_init()
 * put it into raw mode; a no-op otherwise (including when stdio was never
 * initialized - _sys_stdio_termios_saved starts false in static storage).
 * Also puts stdin back to blocking, if a readiness callback made it
 * non-blocking. Also called from sys_halt() before abort(): a panicking test/app never
 * reaches _sys_stdio_module_exit() via the normal sys_exit() path, and
 * without this the terminal is left echo-less for whatever shell runs
 * next. */
void _sys_stdio_restore_terminal(void) {
  // And blocking, if it was made non-blocking to be watched, as the shell shares it
  if (sys_stdin != NULL && sys_stdin->backend.fd.restore_flags >= 0) {
    fcntl(STDIN_FILENO, F_SETFL, sys_stdin->backend.fd.restore_flags);
    sys_stdin->backend.fd.restore_flags = -1;
  }
  if (_sys_stdio_termios_saved) {
    tcsetattr(STDIN_FILENO, TCSANOW, &_sys_stdio_orig_termios);
    _sys_stdio_termios_saved = false;
  }
}

void _sys_stdio_module_exit(void) {
  if (sys_stdin != NULL) {
    _sys_stdio_set_callback(sys_stdin, NULL, NULL);
  }
  _sys_watch_exit();
  sys_iostream_close(sys_stdout);
  sys_iostream_close(sys_stdin);
  sys_stdout = NULL;
  sys_stdin = NULL;

  _sys_stdio_restore_terminal();
}
