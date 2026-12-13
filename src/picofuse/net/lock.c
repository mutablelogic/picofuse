#include "private.h"

// The net module's one lock, which its singletons share: on a Pico, the SDK's
// statically made mutex, which needs no memory, is there before Wi-Fi's
// started, and puts a waiter to sleep, unlike sys's critical section, which
// can't be held while lwIP's lock is taken; elsewhere, a static mutex. It isn't
// recursive: what holds it doesn't call what takes it. The watched streams have
// their own, taken after it if both are, as a stream's closed with it held.
#ifdef SYSTEM_NAME_PICO
#include "pico/mutex.h"
auto_init_mutex(_net_mutex);
auto_init_mutex(_net_watch_mutex);
void _net_sync_shared_lock(void) { mutex_enter_blocking(&_net_mutex); }
void _net_sync_shared_unlock(void) { mutex_exit(&_net_mutex); }
void _net_watch_lock(void) { mutex_enter_blocking(&_net_watch_mutex); }
void _net_watch_unlock(void) { mutex_exit(&_net_watch_mutex); }
#else
#include <pthread.h>
static pthread_mutex_t _net_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t _net_watch_mutex = PTHREAD_MUTEX_INITIALIZER;
void _net_sync_shared_lock(void) { pthread_mutex_lock(&_net_mutex); }
void _net_sync_shared_unlock(void) { pthread_mutex_unlock(&_net_mutex); }
void _net_watch_lock(void) { pthread_mutex_lock(&_net_watch_mutex); }
void _net_watch_unlock(void) { pthread_mutex_unlock(&_net_watch_mutex); }
#endif
