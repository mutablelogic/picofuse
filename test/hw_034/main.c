#include <hardware/gpio.h>
#include <hardware/i2c.h>
#include <hardware/irq.h>
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <string.h>
#include <test/test.h>

// I2C in the background on a Pico, by interrupt, with hw_deviceio_xfr_async():
// I2C0 on GP12 (SDA) and GP13 (SCL) talks to I2C1 on GP14 and GP15, wired to
// them, which is a target in this test, a memory of registers: a write's first
// byte is the register, and the rest are stored from it, and a read returns
// bytes from it. Unwired, only a transfer which nothing answers is tested.
// Pico-only.

#define TARGET 0x42
#define ABSENT 0x55

///////////////////////////////////////////////////////////////////////////////
// THE TARGET, ON I2C1

static uint8_t _memory[256];
static uint8_t _index = 0;
static bool _have_index = false;

static void _target_irq(void) {
  i2c_hw_t *hw = i2c_get_hw(i2c1);
  uint32_t stat = hw->intr_stat;
  while (hw->rxflr > 0) {
    uint32_t word = hw->data_cmd;
    if (word & I2C_IC_DATA_CMD_FIRST_DATA_BYTE_BITS) {
      _have_index = false;
    }
    if (!_have_index) {
      _index = (uint8_t)word;
      _have_index = true;
    } else {
      _memory[_index++] = (uint8_t)word;
    }
  }
  if (stat & I2C_IC_INTR_STAT_R_RD_REQ_BITS) {
    hw->data_cmd = _memory[_index++];
    (void)hw->clr_rd_req;
  }
  if (stat & I2C_IC_INTR_STAT_R_STOP_DET_BITS) {
    (void)hw->clr_stop_det;
    _have_index = false;
  }
}

static void _target_init(void) {
  gpio_set_function(14, GPIO_FUNC_I2C);
  gpio_set_function(15, GPIO_FUNC_I2C);
  gpio_pull_up(14);
  gpio_pull_up(15);
  i2c_init(i2c1, 100000);
  i2c_set_slave_mode(i2c1, true, TARGET);
  i2c_hw_t *hw = i2c_get_hw(i2c1);
  hw->rx_tl = 0;
  hw->intr_mask = I2C_IC_INTR_MASK_M_RX_FULL_BITS | I2C_IC_INTR_MASK_M_RD_REQ_BITS |
                  I2C_IC_INTR_MASK_M_STOP_DET_BITS;
  irq_set_exclusive_handler(I2C1_IRQ, _target_irq);
  irq_set_enabled(I2C1_IRQ, true);
}

///////////////////////////////////////////////////////////////////////////////
// THE CONTROLLER, ON I2C0

static uint8_t _buf[128];
static volatile int _callbacks = 0;
static volatile size_t _transferred = 0;
static volatile bool _running = false;
static volatile int _chained = 0;
static int _tag;

static void _on_done(hw_deviceio_t *device, size_t transferred, void *userdata) {
  test_assert(userdata == &_tag);
  _transferred = transferred;
  _callbacks++;
  // The next, unless the device is closing, when it's refused
  if (_chained > 0 && hw_deviceio_xfr_async(device, _buf, 2, 0, _on_done, &_tag)) {
    _chained--;
    return;
  }
  _running = false;
}

static bool _start(hw_deviceio_t *i2c, size_t tx, size_t rx) {
  _running = true;
  if (!hw_deviceio_xfr_async(i2c, _buf, tx, rx, _on_done, &_tag)) {
    _running = false;
    return false;
  }
  return true;
}

static bool _wait(void) {
  uint64_t start = sys_timestamp_ms();
  while (_running && sys_timestamp_ms() - start < 1000) {
    tight_loop_contents();
  }
  return !_running;
}

test_main_hw(0) {
  hw_gpio_t *sda = hw_gpio_init(0, 12, hw_gpio_i2c);
  hw_gpio_t *scl = hw_gpio_init(0, 13, hw_gpio_i2c);
  test_assert(sda != NULL && scl != NULL);
  hw_deviceio_t *i2c = hw_i2c_init(0, TARGET, sda, scl);
  hw_deviceio_t *absent = hw_i2c_init(0, ABSENT, NULL, NULL);
  test_assert(i2c != NULL && absent != NULL);

  // The target first, as its pins are on the bus once they're wired, and pull it
  // down until they're I2C's, pulled up
  _target_init();

  // Nothing answers, which is a transfer of nothing
  _callbacks = 0;
  _running = true;
  test_assert(hw_deviceio_xfr_async(absent, _buf, 2, 0, _on_done, &_tag));
  test_assert(_wait() && _callbacks == 1 && _transferred == 0);
  test_assert(!hw_deviceio_xfr_async(absent, _buf, 2, 0, NULL, NULL)); // no callback

  // The bus closed, with its interrupt, and opened again, which can transfer
  // in the background again
  hw_deviceio_deinit(absent);
  hw_deviceio_deinit(i2c);
  i2c = hw_i2c_init(0, TARGET, sda, scl);
  absent = hw_i2c_init(0, ABSENT, NULL, NULL);
  test_assert(i2c != NULL && absent != NULL);
  _callbacks = 0;
  _running = true;
  test_assert(hw_deviceio_xfr_async(absent, _buf, 2, 0, _on_done, &_tag));
  test_assert(_wait() && _callbacks == 1 && _transferred == 0);

  if (!hw_i2c_detect(i2c, TARGET)) {
    sys_printf("[hw_034] GP12-GP14 and GP13-GP15 aren't wired, skipping the rest\n");
    hw_deviceio_deinit(absent);
    hw_deviceio_deinit(i2c);
    return;
  }

  // A write, which the target stores from its register
  _buf[0] = 0x10;
  _buf[1] = 0xAB;
  _buf[2] = 0xCD;
  test_assert(_start(i2c, 3, 0) && _wait());
  test_assert(_transferred == 3 && _memory[0x10] == 0xAB && _memory[0x11] == 0xCD);

  // Written and then read, with a restart between
  memset(_buf, 0, sizeof(_buf));
  _buf[0] = 0x10;
  test_assert(_start(i2c, 1, 2) && _wait());
  test_assert(_transferred == 3 && _buf[1] == 0xAB && _buf[2] == 0xCD);

  // More than the FIFOs hold, both ways
  _buf[0] = 0x40;
  for (int i = 0; i < 40; i++) {
    _buf[1 + i] = (uint8_t)(0x80 + i);
  }
  test_assert(_start(i2c, 41, 0) && _wait() && _transferred == 41);
  test_assert(_memory[0x40] == 0x80 && _memory[0x40 + 39] == 0x80 + 39);
  memset(_buf, 0, sizeof(_buf));
  _buf[0] = 0x40;
  test_assert(_start(i2c, 1, 40) && _wait() && _transferred == 41);
  for (int i = 0; i < 40; i++) {
    test_assert(_buf[1 + i] == (uint8_t)(0x80 + i));
  }

  // A second refused while one runs, and a blocking read waits for it, on
  // another device on the same bus too
  test_assert(_start(i2c, 41, 0));
  test_assert(!hw_deviceio_xfr_async(i2c, _buf, 2, 0, _on_done, &_tag));
  test_assert(!hw_deviceio_xfr_async(absent, _buf, 2, 0, _on_done, &_tag));
  uint8_t reg[2] = {0};
  test_assert(hw_deviceio_read_reg(i2c, 0x10, reg, 2, 100) == 2);
  test_assert(!_running && reg[0] == 0xAB && reg[1] == 0xCD);

  // Started from the callback, one after another
  _callbacks = 0;
  _chained = 4;
  _buf[0] = 0x20;
  _buf[1] = 0x5A;
  test_assert(_start(i2c, 2, 0) && _wait());
  test_assert(_callbacks == 5 && _chained == 0 && _memory[0x20] == 0x5A);

  // Deinitialized while transfers chain from the callback: the one running
  // finishes, and its callback, and no more start
  _callbacks = 0;
  _chained = 100;
  test_assert(_start(i2c, 2, 0));
  hw_deviceio_deinit(i2c);
  int after = _callbacks;
  test_assert(after >= 1 && _chained > 0);
  sys_sleep_ms(20);
  test_assert(_callbacks == after);
  _chained = 0;

  hw_deviceio_deinit(absent);
}
