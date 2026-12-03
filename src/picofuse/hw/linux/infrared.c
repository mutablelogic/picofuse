#include "../../sys/posix/watch.h"
#include <errno.h>
#include <fcntl.h>
#include <linux/lirc.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

// Infrared through the kernel's LIRC devices, /dev/lircN, which gpio-ir and
// gpio-ir-tx (Raspberry Pi overlays), USB receivers, and rc-loopback make.
// Receiving reads the device in mode2, where each word's a pulse, a space or a
// timeout, and its length in microseconds, on the watcher's thread when it's
// readable (see sys/posix/watch.h), as evdev's HID devices are. Transmitting
// writes pulses and spaces, which the kernel returns from once they're sent.
//
// After a timeout, the kernel reports the gap before the next pulse as a
// space, which isn't passed on, as a timeout's already ended the frame. An
// overflow, where the kernel's lost timings, is a timeout too.

#define HW_INFRARED_DEFAULT_CARRIER_FREQ 38000u
#define HW_INFRARED_DEFAULT_TIMEOUT_US 50000u

///////////////////////////////////////////////////////////////////////////////
// TYPES

struct hw_infrared_t {
  sys_atomic_t used;
  int rx_fd; // or -1
  int tx_fd; // or -1

  // Receiving: the callback's changed with the device unwatched
  hw_infrared_callback_t callback;
  void *userdata;
  bool idle; // a space read now is the gap after a timeout
};

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

static hw_infrared_t _hw_infrared_pool[HW_INFRARED_CAPACITY];

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

static int _hw_infrared_open(const char *path, int flags) {
  int fd;
  do {
    fd = open(path, flags | O_CLOEXEC);
  } while (fd < 0 && errno == EINTR);
  if (fd < 0) {
    sys_debugf("hw", "infrared: can't open %s: %s", path, strerror(errno));
  }
  return fd;
}

static uint32_t _hw_infrared_features(int fd) {
  uint32_t features = 0;
  if (ioctl(fd, LIRC_GET_FEATURES, &features) != 0) {
    return 0;
  }
  return features;
}

// Its words, as they arrive, on the watcher's thread
static void _hw_infrared_ready(void *context) {
  hw_infrared_t *ir = context;
  uint32_t words[64];
  for (;;) {
    ssize_t n = read(ir->rx_fd, words, sizeof(words));
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n <= 0) {
      break; // nothing more, or it's gone
    }
    for (size_t i = 0; i < (size_t)n / sizeof(words[0]); i++) {
      uint32_t word = words[i];
      uint32_t duration = LIRC_VALUE(word);
      hw_infrared_event_t event;
      if (LIRC_IS_PULSE(word)) {
        event = hw_infrared_event_mark;
        ir->idle = false;
      } else if (LIRC_IS_SPACE(word) && !ir->idle) {
        event = hw_infrared_event_space;
      } else if ((LIRC_IS_TIMEOUT(word) || LIRC_IS_OVERFLOW(word)) && !ir->idle) {
        // An overflow's lost timings, so the frame's ended as a timeout ends
        // it, rather than joined to what comes next
        event = hw_infrared_event_timeout;
        ir->idle = true;
      } else {
        continue; // the gap after a timeout, or the end of one already
      }
      if (ir->callback != NULL) {
        ir->callback(ir, event, duration, ir->userdata);
      }
    }
  }
}

// Reads what's there, and drops it
static void _hw_infrared_drain(int fd) {
  uint32_t words[64];
  while (read(fd, words, sizeof(words)) > 0) {
  }
}

static void _hw_infrared_close(hw_infrared_t *ir) {
  if (ir->rx_fd >= 0) {
    _sys_watch_remove(ir->rx_fd);
    close(ir->rx_fd);
  }
  if (ir->tx_fd >= 0) {
    close(ir->tx_fd);
  }
  ir->rx_fd = -1;
  ir->tx_fd = -1;
  ir->callback = NULL;
  ir->userdata = NULL;
  sys_atomic_set(&ir->used, 0);
}

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

hw_infrared_t *hw_infrared_init(hw_gpio_t *rx_pin, hw_gpio_t *tx_pin,
                                const hw_infrared_config_t *config) {
  (void)rx_pin;
  (void)tx_pin;
  (void)config;
  return NULL;
}

hw_infrared_t *hw_infrared_init_device(const char *rx_device, const char *tx_device,
                                       const hw_infrared_config_t *config) {
  if (rx_device == NULL && tx_device == NULL) {
    return NULL;
  }
  hw_infrared_t *ir = NULL;
  for (size_t i = 0; ir == NULL && i < HW_INFRARED_CAPACITY; i++) {
    uint32_t expected = 0;
    if (sys_atomic_compare_swap(&_hw_infrared_pool[i].used, &expected, 1)) {
      ir = &_hw_infrared_pool[i];
    }
  }
  if (ir == NULL) {
    return NULL;
  }
  ir->rx_fd = -1;
  ir->tx_fd = -1;
  ir->callback = NULL;
  ir->userdata = NULL;
  ir->idle = true;

  // Sending pulses and spaces, on its carrier, if it can set one
  if (tx_device != NULL) {
    ir->tx_fd = _hw_infrared_open(tx_device, O_WRONLY);
    uint32_t mode = LIRC_MODE_PULSE;
    if (ir->tx_fd < 0 || (_hw_infrared_features(ir->tx_fd) & LIRC_CAN_SEND_PULSE) == 0 ||
        ioctl(ir->tx_fd, LIRC_SET_SEND_MODE, &mode) != 0) {
      sys_debugf("hw", "infrared: %s can't send pulses", tx_device);
      _hw_infrared_close(ir);
      return NULL;
    }
    uint32_t carrier = config != NULL && config->carrier_freq != 0
                           ? config->carrier_freq
                           : HW_INFRARED_DEFAULT_CARRIER_FREQ;
    if ((_hw_infrared_features(ir->tx_fd) & LIRC_CAN_SET_SEND_CARRIER) != 0 &&
        ioctl(ir->tx_fd, LIRC_SET_SEND_CARRIER, &carrier) != 0) {
      sys_debugf("hw", "infrared: %s can't send at %u Hz", tx_device, carrier);
      _hw_infrared_close(ir);
      return NULL;
    }
  }

  // Receiving in mode2, with its timeout, within what it can do, if it can
  // set one
  if (rx_device != NULL) {
    ir->rx_fd = _hw_infrared_open(rx_device, O_RDONLY | O_NONBLOCK);
    uint32_t mode = LIRC_MODE_MODE2;
    if (ir->rx_fd < 0 || (_hw_infrared_features(ir->rx_fd) & LIRC_CAN_REC_MODE2) == 0 ||
        ioctl(ir->rx_fd, LIRC_SET_REC_MODE, &mode) != 0) {
      sys_debugf("hw", "infrared: %s can't receive pulses", rx_device);
      _hw_infrared_close(ir);
      return NULL;
    }
    uint32_t timeout = config != NULL && config->timeout_us != 0
                           ? config->timeout_us
                           : HW_INFRARED_DEFAULT_TIMEOUT_US;
    uint32_t least = 0, most = 0;
    if (ioctl(ir->rx_fd, LIRC_GET_MIN_TIMEOUT, &least) == 0 &&
        ioctl(ir->rx_fd, LIRC_GET_MAX_TIMEOUT, &most) == 0 && least <= most) {
      timeout = timeout < least ? least : timeout > most ? most : timeout;
      if (ioctl(ir->rx_fd, LIRC_SET_REC_TIMEOUT, &timeout) != 0) {
        sys_debugf("hw", "infrared: %s can't time out after %u us", rx_device, timeout);
      }
    }
    if (!_sys_watch_add(ir->rx_fd, _hw_infrared_ready, ir)) {
      _hw_infrared_close(ir);
      return NULL;
    }
  }
  return ir;
}

void hw_infrared_deinit(hw_infrared_t *ir) {
  if (ir == NULL || sys_atomic_get(&ir->used) == 0) {
    return;
  }
  _hw_infrared_close(ir);
}

///////////////////////////////////////////////////////////////////////////////
// PROPERTIES

bool hw_infrared_can_receive(const hw_infrared_t *ir) {
  return ir != NULL && ir->rx_fd >= 0;
}

bool hw_infrared_can_send(const hw_infrared_t *ir) {
  return ir != NULL && ir->tx_fd >= 0;
}

///////////////////////////////////////////////////////////////////////////////
// METHODS

// The device's unwatched while the callback's changed, so it's not running,
// and what it read before is dropped, as it was for the last callback.
// Watching it again reads what's arrived since, as that's readable.
bool hw_infrared_set_callback(hw_infrared_t *ir, hw_infrared_callback_t callback,
                              void *userdata) {
  if (ir == NULL || ir->rx_fd < 0) {
    return false;
  }
  _sys_watch_remove(ir->rx_fd);
  _hw_infrared_drain(ir->rx_fd);
  ir->idle = true;
  ir->callback = callback;
  ir->userdata = userdata;
  return _sys_watch_add(ir->rx_fd, _hw_infrared_ready, ir);
}

// The kernel takes an odd number, from a pulse to a pulse, and returns once
// they're sent, so a last space is waited for here
bool hw_infrared_transmit(hw_infrared_t *ir, const uint32_t *durations_us, size_t count) {
  if (ir == NULL || ir->tx_fd < 0 || (durations_us == NULL && count > 0)) {
    return false;
  }
  size_t pulses = count % 2 == 0 && count > 0 ? count - 1 : count;
  if (pulses > 0) {
    size_t size = pulses * sizeof(uint32_t);
    ssize_t n;
    do {
      n = write(ir->tx_fd, durations_us, size);
    } while (n < 0 && errno == EINTR);
    if (n != (ssize_t)size) {
      sys_debugf("hw", "infrared: can't send %zu durations: %s", pulses,
                 n < 0 ? strerror(errno) : "short write");
      return false;
    }
  }
  if (pulses < count) {
    uint64_t ms = ((uint64_t)durations_us[count - 1] + 999) / 1000;
    sys_sleep_ms((uint32_t)ms);
  }
  return true;
}
