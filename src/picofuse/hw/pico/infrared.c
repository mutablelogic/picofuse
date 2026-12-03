#include "../../sys/pico/sync.h"
#include <picofuse/hw.h>
#include <picofuse/sys.h>

#include "hardware/clocks.h"
#include "hardware/pio.h"
#include "hardware/irq.h"
#include "infrared_rx.pio.h"
#include "infrared_tx.pio.h"
#include "pico/time.h"

// Infrared handles, from a static pool: a receiver's pin and an IR LED's, of
// which it owns whichever it has. A slot's claimed by its `used` flag, which
// is set by compare and swap, so two which start at once get two.
//
// Each side is a PIO state machine. Transmitting (infrared_tx.pio) is fed a
// carrier period count for each mark and space. Receiving (infrared_rx.pio)
// times each mark and space, and declares the timeout itself, so there's no
// alarm: each is a word on its RX FIFO, which a PIO interrupt, shared by
// the receivers on that PIO, drains into the callback.

#define HW_INFRARED_DEFAULT_CARRIER_FREQ 38000u
#define HW_INFRARED_DEFAULT_TIMEOUT_US 50000u

// Transmitting waits for no longer than its durations, and this
#define HW_INFRARED_TX_MARGIN_US 10000u

///////////////////////////////////////////////////////////////////////////////
// TYPES

struct hw_infrared_t {
  sys_atomic_t used;
  hw_gpio_t *rx_pin; // or NULL
  hw_gpio_t *tx_pin; // or NULL

  // Transmitting
  PIO tx_pio;
  uint tx_sm;
  uint tx_offset;
  uint32_t carrier_freq;

  // Receiving: the callback's NULL while it's changed
  PIO rx_pio;
  uint rx_sm;
  uint rx_offset;
  uint32_t timeout_us;
  hw_infrared_callback_t volatile callback;
  void *volatile userdata;
};

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

static hw_infrared_t _hw_infrared_pool[HW_INFRARED_CAPACITY];

// Whether each PIO's interrupt has the receivers' handler
static bool _hw_infrared_irq[NUM_PIOS];

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

// A word from a receiver's state machine: its kind's in its value (see
// infrared_rx.pio)
static void _hw_infrared_word(hw_infrared_t *ir, uint32_t word) {
  hw_infrared_callback_t callback = ir->callback;
  if (callback == NULL) {
    return;
  }
  if (word & 0x80000000u) {
    callback(ir, hw_infrared_event_mark, ~word, ir->userdata);
  } else if (word == 0) {
    callback(ir, hw_infrared_event_timeout, ir->timeout_us, ir->userdata);
  } else {
    callback(ir, hw_infrared_event_space, ir->timeout_us - word, ir->userdata);
  }
}

// A PIO's interrupt: drains its receivers' FIFOs
static void _hw_infrared_irq_handler(void) {
  for (size_t i = 0; i < HW_INFRARED_CAPACITY; i++) {
    hw_infrared_t *ir = &_hw_infrared_pool[i];
    if (sys_atomic_get(&ir->used) == 0 || ir->rx_pin == NULL) {
      continue;
    }
    while (!pio_sm_is_rx_fifo_empty(ir->rx_pio, ir->rx_sm)) {
      _hw_infrared_word(ir, pio_sm_get(ir->rx_pio, ir->rx_sm));
    }
  }
}

static pio_interrupt_source_t _hw_infrared_rx_source(uint sm) {
  return (pio_interrupt_source_t)(pis_sm0_rx_fifo_not_empty + sm);
}

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

hw_infrared_t *hw_infrared_init(hw_gpio_t *rx_pin, hw_gpio_t *tx_pin,
                                const hw_infrared_config_t *config) {
  if ((rx_pin == NULL && tx_pin == NULL) || rx_pin == tx_pin) {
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

  ir->carrier_freq = (config != NULL && config->carrier_freq != 0)
                         ? config->carrier_freq
                         : HW_INFRARED_DEFAULT_CARRIER_FREQ;
  ir->timeout_us = (config != NULL && config->timeout_us != 0) ? config->timeout_us
                                                               : HW_INFRARED_DEFAULT_TIMEOUT_US;

  // The state machine drives the LED's pin, low until there's a mark
  if (tx_pin != NULL) {
    uint pin = hw_gpio_pin(tx_pin);
    if (!pio_claim_free_sm_and_add_program_for_gpio_range(
            &infrared_tx_program, &ir->tx_pio, &ir->tx_sm, &ir->tx_offset, pin, 1, true)) {
      sys_atomic_set(&ir->used, 0);
      return NULL;
    }
    hw_gpio_set_mode(tx_pin, hw_gpio_output);
    hw_gpio_set(tx_pin, false);
    infrared_tx_program_init(ir->tx_pio, ir->tx_sm, ir->tx_offset, pin,
                             (float)ir->carrier_freq);
  }

  // The receiver's pin, pulled up, as it's low for a mark: its state
  // machine's words interrupt, but go nowhere until there's a callback
  if (rx_pin != NULL) {
    uint pin = hw_gpio_pin(rx_pin);
    if (!pio_claim_free_sm_and_add_program_for_gpio_range(
            &infrared_rx_program, &ir->rx_pio, &ir->rx_sm, &ir->rx_offset, pin, 1, true)) {
      if (tx_pin != NULL) {
        pio_remove_program_and_unclaim_sm(&infrared_tx_program, ir->tx_pio, ir->tx_sm,
                                          ir->tx_offset);
        hw_gpio_set_mode(tx_pin, hw_gpio_none);
      }
      sys_atomic_set(&ir->used, 0);
      return NULL;
    }
    ir->callback = NULL;
    ir->userdata = NULL;
    ir->timeout_us = ir->timeout_us > 0x7FFFFFFFu ? 0x7FFFFFFFu : ir->timeout_us;
    hw_gpio_set_mode(rx_pin, hw_gpio_pullup);
    infrared_rx_program_init(ir->rx_pio, ir->rx_sm, ir->rx_offset, pin, ir->timeout_us);

    uint index = pio_get_index(ir->rx_pio);
    uint irq = (uint)pio_get_irq_num(ir->rx_pio, 0);
    _sys_sync_pool_lock();
    if (!_hw_infrared_irq[index]) {
      _hw_infrared_irq[index] = true;
      irq_add_shared_handler(irq, _hw_infrared_irq_handler,
                             PICO_SHARED_IRQ_HANDLER_DEFAULT_ORDER_PRIORITY);
    }
    _sys_sync_pool_unlock();
    irq_set_enabled(irq, true);
  }

  ir->rx_pin = rx_pin;
  ir->tx_pin = tx_pin;
  if (rx_pin != NULL) {
    pio_set_irqn_source_enabled(ir->rx_pio, 0, _hw_infrared_rx_source(ir->rx_sm), true);
  }
  return ir;
}

// Devices are Linux's
hw_infrared_t *hw_infrared_init_device(const char *rx_device, const char *tx_device,
                                       const hw_infrared_config_t *config) {
  (void)rx_device;
  (void)tx_device;
  (void)config;
  return NULL;
}

void hw_infrared_deinit(hw_infrared_t *ir) {
  if (ir == NULL || sys_atomic_get(&ir->used) == 0) {
    return;
  }
  if (ir->rx_pin != NULL) {
    pio_set_irqn_source_enabled(ir->rx_pio, 0, _hw_infrared_rx_source(ir->rx_sm), false);
    pio_sm_set_enabled(ir->rx_pio, ir->rx_sm, false);
    pio_remove_program_and_unclaim_sm(&infrared_rx_program, ir->rx_pio, ir->rx_sm,
                                      ir->rx_offset);
    hw_gpio_deinit(ir->rx_pin);
  }
  if (ir->tx_pin != NULL) {
    pio_sm_set_enabled(ir->tx_pio, ir->tx_sm, false);
    pio_remove_program_and_unclaim_sm(&infrared_tx_program, ir->tx_pio, ir->tx_sm,
                                      ir->tx_offset);
    hw_gpio_deinit(ir->tx_pin);
  }
  ir->rx_pin = NULL;
  ir->tx_pin = NULL;
  ir->callback = NULL;
  sys_atomic_set(&ir->used, 0);
}

///////////////////////////////////////////////////////////////////////////////
// PROPERTIES

bool hw_infrared_can_receive(const hw_infrared_t *ir) {
  return ir != NULL && ir->rx_pin != NULL;
}

bool hw_infrared_can_send(const hw_infrared_t *ir) {
  return ir != NULL && ir->tx_pin != NULL;
}

///////////////////////////////////////////////////////////////////////////////
// METHODS

// Its interrupt's off while the callback's changed, so a word doesn't see
// the callback with the last one's userdata; and words from before it are
// dropped, as they're the last callback's
bool hw_infrared_set_callback(hw_infrared_t *ir, hw_infrared_callback_t callback,
                              void *userdata) {
  if (ir == NULL || ir->rx_pin == NULL) {
    return false;
  }
  pio_interrupt_source_t source = _hw_infrared_rx_source(ir->rx_sm);
  pio_set_irqn_source_enabled(ir->rx_pio, 0, source, false);
  pio_sm_clear_fifos(ir->rx_pio, ir->rx_sm);
  ir->userdata = userdata;
  ir->callback = callback;
  pio_set_irqn_source_enabled(ir->rx_pio, 0, source, true);
  return true;
}

bool hw_infrared_transmit(hw_infrared_t *ir, const uint32_t *durations_us, size_t count) {
  if (ir == NULL || ir->tx_pin == NULL || (durations_us == NULL && count > 0)) {
    return false;
  }
  if (count == 0) {
    return true;
  }

  // Waiting, for FIFO space or the end, is for no longer than the durations
  uint64_t total = HW_INFRARED_TX_MARGIN_US;
  for (size_t i = 0; i < count; i++) {
    total += durations_us[i];
  }
  uint64_t deadline = time_us_64() + total;

  // From the start, which is a mark, whichever the last sequence ended on:
  // it's stalled on a pull, with the pin low
  PIO pio = ir->tx_pio;
  uint sm = ir->tx_sm;
  uint mark = ir->tx_offset + infrared_tx_offset_mark;
  uint space = ir->tx_offset + infrared_tx_offset_space;
  pio_sm_exec(pio, sm, pio_encode_jmp(mark));

  for (size_t i = 0; i < count; i++) {
    // The state machine counts whole carrier periods, from "periods - 1",
    // as its counter's last value still plays a period. Rounded to the
    // nearest, as a receiver tolerates a little error better than a bias
    // which compounds over a frame.
    uint64_t periods = ((uint64_t)durations_us[i] * ir->carrier_freq + 500000u) / 1000000u;
    uint32_t word = periods > 0 ? (uint32_t)(periods - 1) : 0;
    while (pio_sm_is_tx_fifo_full(pio, sm)) {
      if (time_us_64() > deadline) {
        return false;
      }
    }
    pio_sm_put(pio, sm, word);
  }

  // Finished when it's at a pull with nothing to pull, which is after the
  // last duration, with the pin low. The FIFO's read first: empty then,
  // with nothing more put, a pull after that is stalled for good.
  for (;;) {
    if (pio_sm_is_tx_fifo_empty(pio, sm)) {
      uint pc = pio_sm_get_pc(pio, sm);
      if (pc == mark || pc == space) {
        break;
      }
    }
    if (time_us_64() > deadline) {
      return false;
    }
  }
  return true;
}
