#include "../../sys/pico/sync.h"
#include "../deviceio/private.h"
#include <assert.h>
#include <hardware/dma.h>
#include <hardware/irq.h>
#include <hardware/spi.h>
#include <pico/mutex.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <stdbool.h>
#include <stdint.h>

///////////////////////////////////////////////////////////////////////////////
// TYPES

// Per-device context
typedef struct hw_spi_ctx_t {
  spi_inst_t *instance;
  hw_gpio_t *sck_pin;
  hw_gpio_t *tx_pin;
  hw_gpio_t *rx_pin;
  hw_gpio_t *cs_pin; // NULL if this device leaves CS unmanaged
  mutex_t lock; // takes turns at starting blocking transfers
  bool cs_active_low;
  // Locked (hw_deviceio_lock()): CS stays asserted from the lock to the
  // unlock, rather than for each transfer. Changed with the bus claimed.
  volatile bool held;
  bool owns_pins;

  // The bus, while a transfer is using it, which is claimed and released under
  // the shared critical section, as a DMA transfer releases it from its
  // interrupt
  volatile bool busy;

  // Set once it's being deinitialized or replaced, when no transfer can start,
  // and while a DMA transfer's callback runs, which deinitializing waits for
  volatile bool closing;
  volatile bool calling;

  // The DMA transfer running, from _hw_spi_dma_begin() until its interrupt
  // finishes it
  int8_t tx_chan;
  int8_t rx_chan;
  bool reading; // in its read phase
  uint8_t sink; // what's received while writing, which is thrown away
  uint8_t fill; // what's sent while reading, from the config
  uint8_t *data;
  size_t tx;
  size_t rx;
  hw_deviceio_callback_t callback;
  void *userdata;
} hw_spi_ctx_t;

static_assert(sizeof(hw_spi_ctx_t) <= HW_DEVICEIO_CONTEXT_SIZE,
              "hw_spi_ctx_t too large for hw_deviceio_t's embedded context");

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

// Which handle (if any) currently owns each SPI adapter index
static hw_deviceio_t *_hw_spi_owner[NUM_SPIS] = {0};

// The device whose DMA transfer each channel's interrupt is, by its receiving
// channel, which finishes last
static hw_deviceio_t *volatile _hw_spi_dma_owner[NUM_DMA_CHANNELS] = {0};

// Whether the DMA_IRQ_1 handler is added, which it is once, when DMA is first
// used; DMA_IRQ_0 is the ADC's
static volatile bool _hw_spi_dma_irq_added = false;

// Transfers of fewer bytes than this are written and read by the CPU, as
// setting DMA up costs more than it saves
#ifndef HW_SPI_DMA_MIN_BYTES
#define HW_SPI_DMA_MIN_BYTES 32
#endif

///////////////////////////////////////////////////////////////////////////////
// FORWARD DECLARATIONS

static inline bool _hw_spi_map_mode(hw_spi_mode_t mode, spi_cpol_t *cpol,
                                    spi_cpha_t *cpha) {
  switch (mode) {
  case hw_spi_mode_0:
    *cpol = SPI_CPOL_0;
    *cpha = SPI_CPHA_0;
    return true;
  case hw_spi_mode_1:
    *cpol = SPI_CPOL_0;
    *cpha = SPI_CPHA_1;
    return true;
  case hw_spi_mode_2:
    *cpol = SPI_CPOL_1;
    *cpha = SPI_CPHA_0;
    return true;
  case hw_spi_mode_3:
    *cpol = SPI_CPOL_1;
    *cpha = SPI_CPHA_1;
    return true;
  }
  return false;
}

static inline void _hw_spi_set_cs(const hw_spi_ctx_t *ctx, bool active) {
  if (ctx->cs_pin != NULL) {
    hw_gpio_set(ctx->cs_pin, ctx->cs_active_low ? !active : active);
  }
}

// After a transfer: CS deasserted, unless the device's locked, when it's held
static inline void _hw_spi_end_cs(const hw_spi_ctx_t *ctx) {
  if (!ctx->held) {
    _hw_spi_set_cs(ctx, false);
  }
}

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS - THE BUS

// Claims the bus, or returns false if a transfer is using it. Safe in an
// interrupt, and across cores.
static bool _hw_spi_claim(hw_spi_ctx_t *ctx) {
  _sys_sync_pool_lock();
  bool claimed = !ctx->busy && !ctx->closing;
  if (claimed) {
    ctx->busy = true;
  }
  _sys_sync_pool_unlock();
  return claimed;
}

// Lets go of the bus; and chip select, if the device was let go of while a
// transfer was using it, in the same critical section as hold, which leaves
// it to this then
static void _hw_spi_release(hw_spi_ctx_t *ctx) {
  _sys_sync_pool_lock();
  ctx->busy = false;
  if (!ctx->held) {
    _hw_spi_set_cs(ctx, false);
  }
  _sys_sync_pool_unlock();
}

// Waits until the bus is claimed, for blocking transfers, which take turns
// with each other on ctx->lock, and wait here for a DMA transfer to finish.
// False if the device is closing, when nothing can be claimed.
static bool _hw_spi_claim_blocking(hw_spi_ctx_t *ctx) {
  mutex_enter_blocking(&ctx->lock);
  while (!_hw_spi_claim(ctx)) {
    if (ctx->closing) {
      mutex_exit(&ctx->lock);
      return false;
    }
    tight_loop_contents();
  }
  return true;
}

static void _hw_spi_release_blocking(hw_spi_ctx_t *ctx) {
  _hw_spi_release(ctx);
  mutex_exit(&ctx->lock);
}

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS - DMA

// Starts a phase of a DMA transfer on its two channels: writing the bytes to
// send, while the receiving channel throws away what comes back, or reading,
// while the sending channel sends the fill byte. The receiving channel finishes last,
// and its interrupt ends the phase. Every byte sent is a byte received, so
// it's needed when writing too, or the receive FIFO fills and the bus stalls.
static void _hw_spi_dma_phase(hw_spi_ctx_t *ctx) {
  spi_hw_t *hw = spi_get_hw(ctx->instance);
  size_t n = ctx->reading ? ctx->rx : ctx->tx;

  // What's left in the receive FIFO would be read first
  while (spi_is_readable(ctx->instance)) {
    (void)hw->dr;
  }
  hw->icr = SPI_SSPICR_RORIC_BITS;

  dma_channel_config tx = dma_channel_get_default_config((uint)ctx->tx_chan);
  channel_config_set_transfer_data_size(&tx, DMA_SIZE_8);
  channel_config_set_dreq(&tx, spi_get_dreq(ctx->instance, true));
  channel_config_set_read_increment(&tx, !ctx->reading);
  channel_config_set_write_increment(&tx, false);
  dma_channel_configure((uint)ctx->tx_chan, &tx, &hw->dr,
                        ctx->reading ? &ctx->fill : ctx->data, n, false);

  dma_channel_config rx = dma_channel_get_default_config((uint)ctx->rx_chan);
  channel_config_set_transfer_data_size(&rx, DMA_SIZE_8);
  channel_config_set_dreq(&rx, spi_get_dreq(ctx->instance, false));
  channel_config_set_read_increment(&rx, false);
  channel_config_set_write_increment(&rx, ctx->reading);
  dma_channel_configure((uint)ctx->rx_chan, &rx,
                        ctx->reading ? ctx->data + ctx->tx : &ctx->sink, &hw->dr, n,
                        false);

  dma_start_channel_mask((1u << ctx->tx_chan) | (1u << ctx->rx_chan));
}

// Ends a phase: starts the read phase after the write phase of a transfer which
// has both, and otherwise finishes it, releasing the bus and the channels
static void _hw_spi_dma_irq_handler(void) {
  for (uint chan = 0; chan < NUM_DMA_CHANNELS; chan++) {
    hw_deviceio_t *device = _hw_spi_dma_owner[chan];
    if (device == NULL || !dma_channel_get_irq1_status(chan)) {
      continue;
    }
    dma_channel_acknowledge_irq1(chan);
    hw_spi_ctx_t *ctx = _hw_deviceio_context(device);
    if (!ctx->reading && ctx->rx > 0) {
      ctx->reading = true;
      _hw_spi_dma_phase(ctx);
      continue;
    }

    _hw_spi_end_cs(ctx);
    dma_channel_set_irq1_enabled(chan, false);
    _hw_spi_dma_owner[chan] = NULL;
    dma_channel_unclaim((uint)ctx->tx_chan);
    dma_channel_unclaim((uint)ctx->rx_chan);
    hw_deviceio_callback_t callback = ctx->callback;
    void *userdata = ctx->userdata;
    size_t transferred = ctx->tx + ctx->rx;
    ctx->calling = true;
    _hw_spi_release(ctx);

    // The device can be used again from here, unless it's closing
    if (callback != NULL) {
      callback(device, transferred, userdata);
    }
    ctx->calling = false;
  }
}

// Starts a DMA transfer on the bus, which the caller has claimed, and which
// its interrupt releases. False if two channels can't be claimed, when the
// caller still has the bus.
static bool _hw_spi_dma_begin(hw_deviceio_t *device, hw_spi_ctx_t *ctx, void *data,
                              size_t tx, size_t rx, hw_deviceio_callback_t callback,
                              void *userdata) {
  int tx_chan = dma_claim_unused_channel(false);
  int rx_chan = tx_chan < 0 ? -1 : dma_claim_unused_channel(false);
  if (rx_chan < 0) {
    if (tx_chan >= 0) {
      dma_channel_unclaim((uint)tx_chan);
    }
    return false;
  }

  _sys_sync_pool_lock();
  bool add = !_hw_spi_dma_irq_added;
  _hw_spi_dma_irq_added = true;
  _sys_sync_pool_unlock();
  if (add) {
    irq_add_shared_handler(DMA_IRQ_1, _hw_spi_dma_irq_handler,
                           PICO_SHARED_IRQ_HANDLER_DEFAULT_ORDER_PRIORITY);
    irq_set_enabled(DMA_IRQ_1, true);
  }

  ctx->tx_chan = (int8_t)tx_chan;
  ctx->rx_chan = (int8_t)rx_chan;
  ctx->data = data;
  ctx->tx = tx;
  ctx->rx = rx;
  ctx->reading = tx == 0;
  ctx->callback = callback;
  ctx->userdata = userdata;
  _hw_spi_dma_owner[rx_chan] = device;
  dma_channel_acknowledge_irq1((uint)rx_chan);
  dma_channel_set_irq1_enabled((uint)rx_chan, true);

  _hw_spi_set_cs(ctx, true);
  _hw_spi_dma_phase(ctx);
  return true;
}

// Stops transfers starting on the device, and waits for one which is running,
// and its callback, to finish, before it's deinitialized or its SPI block is
// reset for another
static void _hw_spi_quiesce(hw_spi_ctx_t *ctx) {
  _sys_sync_pool_lock();
  ctx->closing = true;
  _sys_sync_pool_unlock();
  while (ctx->busy || ctx->calling) {
    tight_loop_contents();
  }
}

// A blocking transfer by DMA, whose phases this waits for itself, without the
// interrupt, so it works when interrupts are masked. False if two channels
// can't be claimed, when the caller still has the bus.
static bool _hw_spi_dma_run(hw_spi_ctx_t *ctx, void *data, size_t tx, size_t rx) {
  int tx_chan = dma_claim_unused_channel(false);
  int rx_chan = tx_chan < 0 ? -1 : dma_claim_unused_channel(false);
  if (rx_chan < 0) {
    if (tx_chan >= 0) {
      dma_channel_unclaim((uint)tx_chan);
    }
    return false;
  }
  ctx->tx_chan = (int8_t)tx_chan;
  ctx->rx_chan = (int8_t)rx_chan;
  ctx->data = data;
  ctx->tx = tx;
  ctx->rx = rx;

  _hw_spi_set_cs(ctx, true);
  for (int phase = 0; phase < 2; phase++) {
    ctx->reading = phase == 1;
    if ((ctx->reading ? rx : tx) == 0) {
      continue;
    }
    _hw_spi_dma_phase(ctx);
    dma_channel_wait_for_finish_blocking((uint)rx_chan);
  }
  _hw_spi_end_cs(ctx);
  dma_channel_unclaim((uint)tx_chan);
  dma_channel_unclaim((uint)rx_chan);
  return true;
}

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS - OPS

static size_t _hw_spi_ops_xfr(hw_deviceio_t *device, void *data, size_t tx,
                              size_t rx, uint32_t timeout_ms) {
  (void)timeout_ms; // the SDK's spi_*_blocking() calls have no timeout path
  hw_spi_ctx_t *ctx = _hw_deviceio_context(device);
  if ((tx == 0 && rx == 0) || ((tx > 0 || rx > 0) && data == NULL)) {
    return 0;
  }

  uint8_t *bytes = data;
  size_t transferred = 0;
  if (!_hw_spi_claim_blocking(ctx)) {
    return 0;
  }

  // By DMA, which this waits for, if it's big enough and there are channels
  if (tx + rx >= HW_SPI_DMA_MIN_BYTES && _hw_spi_dma_run(ctx, data, tx, rx)) {
    _hw_spi_release_blocking(ctx);
    return tx + rx;
  }

  _hw_spi_set_cs(ctx, true);

  if (tx > 0 && rx > 0) {
    if (spi_write_blocking(ctx->instance, bytes, tx) == (int)tx &&
        spi_read_blocking(ctx->instance, ctx->fill, bytes + tx, rx) == (int)rx) {
      transferred = tx + rx;
    }
  } else if (tx > 0) {
    if (spi_write_blocking(ctx->instance, bytes, tx) == (int)tx) {
      transferred = tx;
    }
  } else {
    if (spi_read_blocking(ctx->instance, ctx->fill, bytes, rx) == (int)rx) {
      transferred = rx;
    }
  }

  _hw_spi_end_cs(ctx);
  _hw_spi_release_blocking(ctx);
  return transferred;
}

static size_t _hw_spi_ops_read_reg(hw_deviceio_t *device, uint8_t reg,
                                   void *data, size_t len,
                                   uint32_t timeout_ms) {
  (void)timeout_ms;
  hw_spi_ctx_t *ctx = _hw_deviceio_context(device);
  if (data == NULL || len == 0) {
    return 0;
  }

  size_t result = 0;
  if (!_hw_spi_claim_blocking(ctx)) {
    return 0;
  }
  _hw_spi_set_cs(ctx, true);

  if (spi_write_blocking(ctx->instance, &reg, 1) == 1 &&
      spi_read_blocking(ctx->instance, ctx->fill, data, len) == (int)len) {
    result = len;
  }

  _hw_spi_end_cs(ctx);
  _hw_spi_release_blocking(ctx);
  return result;
}

static size_t _hw_spi_ops_write_reg(hw_deviceio_t *device, uint8_t reg,
                                    const void *data, size_t len,
                                    uint32_t timeout_ms) {
  (void)timeout_ms;
  hw_spi_ctx_t *ctx = _hw_deviceio_context(device);
  if (len > 0 && data == NULL) {
    return 0;
  }

  size_t result = 0;
  if (!_hw_spi_claim_blocking(ctx)) {
    return 0;
  }
  _hw_spi_set_cs(ctx, true);

  if (spi_write_blocking(ctx->instance, &reg, 1) == 1 &&
      (len == 0 || spi_write_blocking(ctx->instance, data, len) == (int)len)) {
    result = len;
  }

  _hw_spi_end_cs(ctx);
  _hw_spi_release_blocking(ctx);
  return result;
}

/** @brief True if some other currently-open SPI device also references
 * `pin`. */
static bool _hw_spi_pin_in_use(const hw_gpio_t *pin) {
  if (pin == NULL) {
    return false;
  }
  for (size_t i = 0; i < NUM_SPIS; i++) {
    if (_hw_spi_owner[i] == NULL) {
      continue;
    }
    hw_spi_ctx_t *ctx = _hw_deviceio_context(_hw_spi_owner[i]);
    if (ctx->sck_pin == pin || ctx->tx_pin == pin || ctx->rx_pin == pin ||
        ctx->cs_pin == pin) {
      return true;
    }
  }
  return false;
}

/** @brief True if some other currently-open SPI device also uses
 * `instance`.  */
static bool _hw_spi_instance_in_use(const spi_inst_t *instance) {
  for (size_t i = 0; i < NUM_SPIS; i++) {
    if (_hw_spi_owner[i] == NULL) {
      continue;
    }
    hw_spi_ctx_t *ctx = _hw_deviceio_context(_hw_spi_owner[i]);
    if (ctx->instance == instance) {
      return true;
    }
  }
  return false;
}

static void _hw_spi_ops_deinit(hw_deviceio_t *device) {
  hw_spi_ctx_t *ctx = _hw_deviceio_context(device);

  // A transfer which is running, and its callback, finish first, and none can
  // start
  _hw_spi_quiesce(ctx);

  _sys_sync_pool_lock();

  for (size_t i = 0; i < NUM_SPIS; i++) {
    if (_hw_spi_owner[i] == device) {
      _hw_spi_owner[i] = NULL;
      break;
    }
  }

  bool instance_in_use = _hw_spi_instance_in_use(ctx->instance);
  bool cs_in_use = ctx->cs_pin != NULL && _hw_spi_pin_in_use(ctx->cs_pin);
  bool sck_in_use = _hw_spi_pin_in_use(ctx->sck_pin);
  bool tx_in_use = _hw_spi_pin_in_use(ctx->tx_pin);
  bool rx_in_use = _hw_spi_pin_in_use(ctx->rx_pin);

  _sys_sync_pool_unlock();

  // The actual hardware teardown happens outside the lock, same as
  // src/picofuse/hw/pico/i2c.c's _hw_i2c_ops_deinit().
  if (!instance_in_use) {
    spi_deinit(ctx->instance);
  }
  if (ctx->owns_pins) {
    if (ctx->cs_pin != NULL && !cs_in_use) {
      hw_gpio_deinit(ctx->cs_pin);
    }
    if (!sck_in_use) {
      hw_gpio_deinit(ctx->sck_pin);
    }
    if (!tx_in_use) {
      hw_gpio_deinit(ctx->tx_pin);
    }
    if (!rx_in_use) {
      hw_gpio_deinit(ctx->rx_pin);
    }
  }
}

// By DMA, if two channels can be claimed, and the bus isn't in use. Safe from a
// callback, so a transfer can start the next.
static bool _hw_spi_ops_xfr_async(hw_deviceio_t *device, void *data, size_t tx,
                                  size_t rx, hw_deviceio_callback_t callback,
                                  void *userdata) {
  hw_spi_ctx_t *ctx = _hw_deviceio_context(device);
  if (!_hw_spi_claim(ctx)) {
    return false;
  }
  if (!_hw_spi_dma_begin(device, ctx, data, tx, rx, callback, userdata)) {
    _hw_spi_release(ctx);
    return false;
  }
  return true;
}

// The bus's speed, once no transfer's using it
static bool _hw_spi_ops_set_config(hw_deviceio_t *device, uint32_t baud_rate,
                                   const hw_spi_config_t *config) {
  hw_spi_ctx_t *ctx = _hw_deviceio_context(device);
  spi_cpol_t cpol = SPI_CPOL_0;
  spi_cpha_t cpha = SPI_CPHA_0;
  if (config != NULL &&
      (config->bits_per_word == 0 || !_hw_spi_map_mode(config->mode, &cpol, &cpha))) {
    return false;
  }
  if (!_hw_spi_claim_blocking(ctx)) {
    return false;
  }
  spi_set_baudrate(ctx->instance, baud_rate);
  if (config != NULL) {
    spi_set_format(ctx->instance, config->bits_per_word, cpol, cpha, SPI_MSB_FIRST);
    ctx->cs_active_low = config->cs_active_low;
    ctx->fill = config->fill;
    _hw_spi_set_cs(ctx, ctx->held); // at once, in its new polarity
  }
  _hw_spi_release_blocking(ctx);
  return true;
}

// CS asserted from the lock until the device's let go of, at the unlock or
// the end of its chain. In the sync pool's critical section, which deviceio
// holds, as claiming and releasing the bus do: so a transfer that's running
// deasserts it, as it ends, rather than this, which doesn't wait for it.
static void _hw_spi_ops_hold(hw_deviceio_t *device, bool held) {
  hw_spi_ctx_t *ctx = _hw_deviceio_context(device);
  if (ctx->cs_pin == NULL) {
    return;
  }
  ctx->held = held;
  if (!ctx->busy) {
    _hw_spi_set_cs(ctx, held);
  }
}

static const hw_deviceio_ops_t _hw_spi_ops = {
    .xfr = _hw_spi_ops_xfr,
    .read_reg = _hw_spi_ops_read_reg,
    .write_reg = _hw_spi_ops_write_reg,
    .deinit = _hw_spi_ops_deinit,
    .xfr_async = _hw_spi_ops_xfr_async,
    .set_config = _hw_spi_ops_set_config,
    .hold = _hw_spi_ops_hold,
};

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

uint8_t hw_spi_count(void) {
  return NUM_SPIS > UINT8_MAX ? UINT8_MAX : (uint8_t)NUM_SPIS;
}

hw_deviceio_t *hw_spi_init_default(uint32_t baud_rate,
                                   const hw_spi_config_t *config) {
#if defined(PICO_DEFAULT_SPI) && defined(PICO_DEFAULT_SPI_SCK_PIN) &&          \
    defined(PICO_DEFAULT_SPI_TX_PIN) && defined(PICO_DEFAULT_SPI_RX_PIN)
  sys_debugf("hw", "spi_init_default: index=%u sck=%u tx=%u rx=%u baud=%u",
             PICO_DEFAULT_SPI, PICO_DEFAULT_SPI_SCK_PIN,
             PICO_DEFAULT_SPI_TX_PIN, PICO_DEFAULT_SPI_RX_PIN, baud_rate);

  // A prior device at this index must be torn down first, releasing its
  // GPIO claims
  _sys_sync_pool_lock();
  hw_deviceio_t *stale_device = _hw_spi_owner[PICO_DEFAULT_SPI];
  _sys_sync_pool_unlock();
  if (stale_device != NULL) {
    hw_deviceio_deinit(stale_device);
  }

  hw_gpio_t *sck_pin = hw_gpio_init(0, PICO_DEFAULT_SPI_SCK_PIN, hw_gpio_spi);
  if (sck_pin == NULL) {
    return NULL;
  }
  hw_gpio_t *tx_pin = hw_gpio_init(0, PICO_DEFAULT_SPI_TX_PIN, hw_gpio_spi);
  if (tx_pin == NULL) {
    hw_gpio_deinit(sck_pin);
    return NULL;
  }
  hw_gpio_t *rx_pin = hw_gpio_init(0, PICO_DEFAULT_SPI_RX_PIN, hw_gpio_spi);
  if (rx_pin == NULL) {
    hw_gpio_deinit(sck_pin);
    hw_gpio_deinit(tx_pin);
    return NULL;
  }
#ifdef PICO_DEFAULT_SPI_CSN_PIN
  hw_gpio_t *cs_pin = hw_gpio_init(0, PICO_DEFAULT_SPI_CSN_PIN, hw_gpio_output);
  if (cs_pin == NULL) {
    hw_gpio_deinit(sck_pin);
    hw_gpio_deinit(tx_pin);
    hw_gpio_deinit(rx_pin);
    return NULL;
  }
#else
  hw_gpio_t *cs_pin = NULL;
#endif

  hw_deviceio_t *device = hw_spi_init(PICO_DEFAULT_SPI, sck_pin, tx_pin, rx_pin,
                                      cs_pin, baud_rate, config);
  if (device == NULL) {
    if (cs_pin != NULL) {
      hw_gpio_deinit(cs_pin);
    }
    hw_gpio_deinit(rx_pin);
    hw_gpio_deinit(tx_pin);
    hw_gpio_deinit(sck_pin);
    return NULL;
  }

  hw_spi_ctx_t *ctx = _hw_deviceio_context(device);
  ctx->owns_pins = true;
  return device;
#else
  sys_debugf("hw", "spi_init_default: unsupported on this target (baud=%u)",
             baud_rate);
  (void)baud_rate;
  (void)config;
  return NULL;
#endif
}

hw_deviceio_t *hw_spi_init(uint8_t index, hw_gpio_t *sck_pin, hw_gpio_t *tx_pin,
                           hw_gpio_t *rx_pin, hw_gpio_t *cs_pin,
                           uint32_t baud_rate, const hw_spi_config_t *config) {
  sys_debugf("hw", "spi_init: index=%u baud=%u", index, baud_rate);
  if (index >= hw_spi_count() || sck_pin == NULL || tx_pin == NULL || baud_rate == 0) {
    return NULL;
  }

  hw_spi_config_t settings = config != NULL
                                 ? *config
                                 : (hw_spi_config_t){.cs_active_low = true,
                                                     .mode = hw_spi_mode_0,
                                                     .bits_per_word = 8};
  if (settings.bits_per_word == 0) {
    return NULL;
  }

  spi_cpol_t cpol;
  spi_cpha_t cpha;
  if (!_hw_spi_map_mode(settings.mode, &cpol, &cpha)) {
    return NULL;
  }

  // The block's owner, which is replaced below, stops its transfers first, as the
  // block is reset for this one
  _sys_sync_pool_lock();
  hw_deviceio_t *previous = _hw_spi_owner[index];
  _sys_sync_pool_unlock();
  if (previous != NULL) {
    _hw_spi_quiesce(_hw_deviceio_context(previous));
  }

  spi_inst_t *instance = spi_get_instance(index);
  hw_gpio_set_mode(sck_pin, hw_gpio_spi);
  hw_gpio_set_mode(tx_pin, hw_gpio_spi);
  if (rx_pin != NULL) {
    hw_gpio_set_mode(rx_pin, hw_gpio_spi);
  }
  if (cs_pin != NULL) {
    hw_gpio_set_mode(cs_pin, hw_gpio_output);
  }

  spi_init(instance, baud_rate);
  spi_set_format(instance, settings.bits_per_word, cpol, cpha, SPI_MSB_FIRST);

  hw_deviceio_t *device =
      _hw_deviceio_alloc_handle(&_hw_spi_ops, hw_deviceio_spi);
  if (device == NULL) {
    spi_deinit(instance);
    return NULL;
  }

  hw_spi_ctx_t *ctx = _hw_deviceio_context(device);
  ctx->instance = instance;
  ctx->sck_pin = sck_pin;
  ctx->tx_pin = tx_pin;
  ctx->rx_pin = rx_pin;
  ctx->cs_pin = cs_pin;
  mutex_init(&ctx->lock);
  ctx->cs_active_low = settings.cs_active_low;
  ctx->fill = settings.fill;
  ctx->owns_pins = false;

  _hw_spi_set_cs(ctx, false);

  // Register the new device as this index's owner BEFORE replacing
  // whatever was there - in that order, so if the old device happens to
  // own the exact same pins (e.g. hw_spi_init_default() called twice in a
  // row), _hw_spi_ops_deinit()'s pin-reuse check (_hw_spi_pin_in_use())
  // sees this new device already holding them and skips releasing them.
  // The read+write must be atomic together - _hw_spi_owner[] is shared
  // across both cores - but _hw_deviceio_deinit() below takes the same
  // lock internally for its own pool, so it must run after this one is
  // released, not nested inside it.
  _sys_sync_pool_lock();
  hw_deviceio_t *old_device = _hw_spi_owner[index];
  _hw_spi_owner[index] = device;
  _sys_sync_pool_unlock();

  if (old_device != NULL) {
    hw_deviceio_deinit(old_device);
  }

  return device;
}

hw_deviceio_t *hw_spi_init_device(const char *device, hw_gpio_t *cs_pin,
                                  uint32_t baud_rate, const hw_spi_config_t *config) {
  (void)device;
  (void)cs_pin;
  (void)baud_rate;
  (void)config;
  return NULL;
}
