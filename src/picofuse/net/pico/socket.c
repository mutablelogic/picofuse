#include "../../sys/iostream/iostream.h"
#include "../private.h"
#include "private.h"
#include <pico/cyw43_arch.h>
#include <string.h>

#include "lwip/pbuf.h"
#include "lwip/udp.h"

// Fixed-capacity pool of connected streams
#ifndef NET_CONN_CAPACITY
#define NET_CONN_CAPACITY 8
#endif

// How often net_open()'s TCP path re-checks ctx->connect_done while
// spin-polling for tcp_connect()'s callback, up to its own timeout_ms
// (or NET_OPEN_DEFAULT_TIMEOUT_MS - see net.h) - see net_open() below.
#define NET_CONN_POLL_MS 2

// Max payload size for a single UDP datagram this backend will send or
// buffer on receive
#ifndef NET_CONN_UDP_DGRAM_MAX_SIZE
#define NET_CONN_UDP_DGRAM_MAX_SIZE 1500
#endif

// UDP has no flow control (no analogue of TCP's receive window/
// tcp_recved()), so an unread "connected" UDP stream (net_open()) could
// otherwise accumulate unboundedly. Cap it and silently drop further
// datagrams past this many not-yet-fully-read datagrams - the same
// best-effort trade-off the POSIX backend's own fixed-size queue makes.
#ifndef NET_CONN_UDP_QUEUE_CAPACITY
#define NET_CONN_UDP_QUEUE_CAPACITY 4
#endif

///////////////////////////////////////////////////////////////////////////////
// TYPES

/** Connection kind (TCP or UDP) for a _net_conn_ctx_t. */
typedef enum {
  _net_conn_tcp,
  _net_conn_udp,
} _net_conn_kind_t;

/** Context structure for a network connection (TCP or UDP). */
typedef struct {
  sys_atomic_t claimed;
  _net_conn_kind_t kind;
  union {
    struct tcp_pcb *tcp;
    struct udp_pcb *udp;
  } pcb;
  // UDP only: net_open()'s own remote address/port, used both to target
  // udp_sendto() below and to filter _net_conn_udp_recv_cb()'s incoming
  // datagrams by hand - see net_open()'s own doc on why this isn't done
  // via udp_connect()'s built-in remote-address filtering instead.
  ip_addr_t udp_remote_ip;
  u16_t udp_remote_port;
  sys_iostream_t *stream;
  bool gone;         // true once lwIP has already freed pcb (tcp_err() fired) -
                     // never touch pcb again.
  bool fin_received; // TCP only: true once the remote sent a clean FIN
                     // (_net_conn_tcp_recv_cb()'s own p == NULL branch) -
                     // distinct from `gone` (an actual lwIP error/reset),
                     // since a FIN alone leaves pcb still valid (whatever
                     // is already buffered in rx.tcp_rx stays readable).
                     // Together, `gone || fin_received` is what
                     // _net_conn_ops_eof() reports.
  bool connect_done; // TCP net_open() only: set by the connected/err
                     // callback to end the spin-wait below.
  err_t connect_err; // TCP net_open() only: result once connect_done.
  // sys_iostream_peek()'s read-then-undo contract - see
  // hw/posix/uart.c's own last_byte/pushback for the same trick. Note:
  // for a UDP stream, peeking the *last* byte of a datagram and then
  // reading again can still glue it to the next datagram's first byte -
  // an accepted, narrow limitation of retrofitting a 1-byte-undo peek
  // onto datagram semantics (see _net_conn_ops_read()'s own doc).
  int last_byte;
  int pushback;
  union {
    struct pbuf *tcp_rx;
    struct {
      struct pbuf *chain;
      size_t lengths[NET_CONN_UDP_QUEUE_CAPACITY]; // oldest-first queue
      size_t head, count;  // circular queue over lengths[]
      size_t front_offset; // bytes already consumed from lengths[head]
    } udp_rx;
  } rx;
} _net_conn_ctx_t;

///////////////////////////////////////////////////////////////////////////////
// GLOBAL VARIABLES

static _net_conn_ctx_t _net_conn_pool[NET_CONN_CAPACITY];

///////////////////////////////////////////////////////////////////////////////
// ADDRESS CONVERSION

/** Converts a net_addr_t to an ip_addr_t. Returns true on success, false
 * otherwise. */
bool _net_addr_to_ipaddr(const net_addr_t *addr, ip_addr_t *out) {
  if (addr->family == net_addr_family_v4) {
    uint32_t raw;
    memcpy(&raw, addr->addr.v4, sizeof(raw));
    ip4_addr_set_u32(ip_2_ip4(out), raw);
    IP_SET_TYPE_VAL(*out, IPADDR_TYPE_V4);
    return true;
  }
  if (addr->family == net_addr_family_v6) {
    memcpy(ip_2_ip6(out)->addr, addr->addr.v6, sizeof(addr->addr.v6));
    IP_SET_TYPE_VAL(*out, IPADDR_TYPE_V6);
    return true;
  }
  return false;
}

/** Converts an ip_addr_t to a net_addr_t. */
void _net_ipaddr_to_addr(const ip_addr_t *ip, net_addr_t *addr) {
  if (IP_IS_V6_VAL(*ip)) {
    addr->family = net_addr_family_v6;
    memcpy(addr->addr.v6, ip_2_ip6(ip)->addr, sizeof(addr->addr.v6));
    return;
  }
  addr->family = net_addr_family_v4;
  uint32_t raw = ip4_addr_get_u32(ip_2_ip4(ip));
  memcpy(addr->addr.v4, &raw, sizeof(addr->addr.v4));
}

///////////////////////////////////////////////////////////////////////////////
// POOL

/** Allocates a new _net_conn_ctx_t from the pool. Returns NULL if none are
 * available. */
static _net_conn_ctx_t *_net_conn_alloc(void) {
  for (size_t i = 0; i < NET_CONN_CAPACITY; i++) {
    _net_conn_ctx_t *ctx = &_net_conn_pool[i];
    if (sys_atomic_inc(&ctx->claimed) == 1) {
      ctx->stream = NULL;
      ctx->gone = false;
      ctx->fin_received = false;
      ctx->connect_done = false;
      ctx->connect_err = ERR_OK;
      ctx->last_byte = -1;
      ctx->pushback = -1;
      memset(&ctx->rx, 0, sizeof(ctx->rx));
      return ctx;
    }
    sys_atomic_dec(&ctx->claimed);
  }
  return NULL;
}

///////////////////////////////////////////////////////////////////////////////
// CONNECTED STREAM CALLBACKS

/** Tells the stream's readiness callback it can be read, or has ended: in
 * lwIP's context. A connection which isn't a stream yet, as net_connect()'s
 * isn't until a poll, keeps what arrives for when it is. */
static void _net_conn_notify(_net_conn_ctx_t *ctx) {
  sys_iostream_t *stream = ctx->stream;
  if (stream == NULL) {
    return;
  }
  sys_iostream_callback_t callback = stream->backend.net.callback;
  void *userdata = stream->backend.net.userdata;
  if (callback != NULL) {
    callback(stream, sys_iostream_event_read, userdata);
  }
}

/** TCP receive callback for a _net_conn_ctx_t. */
static err_t _net_conn_tcp_recv_cb(void *arg, struct tcp_pcb *tpcb,
                                   struct pbuf *p, err_t err) {
  (void)tpcb;
  _net_conn_ctx_t *ctx = (_net_conn_ctx_t *)arg;
  if (err != ERR_OK) {
    if (p != NULL) {
      pbuf_free(p);
    }
    return ERR_OK;
  }
  if (p == NULL) {
    // Remote FIN - nothing more will ever arrive; whatever is already
    // buffered in ctx->rx.tcp_rx remains readable. fin_received is what
    // _net_conn_ops_eof() reports once that buffered data (if any) is
    // drained - see its own doc on why sys_iostream_read() returning 0
    // alone can't distinguish this from "nothing sent yet". Also notify
    // once so the app can notice via its own sys_iostream_read() - the
    // standard "readable, but read() returns 0" idiom for EOF. Safe to
    // call sys_iostream_close() synchronously from within this callback
    // in response - unlike the POSIX backend there's no background
    // thread/waitgroup to deadlock against here (see private.h's own
    // threading-model doc), and calling tcp_close() from inside
    // tcp_recv()'s own callback on a NULL pbuf is the documented/
    // canonical raw-API pattern (see e.g. lwip/contrib/apps/tcpecho_raw/
    // tcpecho_raw.c's own tcpecho_raw_recv()).
    ctx->fin_received = true;
    _net_conn_notify(ctx);
    return ERR_OK;
  }
  if (ctx->rx.tcp_rx == NULL) {
    ctx->rx.tcp_rx = p;
  } else {
    pbuf_cat(ctx->rx.tcp_rx, p);
  }
  _net_conn_notify(ctx);
  return ERR_OK;
}

/** TCP error callback for a _net_conn_ctx_t. */
static void _net_conn_tcp_err_cb(void *arg, err_t err) {
  _net_conn_ctx_t *ctx = (_net_conn_ctx_t *)arg;
  if (ctx == NULL) {
    return;
  }
  // lwIP has already freed tpcb by the time this fires - never touch it
  // again (see tcp_err()'s own doc).
  ctx->gone = true;
  if (!ctx->connect_done) {
    ctx->connect_err = (err != ERR_OK) ? err : ERR_ABRT;
    ctx->connect_done = true;
  }
  _net_conn_notify(ctx); // reset, so it's ended
}

/** TCP connected callback for a _net_conn_ctx_t. */
static err_t _net_conn_tcp_connected_cb(void *arg, struct tcp_pcb *tpcb,
                                        err_t err) {
  (void)tpcb;
  _net_conn_ctx_t *ctx = (_net_conn_ctx_t *)arg;
  ctx->connect_err = err;
  ctx->connect_done = true;
  return ERR_OK;
}

/** UDP receive callback for a _net_conn_ctx_t. */
static void _net_conn_udp_recv_cb(void *arg, struct udp_pcb *upcb,
                                  struct pbuf *p, const ip_addr_t *addr,
                                  u16_t port) {
  (void)upcb;
  _net_conn_ctx_t *ctx = (_net_conn_ctx_t *)arg;
  if (p == NULL) {
    return;
  }
  // Matches net_open()'s own promise that this stream only ever sees
  // datagrams from the address/port it was opened against - done here in
  // application code, on an otherwise-unconnected pcb, rather than via
  // udp_connect()'s own built-in remote-address filtering (see net_open()'s
  // own doc).
  if (!ip_addr_cmp(addr, &ctx->udp_remote_ip) || port != ctx->udp_remote_port) {
    pbuf_free(p);
    return;
  }
  if (ctx->rx.udp_rx.count >= NET_CONN_UDP_QUEUE_CAPACITY) {
    pbuf_free(p); // best-effort - see NET_CONN_UDP_QUEUE_CAPACITY's own doc
    return;
  }
  size_t slot = (ctx->rx.udp_rx.head + ctx->rx.udp_rx.count) %
                NET_CONN_UDP_QUEUE_CAPACITY;
  ctx->rx.udp_rx.lengths[slot] = p->tot_len;
  ctx->rx.udp_rx.count++;
  if (ctx->rx.udp_rx.chain == NULL) {
    ctx->rx.udp_rx.chain = p;
  } else {
    pbuf_cat(ctx->rx.udp_rx.chain, p);
  }
  sys_iostream_callback_t callback = ctx->stream->backend.net.callback;
  void *userdata = ctx->stream->backend.net.userdata;
  if (callback != NULL) {
    callback(ctx->stream, sys_iostream_event_read, userdata);
  }
}

/** Reads buffered data from a _net_conn_ctx_t. For TCP this drains rx.tcp_rx
 * as a plain byte stream. For UDP, this only ever returns bytes from a single
 * datagram per call, preserving datagram boundaries. */
static size_t _net_conn_ops_read(sys_iostream_t *s, char *buf, size_t n) {
  _net_conn_ctx_t *ctx = (_net_conn_ctx_t *)s->backend.net.instance;
  if (n == 0) {
    return 0;
  }

#if PICO_CYW43_ARCH_POLL
  cyw43_arch_poll();
#endif

  size_t total = 0;
  if (ctx->pushback >= 0) {
    buf[total++] = (char)(uint8_t)ctx->pushback;
    ctx->last_byte = ctx->pushback;
    ctx->pushback = -1;
  }

  if (ctx->kind == _net_conn_udp) {
    if (total < n && ctx->rx.udp_rx.count > 0) {
      size_t front_len = ctx->rx.udp_rx.lengths[ctx->rx.udp_rx.head];
      size_t avail = front_len - ctx->rx.udp_rx.front_offset;
      size_t remain = n - total;
      size_t want = (remain < avail) ? remain : avail;
      u16_t copy_want = (u16_t)((want > 0xFFFFu) ? 0xFFFFu : want);
      cyw43_arch_lwip_begin();
      size_t got =
          pbuf_copy_partial(ctx->rx.udp_rx.chain, buf + total, copy_want, 0);
      ctx->rx.udp_rx.chain = pbuf_free_header(ctx->rx.udp_rx.chain, (u16_t)got);
      cyw43_arch_lwip_end();
      ctx->rx.udp_rx.front_offset += got;
      if (got > 0) {
        ctx->last_byte = (uint8_t)buf[total + got - 1];
      }
      total += got;
      if (ctx->rx.udp_rx.front_offset >= front_len) {
        ctx->rx.udp_rx.head =
            (ctx->rx.udp_rx.head + 1) % NET_CONN_UDP_QUEUE_CAPACITY;
        ctx->rx.udp_rx.count--;
        ctx->rx.udp_rx.front_offset = 0;
      }
      // never span into a second datagram within one call, whether or
      // not the caller's buffer had room left
    }
    return total;
  }

  if (total < n && ctx->rx.tcp_rx != NULL) {
    size_t remain = n - total;
    u16_t want = (u16_t)((remain > 0xFFFFu) ? 0xFFFFu : remain);
    cyw43_arch_lwip_begin();
    size_t got = pbuf_copy_partial(ctx->rx.tcp_rx, buf + total, want, 0);
    ctx->rx.tcp_rx = pbuf_free_header(ctx->rx.tcp_rx, (u16_t)got);
    if (!ctx->gone && got > 0) {
      tcp_recved(ctx->pcb.tcp, (u16_t)got);
    }
    cyw43_arch_lwip_end();
    if (got > 0) {
      ctx->last_byte = (uint8_t)buf[total + got - 1];
    }
    total += got;
  }

  return total;
}

/** Writes data to a _net_conn_ctx_t. Returns the number of bytes successfully
 * written. */
static size_t _net_conn_ops_write(sys_iostream_t *s, const char *buf,
                                  size_t n) {
  _net_conn_ctx_t *ctx = (_net_conn_ctx_t *)s->backend.net.instance;
  if (n == 0) {
    return 0;
  }

  // ctx->gone is set by _net_conn_tcp_err_cb() (an lwIP callback, so
  // already running with the lock held) - reading it needs the same lock
  // under pico_cyw43_arch_lwip_threadsafe_background, where that callback
  // can genuinely run concurrently with this function on a different
  // context, unlike under the poll architecture where nothing here is
  // truly concurrent. Check it inside the critical section rather than
  // before entering it.
  size_t written = 0;
  cyw43_arch_lwip_begin();
  if (ctx->gone) {
    cyw43_arch_lwip_end();
    return 0;
  }
  if (ctx->kind == _net_conn_tcp) {
    u16_t avail = tcp_sndbuf(ctx->pcb.tcp);
    u16_t want = (u16_t)((n < avail) ? n : avail);
    if (want > 0 &&
        tcp_write(ctx->pcb.tcp, buf, want, TCP_WRITE_FLAG_COPY) == ERR_OK) {
      tcp_output(ctx->pcb.tcp);
      written = want;
    }
  } else {
    size_t want =
        (n > NET_CONN_UDP_DGRAM_MAX_SIZE) ? NET_CONN_UDP_DGRAM_MAX_SIZE : n;
    struct pbuf *p = pbuf_alloc(PBUF_TRANSPORT, (u16_t)want, PBUF_RAM);
    if (p != NULL) {
      pbuf_take(p, buf, (u16_t)want);
      if (udp_sendto(ctx->pcb.udp, p, &ctx->udp_remote_ip,
                     ctx->udp_remote_port) == ERR_OK) {
        written = want;
      }
      pbuf_free(p);
    }
  }
  cyw43_arch_lwip_end();
  return written;
}

/** Seeks within a _net_conn_ctx_t. Only supports "undo the last read byte"
 * pattern used by sys_iostream_peek(). Returns 0 on success, -1 on failure. */
static ptrdiff_t _net_conn_ops_seek(sys_iostream_t *s, ptrdiff_t offset,
                                    bool abs) {
  _net_conn_ctx_t *ctx = (_net_conn_ctx_t *)s->backend.net.instance;
  if (abs || offset != -1 || ctx->last_byte < 0) {
    return -1;
  }
  ctx->pushback = ctx->last_byte;
  ctx->last_byte = -1;
  return 0;
}

/** Reports whether a _net_conn_ctx_t will never produce more data - a
 * clean remote FIN (ctx->fin_received) or an lwIP error/reset
 * (ctx->gone), either way. Meaningless (always false) for UDP, which has
 * no connection-level teardown to report. */
static bool _net_conn_ops_eof(sys_iostream_t *s) {
  _net_conn_ctx_t *ctx = (_net_conn_ctx_t *)s->backend.net.instance;
  cyw43_arch_lwip_begin();
  bool eof = ctx->gone || ctx->fin_received;
  cyw43_arch_lwip_end();
  return eof;
}

/** Sets the callback and userdata for a _net_conn_ctx_t. Always returns true.
 */
static bool _net_conn_ops_set_callback(sys_iostream_t *s,
                                       sys_iostream_callback_t callback,
                                       void *userdata) {
  cyw43_arch_lwip_begin();
  s->backend.net.userdata = userdata;
  s->backend.net.callback = callback;
  cyw43_arch_lwip_end();
  return true;
}

/** Closes a _net_conn_ctx_t, releasing any associated resources. */
static void _net_conn_ops_close(sys_iostream_t *s) {
  _net_conn_ctx_t *ctx = (_net_conn_ctx_t *)s->backend.net.instance;
  cyw43_arch_lwip_begin();
  if (!ctx->gone) {
    if (ctx->kind == _net_conn_tcp) {
      tcp_arg(ctx->pcb.tcp, NULL);
      tcp_recv(ctx->pcb.tcp, NULL);
      tcp_err(ctx->pcb.tcp, NULL);
      if (tcp_close(ctx->pcb.tcp) != ERR_OK) {
        tcp_abort(ctx->pcb.tcp); // simplification: no retry-via-tcp_poll()
                                 // like a full graceful close would do
      }
    } else {
      udp_recv(ctx->pcb.udp, NULL, NULL);
      udp_remove(ctx->pcb.udp);
    }
  }
  if (ctx->kind == _net_conn_tcp) {
    if (ctx->rx.tcp_rx != NULL) {
      pbuf_free(ctx->rx.tcp_rx);
      ctx->rx.tcp_rx = NULL;
    }
  } else if (ctx->rx.udp_rx.chain != NULL) {
    pbuf_free(ctx->rx.udp_rx.chain);
    ctx->rx.udp_rx.chain = NULL;
  }
  cyw43_arch_lwip_end();
  sys_atomic_dec(&ctx->claimed);
}

static const sys_iostream_ops_t _net_conn_ops = {
    .read = _net_conn_ops_read,
    .write = _net_conn_ops_write,
    .seek = _net_conn_ops_seek,
    .set_callback = _net_conn_ops_set_callback,
    .close = _net_conn_ops_close,
    .eof = _net_conn_ops_eof,
};

/** Finalizes a _net_conn_ctx_t and returns the associated sys_iostream_t.
 * Returns NULL on failure. */
static sys_iostream_t *_net_conn_finish(_net_conn_ctx_t *ctx) {
  sys_iostream_t *stream = _sys_iostream_alloc(&_net_conn_ops);
  if (stream == NULL) {
    cyw43_arch_lwip_begin();
    if (ctx->kind == _net_conn_tcp) {
      tcp_abort(ctx->pcb.tcp);
      if (ctx->rx.tcp_rx != NULL) {
        pbuf_free(ctx->rx.tcp_rx);
        ctx->rx.tcp_rx = NULL;
      }
    } else {
      udp_remove(ctx->pcb.udp);
    }
    cyw43_arch_lwip_end();
    sys_atomic_dec(&ctx->claimed);
    return NULL;
  }
  stream->backend.net.instance = ctx;
  stream->backend.net.callback = NULL;
  stream->backend.net.userdata = NULL;
  // Published under lwIP's lock, as its callbacks read it
  cyw43_arch_lwip_begin();
  ctx->stream = stream;
  cyw43_arch_lwip_end();
  return stream;
}

/** Wraps an existing TCP pcb in a _net_conn_ctx_t and returns the associated
 * sys_iostream_t. Returns NULL on failure. */
sys_iostream_t *_net_conn_wrap_tcp(struct tcp_pcb *pcb) {
  _net_conn_ctx_t *ctx = _net_conn_alloc();
  if (ctx == NULL) {
    cyw43_arch_lwip_begin();
    tcp_abort(pcb);
    cyw43_arch_lwip_end();
    return NULL;
  }
  ctx->kind = _net_conn_tcp;
  ctx->pcb.tcp = pcb;
  ctx->connect_done = true; // already connected - accepted, not dialed
  ctx->connect_err = ERR_OK;

  cyw43_arch_lwip_begin();
  tcp_arg(pcb, ctx);
  cyw43_arch_lwip_end();

  sys_iostream_t *stream = _net_conn_finish(ctx);
  if (stream == NULL) {
    return NULL; // _net_conn_finish() already aborted pcb on failure
  }
  cyw43_arch_lwip_begin();
  tcp_recv(pcb, _net_conn_tcp_recv_cb);
  tcp_err(pcb, _net_conn_tcp_err_cb);
  cyw43_arch_lwip_end();
  return stream;
}

///////////////////////////////////////////////////////////////////////////////
// OPENING

// A UDP stream, which needs no handshake: NULL, with ctx freed, if it can't be
static sys_iostream_t *_net_conn_open_udp(_net_conn_ctx_t *ctx,
                                          const ip_addr_t *ip, uint16_t port) {
  cyw43_arch_lwip_begin();
  struct udp_pcb *pcb = udp_new_ip_type(IPADDR_TYPE_ANY);
  cyw43_arch_lwip_end();
  if (pcb == NULL) {
    sys_atomic_dec(&ctx->claimed);
    return NULL;
  }
  ctx->kind = _net_conn_udp;
  ctx->pcb.udp = pcb;
  ctx->udp_remote_ip = *ip;
  ctx->udp_remote_port = port;

  sys_iostream_t *stream = _net_conn_finish(ctx);
  if (stream == NULL) {
    return NULL; // _net_conn_finish() already removed pcb on failure
  }
  cyw43_arch_lwip_begin();
  udp_recv(pcb, _net_conn_udp_recv_cb, ctx);
  cyw43_arch_lwip_end();
  return stream;
}

// Starts a TCP handshake, which sets ctx->connect_done when it ends: false,
// with ctx freed, if it can't be started
static bool _net_conn_start_tcp(_net_conn_ctx_t *ctx, const ip_addr_t *ip,
                                uint16_t port) {
  cyw43_arch_lwip_begin();
  struct tcp_pcb *pcb = tcp_new_ip_type(IPADDR_TYPE_ANY);
  if (pcb != NULL) {
    tcp_arg(pcb, ctx);
    tcp_err(pcb, _net_conn_tcp_err_cb);
    // From the start, so what arrives before it's a stream is kept, rather
    // than taken and freed by lwIP's own handler
    tcp_recv(pcb, _net_conn_tcp_recv_cb);
    if (tcp_connect(pcb, ip, port, _net_conn_tcp_connected_cb) != ERR_OK) {
      tcp_abort(pcb);
      pcb = NULL;
    }
  }
  cyw43_arch_lwip_end();
  if (pcb == NULL) {
    sys_atomic_dec(&ctx->claimed);
    return false;
  }
  ctx->kind = _net_conn_tcp;
  ctx->pcb.tcp = pcb;
  return true;
}

// Whether a TCP handshake's ended, and if so, how
static bool _net_conn_tcp_done(_net_conn_ctx_t *ctx, bool *connected) {
  cyw43_arch_lwip_begin();
  bool done = ctx->connect_done;
  *connected = done && ctx->connect_err == ERR_OK && !ctx->gone;
  cyw43_arch_lwip_end();
  return done;
}

// A TCP handshake which failed, or which isn't wanted: ctx is freed
static void _net_conn_abort_tcp(_net_conn_ctx_t *ctx) {
  cyw43_arch_lwip_begin();
  if (!ctx->gone) {
    tcp_abort(ctx->pcb.tcp);
  }
  if (ctx->rx.tcp_rx != NULL) {
    pbuf_free(ctx->rx.tcp_rx);
    ctx->rx.tcp_rx = NULL;
  }
  cyw43_arch_lwip_end();
  sys_atomic_dec(&ctx->claimed);
}

// A TCP handshake which succeeded: its stream, or NULL, with it aborted
static sys_iostream_t *_net_conn_connected_tcp(_net_conn_ctx_t *ctx) {
  return _net_conn_finish(ctx); // which aborts pcb on failure
}

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/** Opens a new network connection and returns the associated sys_iostream_t.
 * Returns NULL on failure. */
sys_iostream_t *net_open(net_proto_t proto, const net_addr_t *addr,
                         uint16_t port, uint32_t timeout_ms) {
  if (addr == NULL || !cyw43_is_initialized(&cyw43_state)) {
    return NULL;
  }
  ip_addr_t ip;
  if (!_net_addr_to_ipaddr(addr, &ip)) {
    return NULL;
  }

  _net_conn_ctx_t *ctx = _net_conn_alloc();
  if (ctx == NULL) {
    return NULL;
  }
  if (proto == net_proto_udp) {
    return _net_conn_open_udp(ctx, &ip, port);
  }
  if (!_net_conn_start_tcp(ctx, &ip, port)) {
    return NULL;
  }

  uint32_t wait_ms =
      (timeout_ms != 0) ? timeout_ms : NET_OPEN_DEFAULT_TIMEOUT_MS;
  uint64_t start = sys_timestamp_ms();
  bool connected = false;
  while (!_net_conn_tcp_done(ctx, &connected) &&
         sys_timestamp_ms() - start < wait_ms) {
#if PICO_CYW43_ARCH_POLL
    cyw43_arch_poll();
#endif
    sys_sleep_ms(NET_CONN_POLL_MS);
  }
  if (!connected) {
    _net_conn_abort_tcp(ctx);
    return NULL;
  }
  return _net_conn_connected_tcp(ctx);
}

///////////////////////////////////////////////////////////////////////////////
// CONNECTING WITHOUT WAITING (net_connect()), under the shared lock

typedef struct {
  uint32_t id;            // 0 if it's free
  _net_conn_ctx_t *ctx;   // a TCP handshake, or NULL
  sys_iostream_t *stream; // a UDP stream, made at once, or NULL
  uint64_t deadline;      // in sys_timestamp_ms()
} _net_connect_t;

static _net_connect_t _net_connects[NET_CONNECT_CAPACITY];
static uint32_t _net_connect_next = 0;

static void _net_connect_free(_net_connect_t *slot) {
  if (slot->ctx != NULL) {
    _net_conn_abort_tcp(slot->ctx);
  }
  if (slot->stream != NULL) {
    sys_iostream_close(slot->stream);
  }
  slot->id = 0;
  slot->ctx = NULL;
  slot->stream = NULL;
}

uint32_t net_connect(net_proto_t proto, const net_addr_t *addr, uint16_t port,
                     uint32_t timeout_ms) {
  ip_addr_t ip;
  if (addr == NULL || !cyw43_is_initialized(&cyw43_state) ||
      !_net_addr_to_ipaddr(addr, &ip)) {
    return 0;
  }
  uint32_t id = 0;
  _net_sync_shared_lock();
  _net_connect_t *slot = NULL;
  for (size_t i = 0; i < NET_CONNECT_CAPACITY && slot == NULL; i++) {
    if (_net_connects[i].id == 0) {
      slot = &_net_connects[i];
    }
  }
  _net_conn_ctx_t *ctx =
      slot != NULL && _net_hid_device() != NULL ? _net_conn_alloc() : NULL;
  if (ctx != NULL) {
    if (proto == net_proto_udp) {
      slot->stream = _net_conn_open_udp(ctx, &ip, port);
      slot->ctx = NULL;
    } else if (_net_conn_start_tcp(ctx, &ip, port)) {
      slot->ctx = ctx;
      slot->stream = NULL;
    } else {
      ctx = NULL;
    }
  }
  if (ctx != NULL && (slot->ctx != NULL || slot->stream != NULL)) {
    do {
      id = ++_net_connect_next;
    } while (id == 0);
    slot->id = id;
    slot->deadline =
        sys_timestamp_ms() +
        (timeout_ms != 0 ? timeout_ms : NET_OPEN_DEFAULT_TIMEOUT_MS);
  }
  _net_sync_shared_unlock();
  return id;
}

void net_connect_cancel(uint32_t id) {
  if (id == 0) {
    return;
  }
  _net_sync_shared_lock();
  for (size_t i = 0; i < NET_CONNECT_CAPACITY; i++) {
    if (_net_connects[i].id == id) {
      _net_connect_free(&_net_connects[i]);
    }
  }
  _net_sync_shared_unlock();
}

void _net_connect_cancel_all(void) {
  for (size_t i = 0; i < NET_CONNECT_CAPACITY; i++) {
    if (_net_connects[i].id != 0) {
      _net_connect_free(&_net_connects[i]);
    }
  }
}

// Each which has connected, failed or run out of time is queued, and nothing
// waits. One whose event can't be queued is kept, as failed if its stream was
// made, for the next poll.
// Under the poll architecture, hw_poll() drives lwIP, not this: it's called
// with the shared lock held, which lwIP's callbacks may take.
bool _net_connect_poll(hid_device_t *device) {
  bool queued = false;
  uint64_t now = sys_timestamp_ms();
  for (size_t i = 0; i < NET_CONNECT_CAPACITY; i++) {
    _net_connect_t *slot = &_net_connects[i];
    if (slot->id == 0) {
      continue;
    }
    sys_iostream_t *stream = slot->stream;
    slot->stream = NULL;
    if (slot->ctx != NULL) {
      bool connected = false;
      bool done = _net_conn_tcp_done(slot->ctx, &connected);
      if (!done && now < slot->deadline) {
        continue;
      }
      if (connected) {
        stream = _net_conn_connected_tcp(slot->ctx);
      } else {
        _net_conn_abort_tcp(slot->ctx);
      }
      slot->ctx = NULL;
    }
    if (!_net_hid_queue_connection(device, slot->id, stream)) {
      break; // kept, failed, for the next poll
    }
    slot->id = 0;
    queued = true;
  }
  return queued;
}
