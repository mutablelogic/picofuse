#include "../../sys/pico/sync.h"
#include "../deviceio/private.h"
#include <assert.h>
#include <hardware/i2c.h>
#include <hardware/irq.h>
#include <hardware/sync.h>
#include <pico/mutex.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

///////////////////////////////////////////////////////////////////////////////
// TYPES

// Per-adapter (i2c0/i2c1) shared state
typedef struct hw_i2c_bus_t {
  i2c_inst_t *instance;
  hw_gpio_t *sda_pin;
  hw_gpio_t *scl_pin;
  mutex_t lock; // takes turns at starting blocking transfers
  size_t refcount;
  bool owns_pins;

  // The bus, while a transfer is using it, which is claimed and released under
  // the shared critical section, as a transfer in the background releases it
  // from its interrupt
  volatile bool busy;

  // The transfer in the background, which the interrupt feeds and drains
  hw_deviceio_t *volatile device; // whose it is, or NULL
  uint8_t *data;
  size_t tx;
  size_t rx;
  size_t sent;     // commands written to the transmit FIFO, of tx + rx
  size_t received; // bytes read from the receive FIFO, of rx
  volatile bool failed;
  hw_deviceio_callback_t callback;
  void *userdata;
} hw_i2c_bus_t;

// Per-device context
typedef struct hw_i2c_ctx_t {
  hw_i2c_bus_t *bus;
  uint8_t addr;

  // Set once it's being deinitialized, when no transfer can start; while it
  // has the bus, from a transfer's claim to its release, which is set and
  // cleared under the same lock as the claim; and while its transfer's
  // callback runs. Deinitializing waits for neither to be set.
  volatile bool closing;
  volatile bool active;
  volatile bool calling;

  // A register write which doesn't fit on the stack, while it has the bus:
  // grown as it's needed, and freed when it's deinitialized
  uint8_t *buffer;
  size_t size;
} hw_i2c_ctx_t;

static_assert(sizeof(hw_i2c_ctx_t) <= HW_DEVICEIO_CONTEXT_SIZE,
              "hw_i2c_ctx_t too large for hw_deviceio_t's embedded context");

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

static hw_i2c_bus_t _hw_i2c_bus[NUM_I2CS] = {0};

// Each block's interrupt, once its handler's installed, and the core it's
// enabled on, which outlives the bus: a bus deinitialized on the other core
// can't disable it, so leaves it for the bus to use again
static bool _hw_i2c_irq_installed[NUM_I2CS] = {false};
static uint _hw_i2c_irq_core[NUM_I2CS] = {0};

///////////////////////////////////////////////////////////////////////////////
// FORWARD DECLARATIONS

/** @brief Valid 7-bit addresses exclude the reserved 0000xxx/1111xxx
 * blocks, per the I2C spec. */
static inline bool _hw_i2c_valid_addr(uint8_t addr) {
  if (addr < 0x08 || addr > 0x77) {
    return false;
  }
  return (addr & 0x78u) != 0x00u && (addr & 0x78u) != 0x78u;
}

/** @brief RP2040/RP2350: each GPIO's low 2 bits fix which I2C instance and
 * signal (SDA/SCL) it can serve - pin 0=I2C0 SDA, 1=I2C0 SCL, 2=I2C1 SDA,
 * 3=I2C1 SCL, repeating every 4 pins. */
static inline bool _hw_i2c_pin_matches(const hw_gpio_t *pin, uint8_t index,
                                       uint8_t signal_offset) {
  if (pin == NULL) {
    return false;
  }
  uint8_t pin_num = hw_gpio_pin(pin);
  return (pin_num & 0x3u) == (uint8_t)(index * 2u + signal_offset);
}

/** @brief Wrapper around i2c_write_blocking() and i2c_write_timeout_us()  */
static inline int _hw_i2c_write(i2c_inst_t *instance, uint8_t addr,
                                const uint8_t *data, size_t len, bool nostop,
                                uint32_t timeout_ms) {
  if (timeout_ms == 0) {
    return i2c_write_blocking(instance, addr, data, len, nostop);
  }
  return i2c_write_timeout_us(instance, addr, data, len, nostop,
                              timeout_ms * 1000u);
}

/** @brief Wrapper around i2c_read_blocking() and i2c_read_timeout_us() */
static inline int _hw_i2c_read(i2c_inst_t *instance, uint8_t addr,
                               uint8_t *data, size_t len, bool nostop,
                               uint32_t timeout_ms) {
  if (timeout_ms == 0) {
    return i2c_read_blocking(instance, addr, data, len, nostop);
  }
  return i2c_read_timeout_us(instance, addr, data, len, nostop,
                             timeout_ms * 1000u);
}

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS - THE BUS

// The depth of the transmit and receive FIFOs
#define HW_I2C_FIFO_DEPTH 16u

// Claims the bus for a device, or returns false if a transfer is using it, or
// the device is closing. Safe in an interrupt, and across cores.
static bool _hw_i2c_claim(hw_i2c_ctx_t *ctx) {
  _sys_sync_pool_lock();
  bool claimed = !ctx->bus->busy && !ctx->closing;
  if (claimed) {
    ctx->bus->busy = true;
    ctx->active = true;
  }
  _sys_sync_pool_unlock();
  return claimed;
}

static void _hw_i2c_release(hw_i2c_ctx_t *ctx) {
  _sys_sync_pool_lock();
  ctx->bus->busy = false;
  ctx->active = false;
  _sys_sync_pool_unlock();
}

// Waits until the bus is claimed, for blocking transfers, which take turns
// with each other on the bus's lock, and wait here for one in the background.
// False if the device is closing.
static bool _hw_i2c_claim_blocking(hw_i2c_ctx_t *ctx) {
  mutex_enter_blocking(&ctx->bus->lock);
  while (!_hw_i2c_claim(ctx)) {
    if (ctx->closing) {
      mutex_exit(&ctx->bus->lock);
      return false;
    }
    tight_loop_contents();
  }
  return true;
}

static void _hw_i2c_release_blocking(hw_i2c_ctx_t *ctx) {
  _hw_i2c_release(ctx);
  mutex_exit(&ctx->bus->lock);
}

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS - IN THE BACKGROUND

// Writes commands to the transmit FIFO while there's room: a byte to write, or
// a read, with a restart before the first read after a write, and a stop after
// the last. Reads waiting are kept to what the receive FIFO can hold. The
// transmit interrupt is on only while there's more to write and room for it.
static void _hw_i2c_feed(hw_i2c_bus_t *bus) {
  i2c_hw_t *hw = i2c_get_hw(bus->instance);
  size_t total = bus->tx + bus->rx;
  bool blocked = false;
  while (bus->sent < total && hw->txflr < HW_I2C_FIFO_DEPTH) {
    uint32_t cmd;
    if (bus->sent < bus->tx) {
      cmd = bus->data[bus->sent];
    } else {
      if (bus->sent - bus->tx - bus->received >= HW_I2C_FIFO_DEPTH) {
        blocked = true;
        break;
      }
      cmd = I2C_IC_DATA_CMD_CMD_BITS;
      if (bus->sent == bus->tx && bus->tx > 0) {
        cmd |= I2C_IC_DATA_CMD_RESTART_BITS;
      }
    }
    if (bus->sent == total - 1) {
      cmd |= I2C_IC_DATA_CMD_STOP_BITS;
    }
    hw->data_cmd = cmd;
    bus->sent++;
  }
  if (bus->sent < total && !blocked) {
    hw_set_bits(&hw->intr_mask, I2C_IC_INTR_MASK_M_TX_EMPTY_BITS);
  } else {
    hw_clear_bits(&hw->intr_mask, I2C_IC_INTR_MASK_M_TX_EMPTY_BITS);
  }
}

// Feeds and drains the FIFOs, and finishes the transfer at its stop, which
// follows an abort too, when nothing answered, or the bus was lost
static void _hw_i2c_irq(hw_i2c_bus_t *bus) {
  i2c_hw_t *hw = i2c_get_hw(bus->instance);

  // Without a transfer, nothing should interrupt: the mask resets with most
  // interrupts on, which would otherwise fire forever
  hw_deviceio_t *device = bus->device;
  if (device == NULL) {
    hw->intr_mask = 0;
    return;
  }
  uint32_t stat = hw->intr_stat;
  if (stat & I2C_IC_INTR_STAT_R_TX_ABRT_BITS) {
    (void)hw->clr_tx_abrt;
    bus->failed = true;
  }
  while (hw->rxflr > 0) {
    uint8_t byte = (uint8_t)hw->data_cmd;
    if (bus->received < bus->rx) {
      bus->data[bus->tx + bus->received++] = byte;
    }
  }
  if (bus->failed) {
    hw_clear_bits(&hw->intr_mask, I2C_IC_INTR_MASK_M_TX_EMPTY_BITS);
  } else {
    _hw_i2c_feed(bus);
  }
  if ((stat & I2C_IC_INTR_STAT_R_STOP_DET_BITS) == 0) {
    return;
  }
  (void)hw->clr_stop_det;

  hw->intr_mask = 0;
  hw_i2c_ctx_t *ctx = _hw_deviceio_context(device);
  size_t transferred =
      !bus->failed && bus->received == bus->rx ? bus->tx + bus->rx : 0;
  hw_deviceio_callback_t callback = bus->callback;
  void *userdata = bus->userdata;

  // Its callback's running before it's released, so deinitializing, which
  // waits for either, can't miss both
  ctx->calling = true;
  bus->device = NULL;
  _hw_i2c_release(ctx);

  // The bus can be used again from here, unless the device is closing
  callback(device, transferred, userdata);
  ctx->calling = false;
}

static void _hw_i2c0_irq(void) { _hw_i2c_irq(&_hw_i2c_bus[0]); }
#if NUM_I2CS > 1
static void _hw_i2c1_irq(void) { _hw_i2c_irq(&_hw_i2c_bus[1]); }
#endif

// The interrupt's handler for a block
static irq_handler_t _hw_i2c_irq_handler(uint index) {
#if NUM_I2CS > 1
  return index == 0 ? _hw_i2c0_irq : _hw_i2c1_irq;
#else
  (void)index;
  return _hw_i2c0_irq;
#endif
}

// Stops transfers starting on the device, and waits for its transfer, blocking
// or in the background, and its callback, to finish, before it's
// deinitialized. Its claim is read before its callback, which is set before
// the claim's released.
static void _hw_i2c_quiesce(hw_i2c_ctx_t *ctx) {
  _sys_sync_pool_lock();
  ctx->closing = true;
  _sys_sync_pool_unlock();
  while (ctx->active || ctx->calling) {
    tight_loop_contents();
  }
}

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS - OPS

static size_t _hw_i2c_ops_xfr(hw_deviceio_t *device, void *data, size_t tx,
                              size_t rx, uint32_t timeout_ms) {
  hw_i2c_ctx_t *ctx = _hw_deviceio_context(device);
  if ((tx > 0 || rx > 0) && data == NULL) {
    return 0;
  }

  uint8_t *bytes = data;
  size_t transferred = 0;

  if (!_hw_i2c_claim_blocking(ctx)) {
    return 0;
  }

  if (tx > 0) {
    int ret = _hw_i2c_write(ctx->bus->instance, ctx->addr, bytes, tx, rx > 0,
                            timeout_ms);
    if (ret != (int)tx) {
      _hw_i2c_release_blocking(ctx);
      return 0;
    }
    transferred += tx;
  }

  if (rx > 0) {
    int ret = _hw_i2c_read(ctx->bus->instance, ctx->addr, bytes + tx, rx, false,
                           timeout_ms);
    if (ret != (int)rx) {
      _hw_i2c_release_blocking(ctx);
      return 0;
    }
    transferred += rx;
  }

  _hw_i2c_release_blocking(ctx);
  return transferred;
}

static size_t _hw_i2c_ops_read_reg(hw_deviceio_t *device, uint8_t reg,
                                   void *data, size_t len,
                                   uint32_t timeout_ms) {
  hw_i2c_ctx_t *ctx = _hw_deviceio_context(device);
  if (data == NULL || len == 0) {
    return 0;
  }

  size_t result = 0;
  if (!_hw_i2c_claim_blocking(ctx)) {
    return 0;
  }

  if (_hw_i2c_write(ctx->bus->instance, ctx->addr, &reg, sizeof(reg), true,
                    timeout_ms) == (int)sizeof(reg) &&
      _hw_i2c_read(ctx->bus->instance, ctx->addr, data, len, false,
                   timeout_ms) == (int)len) {
    result = len;
  }

  _hw_i2c_release_blocking(ctx);
  return result;
}

// A buffer for a register write of `len` bytes: the stack's, if it fits, or
// else the device's own, grown to fit, or NULL. Called holding the device.
static uint8_t *_hw_i2c_buffer(hw_i2c_ctx_t *ctx, uint8_t *stack, size_t stack_size,
                               size_t len) {
  if (len <= stack_size) {
    return stack;
  }
  if (len > ctx->size) {
    uint8_t *buffer = sys_realloc(ctx->buffer, len);
    if (buffer == NULL) {
      return NULL;
    }
    ctx->buffer = buffer;
    ctx->size = len;
  }
  return ctx->buffer;
}

static size_t _hw_i2c_ops_write_reg(hw_deviceio_t *device, uint8_t reg,
                                    const void *data, size_t len,
                                    uint32_t timeout_ms) {
  hw_i2c_ctx_t *ctx = _hw_deviceio_context(device);
  if (len > 0 && data == NULL) {
    return 0;
  }

  // Prefix the register address onto the write in one shot, in a stack buffer
  // for the common small write, or the device's own for a larger one
  size_t total_len = len + 1;
  uint8_t stack_buffer[32];
  if (!_hw_i2c_claim_blocking(ctx)) {
    return 0;
  }
  uint8_t *buffer = _hw_i2c_buffer(ctx, stack_buffer, sizeof(stack_buffer), total_len);
  int ret = -1;
  if (buffer != NULL) {
    buffer[0] = reg;
    if (len > 0) {
      memcpy(buffer + 1, data, len);
    }
    ret = _hw_i2c_write(ctx->bus->instance, ctx->addr, buffer, total_len, false, timeout_ms);
  }
  _hw_i2c_release_blocking(ctx);
  return ret == (int)total_len ? len : 0;
}

static void _hw_i2c_ops_deinit(hw_deviceio_t *device) {
  hw_i2c_ctx_t *ctx = _hw_deviceio_context(device);
  hw_i2c_bus_t *bus = ctx->bus;

  // Its transfer, and its callback, finish first, and none can start
  _hw_i2c_quiesce(ctx);
  sys_free(ctx->buffer);
  ctx->buffer = NULL;
  ctx->size = 0;

  _sys_sync_pool_lock();

  if (--bus->refcount > 0) {
    _sys_sync_pool_unlock();
    return;
  }

  // Its interrupt off, which i2c_deinit() leaves, where it can be: on the core
  // it's enabled on
  uint index = i2c_get_index(bus->instance);
  i2c_get_hw(bus->instance)->intr_mask = 0;
  if (_hw_i2c_irq_installed[index] && _hw_i2c_irq_core[index] == get_core_num()) {
    irq_set_enabled(I2C0_IRQ + index, false);
    irq_remove_handler(I2C0_IRQ + index, _hw_i2c_irq_handler(index));
    _hw_i2c_irq_installed[index] = false;
  }
  i2c_deinit(bus->instance);
  bool owns_pins = bus->owns_pins;
  hw_gpio_t *sda_pin = bus->sda_pin;
  hw_gpio_t *scl_pin = bus->scl_pin;
  memset(bus, 0, sizeof(*bus));
  _sys_sync_pool_unlock();

  if (owns_pins) {
    hw_gpio_deinit(sda_pin);
    hw_gpio_deinit(scl_pin);
  }
}

// In the background, by interrupt, if the bus isn't in use. Safe from a
// callback, so a transfer can start the next. There's no timeout: a target
// holding the bus keeps it busy.
static bool _hw_i2c_ops_xfr_async(hw_deviceio_t *device, void *data, size_t tx,
                                  size_t rx, hw_deviceio_callback_t callback,
                                  void *userdata) {
  hw_i2c_ctx_t *ctx = _hw_deviceio_context(device);
  hw_i2c_bus_t *bus = ctx->bus;
  if (!_hw_i2c_claim(ctx)) {
    return false;
  }
  uint index = i2c_get_index(bus->instance);
  // The block's own interrupt, which nothing else uses, so it's exclusive, as
  // the SDK has few slots for shared handlers, and panics without one. If
  // something else has it, as the SDK's I2C target mode does, it's refused.
  // It's installed once, and stays while the bus does, or after, if it was
  // deinitialized on the other core.
  _sys_sync_pool_lock();
  bool installed = _hw_i2c_irq_installed[index];
  _sys_sync_pool_unlock();
  if (!installed) {
    uint irq = I2C0_IRQ + index;
    if (irq_get_exclusive_handler(irq) != NULL || irq_has_shared_handler(irq)) {
      _hw_i2c_release(ctx);
      return false;
    }
    i2c_get_hw(bus->instance)->intr_mask = 0;
    irq_set_exclusive_handler(irq, _hw_i2c_irq_handler(index));
    irq_set_enabled(irq, true);
    _sys_sync_pool_lock();
    _hw_i2c_irq_core[index] = get_core_num();
    _hw_i2c_irq_installed[index] = true;
    _sys_sync_pool_unlock();
  }

  bus->data = data;
  bus->tx = tx;
  bus->rx = rx;
  bus->sent = 0;
  bus->received = 0;
  bus->failed = false;
  bus->callback = callback;
  bus->userdata = userdata;
  bus->device = device;

  // The target, as the SDK's blocking calls set it, then the interrupts:
  // feeding the transmit FIFO, draining the receive FIFO from one byte, an
  // abort, and the stop which ends it
  i2c_hw_t *hw = i2c_get_hw(bus->instance);
  hw->enable = 0;
  hw->tar = ctx->addr;
  hw->enable = 1;
  (void)hw->clr_intr;
  hw->rx_tl = 0;

  hw->intr_mask = I2C_IC_INTR_MASK_M_TX_EMPTY_BITS | I2C_IC_INTR_MASK_M_RX_FULL_BITS |
                  I2C_IC_INTR_MASK_M_TX_ABRT_BITS | I2C_IC_INTR_MASK_M_STOP_DET_BITS;
  return true;
}

static const hw_deviceio_ops_t _hw_i2c_ops = {
    .xfr = _hw_i2c_ops_xfr,
    .read_reg = _hw_i2c_ops_read_reg,
    .write_reg = _hw_i2c_ops_write_reg,
    .deinit = _hw_i2c_ops_deinit,
    .xfr_async = _hw_i2c_ops_xfr_async,
};

/** @brief True if `device` was constructed by one of hw_i2c_init*() -
 * needed by I2C-specific functions that take an hw_deviceio_t* directly
 * (hw_i2c_detect()) rather than going through hw_deviceio_*()'s own
 * dispatch, since those don't otherwise check which backend actually
 * owns the handle before reinterpreting its embedded context. */
static inline bool _hw_i2c_valid(const hw_deviceio_t *device) {
  return device != NULL && _hw_deviceio_ops(device) == &_hw_i2c_ops;
}

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

uint8_t hw_i2c_count(void) {
  return NUM_I2CS > UINT8_MAX ? UINT8_MAX : (uint8_t)NUM_I2CS;
}

hw_deviceio_t *hw_i2c_init_default(uint8_t addr) {
#if defined(PICO_DEFAULT_I2C) && defined(PICO_DEFAULT_I2C_SDA_PIN) &&          \
    defined(PICO_DEFAULT_I2C_SCL_PIN)
  sys_debugf("hw", "i2c_init_default: index=%u sda=%u scl=%u addr=%u",
             PICO_DEFAULT_I2C, PICO_DEFAULT_I2C_SDA_PIN,
             PICO_DEFAULT_I2C_SCL_PIN, addr);

  // Already running (another device on this bus already opened it) - join
  // it directly, without touching pins again.
  if (_hw_i2c_bus[PICO_DEFAULT_I2C].refcount > 0) {
    return hw_i2c_init(PICO_DEFAULT_I2C, addr, NULL, NULL);
  }

  hw_gpio_t *sda_pin = hw_gpio_init(0, PICO_DEFAULT_I2C_SDA_PIN, hw_gpio_i2c);
  if (sda_pin == NULL) {
    return NULL;
  }
  hw_gpio_t *scl_pin = hw_gpio_init(0, PICO_DEFAULT_I2C_SCL_PIN, hw_gpio_i2c);
  if (scl_pin == NULL) {
    hw_gpio_deinit(sda_pin);
    return NULL;
  }

  hw_deviceio_t *device = hw_i2c_init(PICO_DEFAULT_I2C, addr, sda_pin, scl_pin);
  if (device == NULL) {
    hw_gpio_deinit(sda_pin);
    hw_gpio_deinit(scl_pin);
    return NULL;
  }

  // The refcount==0 check above and this call aren't atomic together, so
  // the other core could have won a race to bring the same bus up first,
  // in between - if so, hw_i2c_init() just joined its bus, leaving these
  // pins redundant rather than the ones actually in use.
  hw_i2c_bus_t *bus = &_hw_i2c_bus[PICO_DEFAULT_I2C];
  if (bus->sda_pin == sda_pin) {
    bus->owns_pins = true;
  } else {
    hw_gpio_deinit(sda_pin);
    hw_gpio_deinit(scl_pin);
  }
  return device;
#else
  sys_debugf("hw", "i2c_init_default: unsupported on this target (addr=%u)",
             addr);
  (void)addr;
  return NULL;
#endif
}

hw_deviceio_t *hw_i2c_init(uint8_t index, uint8_t addr, hw_gpio_t *sda_pin,
                           hw_gpio_t *scl_pin) {
  sys_debugf("hw", "i2c_init: index=%u addr=%u", index, addr);
  if (index >= hw_i2c_count() || !_hw_i2c_valid_addr(addr)) {
    return NULL;
  }

  hw_i2c_bus_t *bus = &_hw_i2c_bus[index];

  _sys_sync_pool_lock();

  bool bus_started_here = false;
  if (bus->refcount == 0) {
    if (!_hw_i2c_pin_matches(sda_pin, index, 0) ||
        !_hw_i2c_pin_matches(scl_pin, index, 1)) {
      _sys_sync_pool_unlock();
      return NULL;
    }

    i2c_inst_t *instance = i2c_get_instance(index);
    hw_gpio_set_mode(sda_pin, hw_gpio_i2c);
    hw_gpio_set_mode(scl_pin, hw_gpio_i2c);

    if (i2c_init(instance, HW_I2C_BAUD_RATE) == 0) {
      _sys_sync_pool_unlock();
      return NULL;
    }

    bus->instance = instance;
    bus->sda_pin = sda_pin;
    bus->scl_pin = scl_pin;
    mutex_init(&bus->lock);
    bus->owns_pins = false;
    bus_started_here = true;
  }

  // Count this device as joined now, while still under the lock, so a
  // concurrent deinit elsewhere on this bus can't see refcount drop to 0
  // and tear it down out from under us during the gap below.
  bus->refcount++;
  _sys_sync_pool_unlock();

  // _hw_deviceio_alloc_handle() takes the same lock internally for its
  // own pool - must not be called while still holding it above, or the
  // (non-reentrant) critical section would deadlock against itself.
  hw_deviceio_t *device = _hw_deviceio_alloc_handle(&_hw_i2c_ops, hw_deviceio_i2c);
  if (device != NULL) {
    hw_i2c_ctx_t *ctx = _hw_deviceio_context(device);
    ctx->bus = bus;
    ctx->addr = addr;
    return device;
  }

  // Roll back the membership claimed above.
  _sys_sync_pool_lock();
  if (--bus->refcount == 0 && bus_started_here) {
    i2c_deinit(bus->instance);
    memset(bus, 0, sizeof(*bus));
  }
  _sys_sync_pool_unlock();
  return NULL;
}

hw_deviceio_t *hw_i2c_init_device(const char *device, uint8_t addr) {
  (void)device;
  (void)addr;
  return NULL;
}

///////////////////////////////////////////////////////////////////////////////
// METHODS

bool hw_i2c_detect(hw_deviceio_t *device, uint8_t addr) {
  if (!_hw_i2c_valid(device) || !_hw_i2c_valid_addr(addr)) {
    return false;
  }
  hw_i2c_ctx_t *ctx = _hw_deviceio_context(device);
  hw_i2c_bus_t *bus = ctx->bus;

  if (!_hw_i2c_claim_blocking(ctx)) {
    return false;
  }

  // Some devices only ACK a read, others only a write, during scan-style
  // probing with no register address involved - try both.
  uint8_t probe = 0;
  bool detected = _hw_i2c_read(bus->instance, addr, &probe, 1, false, 100) == 1;
  if (!detected) {
    probe = 0;
    detected = _hw_i2c_write(bus->instance, addr, &probe, 1, false, 100) == 1;
  }
  _hw_i2c_release_blocking(ctx);
  return detected;
}
