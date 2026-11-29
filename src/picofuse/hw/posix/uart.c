#include "../../sys/iostream/iostream.h"
#include "../../sys/posix/watch.h"
#include <errno.h>
#include <fcntl.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <poll.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>


///////////////////////////////////////////////////////////////////////////////
// TYPES

// One heap-allocated context per open device - unlike Pico's fixed
// NUM_UARTS instances, POSIX device paths are unbounded, so there's no
// fixed-size pool to embed this in. Its descriptor's non-blocking: a read
// takes what the OS's own input buffer has, and it's watched (see
// sys/posix/watch.h) while there's a callback, which is told each time more
// arrives.
typedef struct {
  int fd;
  bool watched;        // the watcher has it, while there's a callback
  sys_mutex_t *lock;   // guards everything below, and the stream's callback
  sys_iostream_t *stream;
  // sys_iostream_peek() reads one byte then calls seek(s, -1, false) to
  // undo it (iostream.h's own contract) - last_byte is whatever read()
  // most recently handed back, and seek(-1) moves it into pushback for
  // the next read() to return again before reading the device.
  int last_byte;
  int pushback;
} _hw_uart_ctx_t;

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

static bool _hw_uart_termios_baud(uint32_t baud_rate, speed_t *out_speed) {
  switch (baud_rate) {
  case 50:
    *out_speed = B50;
    return true;
  case 75:
    *out_speed = B75;
    return true;
  case 110:
    *out_speed = B110;
    return true;
  case 134:
    *out_speed = B134;
    return true;
  case 150:
    *out_speed = B150;
    return true;
  case 200:
    *out_speed = B200;
    return true;
  case 300:
    *out_speed = B300;
    return true;
  case 600:
    *out_speed = B600;
    return true;
  case 1200:
    *out_speed = B1200;
    return true;
  case 1800:
    *out_speed = B1800;
    return true;
  case 2400:
    *out_speed = B2400;
    return true;
  case 4800:
    *out_speed = B4800;
    return true;
  case 9600:
    *out_speed = B9600;
    return true;
  case 19200:
    *out_speed = B19200;
    return true;
  case 38400:
    *out_speed = B38400;
    return true;
  case 57600:
    *out_speed = B57600;
    return true;
  case 115200:
    *out_speed = B115200;
    return true;
  case 230400:
    *out_speed = B230400;
    return true;
  default:
    return false;
  }
}

static hw_uart_config_t _hw_uart_default_config(void) {
  return (hw_uart_config_t){
      .cts_pin = NULL,
      .rts_pin = NULL,
      .data_bits = hw_uart_data_bits_8,
      .stop_bits = hw_uart_stop_bits_1,
      .parity = hw_uart_parity_none,
      .flow_control = hw_uart_flow_control_none,
      .unbuffered = false,
  };
}

/** @brief Applies data bits/stop bits/parity/flow control to `tio`. False
 * if `settings` asked for something termios can't express (an
 * unrecognized enum value, or one-sided CTS/RTS-only flow control). */
static bool _hw_uart_apply_format(struct termios *tio,
                                  const hw_uart_config_t *settings) {
  tio->c_cflag &= (tcflag_t)~CSIZE;
  switch (settings->data_bits) {
  case hw_uart_data_bits_5:
    tio->c_cflag |= CS5;
    break;
  case hw_uart_data_bits_6:
    tio->c_cflag |= CS6;
    break;
  case hw_uart_data_bits_7:
    tio->c_cflag |= CS7;
    break;
  case hw_uart_data_bits_8:
    tio->c_cflag |= CS8;
    break;
  default:
    return false;
  }

  if (settings->stop_bits == hw_uart_stop_bits_2) {
    tio->c_cflag |= CSTOPB;
  } else if (settings->stop_bits == hw_uart_stop_bits_1) {
    tio->c_cflag &= (tcflag_t)~CSTOPB;
  } else {
    return false;
  }

  switch (settings->parity) {
  case hw_uart_parity_none:
    tio->c_cflag &= (tcflag_t) ~(PARENB | PARODD);
    break;
  case hw_uart_parity_even:
    tio->c_cflag |= PARENB;
    tio->c_cflag &= (tcflag_t)~PARODD;
    break;
  case hw_uart_parity_odd:
    tio->c_cflag |= PARENB | PARODD;
    break;
  default:
    return false;
  }

  switch (settings->flow_control) {
  case hw_uart_flow_control_none:
    tio->c_cflag &= (tcflag_t)~CRTSCTS;
    break;
  case hw_uart_flow_control_cts_rts:
    tio->c_cflag |= CRTSCTS;
    break;
  case hw_uart_flow_control_cts:
  case hw_uart_flow_control_rts:
    // termios only exposes combined RTS/CTS flow control, not one side
    // alone - reject rather than silently applying both or neither.
    return false;
  default:
    return false;
  }

  tio->c_cflag |= (tcflag_t)(CLOCAL | CREAD);
  return true;
}

// On the watcher's thread, each time more arrives
static void _hw_uart_ready(void *arg) {
  _hw_uart_ctx_t *ctx = (_hw_uart_ctx_t *)arg;
  sys_mutex_lock(ctx->lock);
  sys_iostream_callback_t callback = ctx->stream->backend.uart.callback;
  void *userdata = ctx->stream->backend.uart.userdata;
  sys_mutex_unlock(ctx->lock);
  if (callback != NULL) {
    callback(ctx->stream, sys_iostream_event_read, userdata);
  }
}

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS - OPS

// A byte which was peeked at, then what the device has, without waiting
static size_t _hw_uart_ops_read(sys_iostream_t *s, char *buf, size_t n) {
  _hw_uart_ctx_t *ctx = (_hw_uart_ctx_t *)s->backend.uart.instance;

  sys_mutex_lock(ctx->lock);
  size_t read_n = 0;
  if (ctx->pushback >= 0 && read_n < n) {
    buf[read_n++] = (char)(uint8_t)ctx->pushback;
    ctx->last_byte = ctx->pushback;
    ctx->pushback = -1;
  }
  while (read_n < n) {
    ssize_t got = read(ctx->fd, buf + read_n, n - read_n);
    if (got < 0 && errno == EINTR) {
      continue;
    }
    if (got <= 0) {
      break; // nothing more, or it's gone
    }
    read_n += (size_t)got;
    ctx->last_byte = (uint8_t)buf[read_n - 1];
  }
  sys_mutex_unlock(ctx->lock);
  return read_n;
}

// All of it, waiting for room in the OS's own output buffer when it's full, as
// the descriptor's non-blocking for reads
static size_t _hw_uart_ops_write(sys_iostream_t *s, const char *buf, size_t n) {
  _hw_uart_ctx_t *ctx = (_hw_uart_ctx_t *)s->backend.uart.instance;
  size_t written = 0;
  while (written < n) {
    ssize_t put = write(ctx->fd, buf + written, n - written);
    if (put > 0) {
      written += (size_t)put;
    } else if (put < 0 && errno == EINTR) {
      continue;
    } else if (put < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      struct pollfd pfd = {.fd = ctx->fd, .events = POLLOUT};
      if (poll(&pfd, 1, -1) < 0 && errno != EINTR) {
        break;
      }
    } else {
      break;
    }
  }
  return written;
}

// The only seek this stream supports is sys_iostream_peek()'s own "undo
// the single byte I just read" pattern.
static ptrdiff_t _hw_uart_ops_seek(sys_iostream_t *s, ptrdiff_t offset,
                                   bool abs) {
  _hw_uart_ctx_t *ctx = (_hw_uart_ctx_t *)s->backend.uart.instance;
  if (abs || offset != -1) {
    return -1;
  }
  sys_mutex_lock(ctx->lock);
  bool ok = ctx->last_byte >= 0;
  if (ok) {
    ctx->pushback = ctx->last_byte;
    ctx->last_byte = -1;
  }
  sys_mutex_unlock(ctx->lock);
  return ok ? 0 : -1;
}

// Watched while there's a callback. The watch and the callback change together,
// under the lock, so a callback which runs at once, as there's data already, sees
// it set, and a removal and an addition at the same time can't leave them
// apart. Removing it then waits, outside the lock, which the callback takes, for
// a callback which is running. A byte which was peeked at isn't the device's any
// more, so the watcher won't report it: the callback's told about it here,
// before this returns.
static bool _hw_uart_ops_set_callback(sys_iostream_t *s,
                                      sys_iostream_callback_t callback,
                                      void *userdata) {
  _hw_uart_ctx_t *ctx = (_hw_uart_ctx_t *)s->backend.uart.instance;
  if (callback == NULL) {
    sys_mutex_lock(ctx->lock);
    if (ctx->watched) {
      _sys_watch_cancel(ctx->fd);
      ctx->watched = false;
    }
    s->backend.uart.callback = NULL;
    s->backend.uart.userdata = NULL;
    sys_mutex_unlock(ctx->lock);
    _sys_watch_wait(ctx->fd);
    return true;
  }
  sys_mutex_lock(ctx->lock);
  s->backend.uart.userdata = userdata;
  s->backend.uart.callback = callback;
  if (!ctx->watched) {
    ctx->watched = _sys_watch_add(ctx->fd, _hw_uart_ready, ctx);
  }
  bool watched = ctx->watched;
  if (!watched) {
    s->backend.uart.callback = NULL;
    s->backend.uart.userdata = NULL;
  }
  bool peeked = ctx->pushback >= 0;
  sys_mutex_unlock(ctx->lock);

  if (watched && peeked) {
    callback(s, sys_iostream_event_read, userdata);
  }
  return watched;
}

// Not watched, so its callback isn't running, before it's closed
static void _hw_uart_ops_close(sys_iostream_t *s) {
  _hw_uart_ctx_t *ctx = (_hw_uart_ctx_t *)s->backend.uart.instance;
  _sys_watch_remove(ctx->fd);
  sys_mutex_deinit(ctx->lock);
  close(ctx->fd);
  sys_free(ctx);
}

static const sys_iostream_ops_t _hw_uart_ops = {
    .read = _hw_uart_ops_read,
    .write = _hw_uart_ops_write,
    .seek = _hw_uart_ops_seek,
    .set_callback = _hw_uart_ops_set_callback,
    .close = _hw_uart_ops_close,
};

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

/** Stub implementation: host platforms have no GPIO pins for a serial
 * port - see hw_uart_init_device(). */
sys_iostream_t *hw_uart_init(const hw_gpio_t *rx_pin, const hw_gpio_t *tx_pin,
                             uint32_t baud_rate,
                             const hw_uart_config_t *config) {
  sys_debugf("hw",
             "uart_init: unsupported on this target (rx=%p tx=%p "
             "baud=%u config=%p)",
             (void *)rx_pin, (void *)tx_pin, baud_rate, (void *)config);
  (void)rx_pin;
  (void)tx_pin;
  (void)baud_rate;
  (void)config;
  return NULL;
}

sys_iostream_t *hw_uart_init_device(const char *device, uint32_t baud_rate,
                                    const hw_uart_config_t *config) {
  sys_debugf("hw", "uart_init_device: device=%s baud=%u config=%p",
             device != NULL ? device : "(null)", baud_rate, (void *)config);

  if (device == NULL || device[0] == '\0' || baud_rate == 0) {
    return NULL;
  }

  hw_uart_config_t settings =
      config != NULL ? *config : _hw_uart_default_config();

  speed_t speed;
  if (!_hw_uart_termios_baud(baud_rate, &speed)) {
    return NULL;
  }

  int fd = open(device, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0) {
    return NULL;
  }

  struct termios tio;
  if (tcgetattr(fd, &tio) != 0) {
    close(fd);
    return NULL;
  }
  cfmakeraw(&tio); // no line discipline processing - just bytes
  if (cfsetspeed(&tio, speed) != 0 || !_hw_uart_apply_format(&tio, &settings)) {
    close(fd);
    return NULL;
  }
  if (tcflush(fd, TCIOFLUSH) != 0 || tcsetattr(fd, TCSANOW, &tio) != 0) {
    close(fd);
    return NULL;
  }

  _hw_uart_ctx_t *ctx = sys_malloc(sizeof(_hw_uart_ctx_t));
  if (ctx == NULL) {
    close(fd);
    return NULL;
  }
  memset(ctx, 0, sizeof(*ctx));
  ctx->fd = fd;
  ctx->last_byte = -1;
  ctx->pushback = -1;
  ctx->lock = sys_mutex_init();
  if (ctx->lock == NULL) {
    close(fd);
    sys_free(ctx);
    return NULL;
  }

  sys_iostream_t *stream = _sys_iostream_alloc(&_hw_uart_ops);
  if (stream == NULL) {
    sys_mutex_deinit(ctx->lock);
    close(fd);
    sys_free(ctx);
    return NULL;
  }

  ctx->stream = stream;
  stream->backend.uart.instance = ctx;
  stream->backend.uart.callback = NULL;
  stream->backend.uart.userdata = NULL;
  return stream;
}

///////////////////////////////////////////////////////////////////////////////
// METHODS

// tcdrain(2) has no portable non-blocking or bounded-wait form, so
// timeout_ms is accepted for interface consistency but not enforced -
// see hw_uart_flush()'s own doc.
bool hw_uart_flush(sys_iostream_t *uart, uint32_t timeout_ms) {
  (void)timeout_ms;
  if (uart == NULL || uart->ops != &_hw_uart_ops) {
    return false;
  }
  _hw_uart_ctx_t *ctx = (_hw_uart_ctx_t *)uart->backend.uart.instance;
  return tcdrain(ctx->fd) == 0;
}
