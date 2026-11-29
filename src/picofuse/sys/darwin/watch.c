#include "../posix/watch.h"
#include <errno.h>
#include <stdint.h>
#include <sys/event.h>
#include <sys/types.h>
#include <unistd.h>

// kqueue, edge-triggered (EV_CLEAR), with a user event to wake it

static int _sys_watch_kqueue = -1;

bool _sys_watch_os_init(void) {
  _sys_watch_kqueue = kqueue();
  if (_sys_watch_kqueue < 0) {
    return false;
  }
  struct kevent event;
  EV_SET(&event, 1, EVFILT_USER, EV_ADD | EV_CLEAR, 0, 0, NULL);
  if (kevent(_sys_watch_kqueue, &event, 1, NULL, 0, NULL) != 0) {
    _sys_watch_os_exit();
    return false;
  }
  return true;
}

void _sys_watch_os_wake(void) {
  struct kevent event;
  EV_SET(&event, 1, EVFILT_USER, 0, NOTE_TRIGGER, 0, NULL);
  kevent(_sys_watch_kqueue, &event, 1, NULL, 0, NULL);
}

void _sys_watch_os_exit(void) {
  if (_sys_watch_kqueue >= 0) {
    close(_sys_watch_kqueue);
  }
  _sys_watch_kqueue = -1;
}

bool _sys_watch_os_add(int fd, void *pointer) {
  struct kevent event;
  EV_SET(&event, (uintptr_t)fd, EVFILT_READ, EV_ADD | EV_ENABLE | EV_CLEAR, 0, 0, pointer);
  return kevent(_sys_watch_kqueue, &event, 1, NULL, 0, NULL) == 0;
}

void _sys_watch_os_remove(int fd) {
  struct kevent event;
  EV_SET(&event, (uintptr_t)fd, EVFILT_READ, EV_DELETE, 0, 0, NULL);
  kevent(_sys_watch_kqueue, &event, 1, NULL, 0, NULL);
}

int _sys_watch_os_wait(void **pointers, int max) {
  struct kevent events[8];
  int count;
  do {
    count = kevent(_sys_watch_kqueue, NULL, 0, events, max < 8 ? max : 8, NULL);
  } while (count < 0 && errno == EINTR);
  if (count < 0) {
    return -1;
  }
  int n = 0;
  for (int i = 0; i < count; i++) {
    if (events[i].filter == EVFILT_READ && events[i].udata != NULL) {
      pointers[n++] = events[i].udata;
    }
  }
  return n;
}
