#include "../../sys/iostream/iostream.h"
#include "../private.h"
#include "posix.h"
#include <fcntl.h>
#include <errno.h>
#include <picofuse/net.h>
#include <picofuse/sys.h>
#include <poll.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#ifndef NET_DGRAM_MAX_SIZE
#define NET_DGRAM_MAX_SIZE 1500
#endif

// How often the accept/recvfrom threads re-check whether they should keep
// running, between otherwise-blocking poll() calls.
#define NET_POLL_TIMEOUT_MS 100

///////////////////////////////////////////////////////////////////////////////
// TYPES

// A single UDP listener: net_listener_init() spawns exactly one background
// thread which recvfrom()s each incoming datagram into its own ephemeral
// context, then hands it to the accept callback as a single-shot stream -
// one read, an optional one write (sendto() back to the sender), then close.
typedef struct {
  int fd;
  struct sockaddr_storage remote;
  socklen_t remote_len;
  char payload[NET_DGRAM_MAX_SIZE];
  size_t length;
  size_t pos;
} _net_dgram_ctx_t;

struct net_listener_t {
  sys_atomic_t claimed; // pool-slot ownership - see _net_listener_alloc()
  net_proto_t proto;
  int fd;
  sys_atomic_t running;
  sys_waitgroup_t *wg;
  net_accept_callback_t callback; // or NULL, to queue what it accepts
  void *userdata;
  bool released; // deinitialized from its own callback, so its thread frees it
  int wake[2];   // a pipe, written to on deinit, so the thread stops at once
  // Without a callback: what it's accepted, until a poll queues it as an
  // event, under lock; and set, under the shared lock, while a poll may read it
  bool queues;
  sys_mutex_t *lock;
  struct {
    sys_iostream_t *stream;
    net_addr_t remote;
    uint16_t remote_port;
  } accepted[NET_ACCEPT_QUEUE];
  size_t head, count;
};

static net_listener_t _net_listener_pool[NET_LISTENER_CAPACITY];

// The listener whose callback this thread is calling, so a deinit from within it
// leaves the freeing to the thread, rather than waiting on itself (#117)
static _Thread_local net_listener_t *_net_listener_calling;

///////////////////////////////////////////////////////////////////////////////
// UDP DATAGRAM STREAM (single-shot: one read, one optional write, close)

static size_t _net_dgram_ops_read(sys_iostream_t *s, char *buf, size_t n) {
  _net_dgram_ctx_t *ctx = (_net_dgram_ctx_t *)s->backend.net.instance;
  size_t remain = ctx->length - ctx->pos;
  size_t read_n = (n < remain) ? n : remain;
  memcpy(buf, ctx->payload + ctx->pos, read_n);
  ctx->pos += read_n;
  return read_n;
}

static size_t _net_dgram_ops_write(sys_iostream_t *s, const char *buf,
                                   size_t n) {
  _net_dgram_ctx_t *ctx = (_net_dgram_ctx_t *)s->backend.net.instance;
  ssize_t written = sendto(ctx->fd, buf, n, 0,
                           (struct sockaddr *)&ctx->remote, ctx->remote_len);
  return written > 0 ? (size_t)written : 0;
}

static ptrdiff_t _net_dgram_ops_seek(sys_iostream_t *s, ptrdiff_t offset,
                                     bool abs) {
  (void)s;
  (void)offset;
  (void)abs;
  return -1; // datagram payload doesn't support peek/seek
}

static void _net_dgram_ops_close(sys_iostream_t *s) {
  _net_dgram_ctx_t *ctx = (_net_dgram_ctx_t *)s->backend.net.instance;
  close(ctx->fd);
  sys_free(ctx);
}

static const sys_iostream_ops_t _net_dgram_ops = {
    .read = _net_dgram_ops_read,
    .write = _net_dgram_ops_write,
    .seek = _net_dgram_ops_seek,
    .set_callback = NULL, // single-shot - readiness callbacks make no sense
    .close = _net_dgram_ops_close,
};

///////////////////////////////////////////////////////////////////////////////
// POOL

static net_listener_t *_net_listener_alloc(void) {
  for (size_t i = 0; i < NET_LISTENER_CAPACITY; i++) {
    net_listener_t *listener = &_net_listener_pool[i];
    if (sys_atomic_inc(&listener->claimed) == 1) {
      return listener;
    }
    sys_atomic_dec(&listener->claimed);
  }
  return NULL;
}

// What it accepted which wasn't queued is closed, then its wait group, lock,
// socket and pipe, and its slot
static void _net_listener_free(net_listener_t *listener) {
  if (listener->lock != NULL) {
    _net_sync_shared_lock();
    listener->queues = false; // a poll no longer reads it
    _net_sync_shared_unlock();
    for (size_t i = 0; i < listener->count; i++) {
      sys_iostream_close(
          listener->accepted[(listener->head + i) % NET_ACCEPT_QUEUE].stream);
    }
    listener->count = 0;
    sys_mutex_deinit(listener->lock);
    listener->lock = NULL;
  }
  if (listener->wg != NULL) {
    sys_waitgroup_deinit(listener->wg);
    listener->wg = NULL;
  }
  close(listener->fd);
  for (int i = 0; i < 2; i++) {
    if (listener->wake[i] >= 0) {
      close(listener->wake[i]);
      listener->wake[i] = -1;
    }
  }
  sys_atomic_dec(&listener->claimed);
}

// Calls the callback, and returns false if it deinitialized the listener; or
// without one, keeps it for a poll, or closes it if there's no room
static bool _net_listener_call(net_listener_t *listener, sys_iostream_t *stream,
                               const net_addr_t *remote, uint16_t remote_port) {
  if (listener->callback == NULL) {
    sys_mutex_lock(listener->lock);
    bool room = listener->count < NET_ACCEPT_QUEUE;
    if (room) {
      size_t i = (listener->head + listener->count++) % NET_ACCEPT_QUEUE;
      listener->accepted[i].stream = stream;
      listener->accepted[i].remote = *remote;
      listener->accepted[i].remote_port = remote_port;
    }
    sys_mutex_unlock(listener->lock);
    if (!room) {
      sys_iostream_close(stream);
    }
    return true;
  }
  _net_listener_calling = listener;
  listener->callback(listener, stream, remote, remote_port, listener->userdata);
  _net_listener_calling = NULL;
  return !listener->released;
}

// The thread's end: freed here if it was deinitialized from its callback, as
// nothing waits for it, or else by net_listener_deinit(), once it's done
static void _net_listener_exit(net_listener_t *listener) {
  sys_atomic_set(&listener->running, 0);
  bool released = listener->released;
  sys_waitgroup_done(listener->wg);
  if (released) {
    _net_listener_free(listener);
  }
}

///////////////////////////////////////////////////////////////////////////////
// ACCEPT THREADS

static void _net_listener_tcp_thread(void *arg) {
  net_listener_t *listener = (net_listener_t *)arg;
  struct pollfd pfds[2] = {{.fd = listener->fd, .events = POLLIN},
                           {.fd = listener->wake[0], .events = POLLIN}};

  while (sys_atomic_get(&listener->running) != 0) {
    int res = poll(pfds, 2, NET_POLL_TIMEOUT_MS);
    if (res > 0 && pfds[1].revents != 0) {
      break; // deinitialized
    }
    if (res < 0) {
      if (errno == EINTR) {
        continue;
      }
      sys_debugf("net", "listener_tcp_thread: poll error, stopping");
      break;
    }
    if (res == 0) {
      continue;
    }

    struct sockaddr_storage sa;
    socklen_t sa_len = sizeof(sa);
    int conn_fd = accept(listener->fd, (struct sockaddr *)&sa, &sa_len);
    if (conn_fd < 0) {
      if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
        continue;
      }
      sys_debugf("net", "listener_tcp_thread: accept error, stopping");
      break;
    }

    sys_iostream_t *conn = _net_wrap_connected_fd(conn_fd, net_proto_tcp);
    if (conn == NULL) {
      continue;
    }

    net_addr_t remote;
    uint16_t remote_port;
    _net_sockaddr_to_addr(&sa, &remote, &remote_port);
    if (!_net_listener_call(listener, conn, &remote, remote_port)) {
      break;
    }
  }

  _net_listener_exit(listener);
}

static void _net_listener_udp_thread(void *arg) {
  net_listener_t *listener = (net_listener_t *)arg;
  struct pollfd pfds[2] = {{.fd = listener->fd, .events = POLLIN},
                           {.fd = listener->wake[0], .events = POLLIN}};

  while (sys_atomic_get(&listener->running) != 0) {
    int res = poll(pfds, 2, NET_POLL_TIMEOUT_MS);
    if (res > 0 && pfds[1].revents != 0) {
      break; // deinitialized
    }
    if (res < 0) {
      if (errno == EINTR) {
        continue;
      }
      sys_debugf("net", "listener_udp_thread: poll error, stopping");
      break;
    }
    if (res == 0) {
      continue;
    }

    _net_dgram_ctx_t *ctx = sys_calloc(1, sizeof(*ctx));
    if (ctx == NULL) {
      continue;
    }

    // Its own descriptor, as its stream may outlive the listener, whose own
    // is closed then, and its number reused
    ctx->fd = dup(listener->fd);
    if (ctx->fd < 0) {
      sys_free(ctx);
      continue;
    }
    fcntl(ctx->fd, F_SETFD, FD_CLOEXEC);
    ctx->remote_len = sizeof(ctx->remote);
    ssize_t got = recvfrom(listener->fd, ctx->payload, sizeof(ctx->payload),
                           0, (struct sockaddr *)&ctx->remote,
                           &ctx->remote_len);
    if (got < 0) {
      close(ctx->fd);
      sys_free(ctx);
      if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
        continue;
      }
      sys_debugf("net", "listener_udp_thread: recvfrom error, stopping");
      break;
    }
    ctx->length = (size_t)got;

    sys_iostream_t *stream = _sys_iostream_alloc(&_net_dgram_ops);
    if (stream == NULL) {
      close(ctx->fd);
      sys_free(ctx);
      continue;
    }
    stream->backend.net.instance = ctx;
    stream->backend.net.callback = NULL;
    stream->backend.net.userdata = NULL;

    net_addr_t remote;
    uint16_t remote_port;
    _net_sockaddr_to_addr(&ctx->remote, &remote, &remote_port);
    if (!_net_listener_call(listener, stream, &remote, remote_port)) {
      break;
    }
  }

  _net_listener_exit(listener);
}

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

net_listener_t *net_listener_init(net_proto_t proto, const net_addr_t *addr,
                                  uint16_t port, net_accept_callback_t callback,
                                  void *userdata) {
  if (addr == NULL) {
    return NULL;
  }
  if (callback == NULL) {
    _net_sync_shared_lock();
    bool device = _net_hid_device() != NULL;
    _net_sync_shared_unlock();
    if (!device) {
      return NULL;
    }
  }

  net_listener_t *listener = _net_listener_alloc();
  if (listener == NULL) {
    return NULL;
  }

  int family = (addr->family == net_addr_family_v6) ? AF_INET6 : AF_INET;
  int type = (proto == net_proto_udp) ? SOCK_DGRAM : SOCK_STREAM;

  int fd = socket(family, type, 0);
  if (fd < 0) {
    sys_atomic_dec(&listener->claimed);
    return NULL;
  }

  int reuse = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

  struct sockaddr_storage sa;
  socklen_t sa_len;
  if (!_net_addr_to_sockaddr(addr, port, &sa, &sa_len) ||
      bind(fd, (struct sockaddr *)&sa, sa_len) != 0) {
    close(fd);
    sys_atomic_dec(&listener->claimed);
    return NULL;
  }

  if (proto == net_proto_tcp && listen(fd, 8) != 0) {
    close(fd);
    sys_atomic_dec(&listener->claimed);
    return NULL;
  }

  listener->proto = proto;
  listener->fd = fd;
  listener->callback = callback;
  listener->userdata = userdata;
  listener->released = false;
  listener->queues = false;
  listener->head = listener->count = 0;
  listener->lock = callback == NULL ? sys_mutex_init() : NULL;
  listener->wg = sys_waitgroup_init();
  listener->wake[0] = listener->wake[1] = -1;
  if (listener->wg == NULL || (callback == NULL && listener->lock == NULL) ||
      pipe(listener->wake) != 0) {
    listener->wake[0] = listener->wake[1] = -1;
    _net_listener_free(listener);
    return NULL;
  }
  for (int i = 0; i < 2; i++) {
    fcntl(listener->wake[i], F_SETFD, FD_CLOEXEC);
  }

  sys_atomic_init(&listener->running, 1);
  if (!sys_waitgroup_add(listener->wg, 1)) {
    _net_listener_free(listener);
    return NULL;
  }

  sys_thread_func_t thread_fn = (proto == net_proto_udp)
                                    ? _net_listener_udp_thread
                                    : _net_listener_tcp_thread;
  if (!sys_thread_create(thread_fn, listener)) {
    sys_waitgroup_done(listener->wg);
    _net_listener_free(listener);
    return NULL;
  }

  if (callback == NULL) {
    _net_sync_shared_lock();
    listener->queues = true;
    _net_sync_shared_unlock();
  }
  return listener;
}

void net_listener_deinit(net_listener_t *listener) {
  if (listener == NULL) {
    return;
  }
  sys_atomic_set(&listener->running, 0);
  if (_net_listener_calling == listener) {
    listener->released = true; // its thread frees it, once its callback returns
    return;
  }
  char c = 1;
  ssize_t n = write(listener->wake[1], &c, 1);
  (void)n;
  sys_waitgroup_wait(listener->wg);
  _net_listener_free(listener);
}

// Under the shared lock: what each listener without a callback has accepted
// is queued, while there's room
bool _net_listener_poll(hid_device_t *device) {
  bool queued = false;
  for (size_t i = 0; i < NET_LISTENER_CAPACITY; i++) {
    net_listener_t *listener = &_net_listener_pool[i];
    if (!listener->queues) {
      continue;
    }
    for (;;) {
      sys_mutex_lock(listener->lock);
      bool any = listener->count > 0;
      sys_iostream_t *stream = NULL;
      net_addr_t remote;
      uint16_t remote_port = 0;
      if (any) {
        stream = listener->accepted[listener->head].stream;
        remote = listener->accepted[listener->head].remote;
        remote_port = listener->accepted[listener->head].remote_port;
        listener->head = (listener->head + 1) % NET_ACCEPT_QUEUE;
        listener->count--;
      }
      sys_mutex_unlock(listener->lock);
      if (!any) {
        break;
      }
      if (!_net_hid_queue_accept(device, listener, listener->userdata, stream,
                                 &remote, remote_port)) {
        return queued; // dropped, as there's no room
      }
      queued = true;
    }
  }
  return queued;
}
