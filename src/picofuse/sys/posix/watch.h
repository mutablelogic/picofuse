#pragma once
#include <stdbool.h>

// Watching file descriptors: one thread, which calls a function when a descriptor
// becomes readable, once each time more arrives, so it should read all of it. Used
// by file descriptor streams' readiness callbacks (see stdio.c), and by HID's evdev
// devices. See watch.c, and the operating system's in linux/ and darwin/.

typedef void (*_sys_watch_func_t)(void *context);

// Starts and stops the thread, which sys_init() and sys_exit() do
bool _sys_watch_init(void);
void _sys_watch_exit(void);

// Calls a function on the thread whenever a descriptor becomes readable, until it's
// removed. Returns false if it's watched already, there's no room, or the thread
// isn't running.
bool _sys_watch_add(int fd, _sys_watch_func_t func, void *context);

// Stops watching a descriptor: once this returns, its function isn't running, and
// isn't called again, unless it's that function removing it, which doesn't wait.
// It waits for a function which is running even if it's been removed already, so
// it can be called again, by anything which is about to free its context. It's
// _sys_watch_cancel() and then _sys_watch_wait().
void _sys_watch_remove(int fd);

// Stops watching a descriptor, without waiting for its function, if it's running,
// so it can be called with a lock held which that function takes, to change the
// watch and what it's for together
void _sys_watch_cancel(int fd);

// Waits for the descriptor's function, if it's running, even once it's
// cancelled, unless it's that function waiting
void _sys_watch_wait(int fd);

// The operating system's half, in linux/watch.c (epoll) and darwin/watch.c
// (kqueue): what's waited on, a way to wake the wait, and adding and removing a
// descriptor, edge-triggered, with a pointer each. _sys_watch_os_wait() blocks
// until some are readable, or it's woken, and returns their pointers, without the
// wakeup's, or -1 if it can't wait.
bool _sys_watch_os_init(void);
void _sys_watch_os_wake(void);
void _sys_watch_os_exit(void);
bool _sys_watch_os_add(int fd, void *pointer);
void _sys_watch_os_remove(int fd);
int _sys_watch_os_wait(void **pointers, int max);
