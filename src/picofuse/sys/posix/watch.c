#include "watch.h"
#include <picofuse/sys.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>

// The descriptors watched, each a slot whose pointer the operating system hands
// back when it's readable. A slot can be reused once it's removed, so a readiness
// which was waiting for the old descriptor can reach the new one's function once,
// which is harmless, as it reads what's there.

#ifndef SYS_WATCH_CAPACITY
#define SYS_WATCH_CAPACITY 16
#endif

typedef struct {
  bool used;
  int fd;
  _sys_watch_func_t func;
  void *context;
} _sys_watch_t;

static _sys_watch_t _sys_watch[SYS_WATCH_CAPACITY];
static pthread_mutex_t _sys_watch_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t _sys_watch_idle = PTHREAD_COND_INITIALIZER;
static const _sys_watch_t *_sys_watch_calling = NULL; // whose function is running
static pthread_t _sys_watch_thread;
static atomic_bool _sys_watch_running = false;
static bool _sys_watch_started = false;

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

static void *_sys_watch_main(void *arg) {
  (void)arg;
  void *ready[4];
  while (atomic_load(&_sys_watch_running)) {
    int count = _sys_watch_os_wait(ready, 4);
    if (count < 0) {
      break;
    }
    for (int i = 0; i < count; i++) {
      _sys_watch_t *watch = ready[i];
      pthread_mutex_lock(&_sys_watch_lock);
      if (!watch->used) {
        pthread_mutex_unlock(&_sys_watch_lock);
        continue;
      }
      _sys_watch_func_t func = watch->func;
      void *context = watch->context;
      _sys_watch_calling = watch;
      pthread_mutex_unlock(&_sys_watch_lock);

      func(context);

      pthread_mutex_lock(&_sys_watch_lock);
      _sys_watch_calling = NULL;
      pthread_cond_broadcast(&_sys_watch_idle);
      pthread_mutex_unlock(&_sys_watch_lock);
    }
  }
  return NULL;
}

///////////////////////////////////////////////////////////////////////////////
// METHODS

bool _sys_watch_init(void) {
  if (_sys_watch_started) {
    return true;
  }
  if (!_sys_watch_os_init()) {
    return false;
  }
  atomic_store(&_sys_watch_running, true);
  if (pthread_create(&_sys_watch_thread, NULL, _sys_watch_main, NULL) != 0) {
    atomic_store(&_sys_watch_running, false);
    _sys_watch_os_exit();
    return false;
  }
  _sys_watch_started = true;
  return true;
}

void _sys_watch_exit(void) {
  if (!_sys_watch_started) {
    return;
  }
  atomic_store(&_sys_watch_running, false);
  _sys_watch_os_wake();
  pthread_join(_sys_watch_thread, NULL);
  _sys_watch_os_exit();
  pthread_mutex_lock(&_sys_watch_lock);
  for (size_t i = 0; i < SYS_WATCH_CAPACITY; i++) {
    _sys_watch[i].used = false;
  }
  pthread_mutex_unlock(&_sys_watch_lock);
  _sys_watch_started = false;
}

bool _sys_watch_add(int fd, _sys_watch_func_t func, void *context) {
  if (fd < 0 || func == NULL || !_sys_watch_started) {
    return false;
  }
  bool added = false;
  pthread_mutex_lock(&_sys_watch_lock);
  _sys_watch_t *free_slot = NULL;
  bool watched = false;
  for (size_t i = 0; i < SYS_WATCH_CAPACITY; i++) {
    if (_sys_watch[i].used && _sys_watch[i].fd == fd) {
      watched = true;
    } else if (!_sys_watch[i].used && free_slot == NULL) {
      free_slot = &_sys_watch[i];
    }
  }
  if (!watched && free_slot != NULL) {
    *free_slot = (_sys_watch_t){.used = true, .fd = fd, .func = func, .context = context};
    added = _sys_watch_os_add(fd, free_slot);
    free_slot->used = added;
  }
  pthread_mutex_unlock(&_sys_watch_lock);
  return added;
}

void _sys_watch_remove(int fd) {
  pthread_mutex_lock(&_sys_watch_lock);
  for (size_t i = 0; i < SYS_WATCH_CAPACITY; i++) {
    _sys_watch_t *watch = &_sys_watch[i];
    if (!watch->used || watch->fd != fd) {
      continue;
    }
    _sys_watch_os_remove(fd);
    watch->used = false;
    // Its function finishes first, unless it's what's removing it
    bool self = _sys_watch_started && pthread_equal(pthread_self(), _sys_watch_thread);
    while (!self && _sys_watch_calling == watch) {
      pthread_cond_wait(&_sys_watch_idle, &_sys_watch_lock);
    }
    break;
  }
  pthread_mutex_unlock(&_sys_watch_lock);
}
