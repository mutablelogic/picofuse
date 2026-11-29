#include "../posix/watch.h"
#include <errno.h>
#include <stdint.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <unistd.h>

// epoll, edge-triggered, with an eventfd to wake it, whose pointer is NULL

static int _sys_watch_epoll = -1;
static int _sys_watch_wakeup = -1;

bool _sys_watch_os_init(void) {
  _sys_watch_epoll = epoll_create1(EPOLL_CLOEXEC);
  _sys_watch_wakeup = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  struct epoll_event event = {.events = EPOLLIN, .data.ptr = NULL};
  if (_sys_watch_epoll < 0 || _sys_watch_wakeup < 0 ||
      epoll_ctl(_sys_watch_epoll, EPOLL_CTL_ADD, _sys_watch_wakeup, &event) != 0) {
    _sys_watch_os_exit();
    return false;
  }
  return true;
}

void _sys_watch_os_wake(void) {
  uint64_t one = 1;
  (void)write(_sys_watch_wakeup, &one, sizeof(one));
}

void _sys_watch_os_exit(void) {
  if (_sys_watch_wakeup >= 0) {
    close(_sys_watch_wakeup);
  }
  if (_sys_watch_epoll >= 0) {
    close(_sys_watch_epoll);
  }
  _sys_watch_wakeup = -1;
  _sys_watch_epoll = -1;
}

bool _sys_watch_os_add(int fd, void *pointer) {
  struct epoll_event event = {.events = EPOLLIN | EPOLLET | EPOLLERR | EPOLLHUP,
                              .data.ptr = pointer};
  return epoll_ctl(_sys_watch_epoll, EPOLL_CTL_ADD, fd, &event) == 0;
}

void _sys_watch_os_remove(int fd) { epoll_ctl(_sys_watch_epoll, EPOLL_CTL_DEL, fd, NULL); }

int _sys_watch_os_wait(void **pointers, int max) {
  struct epoll_event events[8];
  int count;
  do {
    count = epoll_wait(_sys_watch_epoll, events, max < 8 ? max : 8, -1);
  } while (count < 0 && errno == EINTR);
  if (count < 0) {
    return -1;
  }
  int n = 0;
  for (int i = 0; i < count; i++) {
    if (events[i].data.ptr == NULL) {
      uint64_t discarded;
      (void)read(_sys_watch_wakeup, &discarded, sizeof(discarded));
    } else {
      pointers[n++] = events[i].data.ptr;
    }
  }
  return n;
}
