#include <pico.h>
#include <picofuse/dev/pimoroni/presto.h>
#include <picofuse/hw.h>
#include <picofuse/pix.h>
#include <picofuse/sys.h>
#include <test/test.h>

// An SD card in a Pimoroni Presto's slot, watched for WATCH_MS while it's
// pulled out and pushed in, as often as you like: hw_poll() notices, and each
// change is reported, and checked against the card - in, with blocks and
// block 0 read; out, with none and reads failing. The screen shows it: green
// while the card's in, red while it's out, and amber if it won't start. Read
// only.

#define WATCH_MS 60000u

static hw_block_t *_card;
static hw_sdcard_status_t _status;
static bool _changed = false;
static uint8_t _block[512];
static pix_display_t *_display;
static pix_color_t _color = PIX_COLOR_BLACK;

// The whole screen in the card's color
static void _draw(pix_display_t *display, pix_bitmap_t *bitmap, void *userdata) {
  (void)display;
  (void)userdata;
  pix_bitmap_fill_rect(bitmap, (pix_point_t){0}, bitmap->size, _color);
}

static void _show(hw_sdcard_status_t status) {
  _color = (status & hw_sdcard_ready)     ? PIX_COLOR_GREEN
           : (status & hw_sdcard_removed) ? PIX_COLOR_RED
                                          : 0xFFA000FFu; // amber: there, but won't start
  pix_display_invalidate_all(_display);
}

static void _on_change(hw_block_t *sdcard, hw_sdcard_status_t status, const void *userdata) {
  (void)userdata;
  test_assert(sdcard == _card);
  _status = status;
  _changed = true;
}

// Reports the card's state, and checks it: true if it's in
static bool _report(const char *when) {
  hw_sdcard_status_t status = hw_sdcard_status(_card);
  size_t count = hw_block_count(_card);
  _show(status);
  if (status & hw_sdcard_ready) {
    test_assert(count > 0);
    test_assert(hw_block_read(_card, 0, _block));
    test_assert(_block[510] == 0x55 && _block[511] == 0xAA);
    sys_printf("[hw_037] %s: in, %u blocks, status 0x%02x\n", when, (unsigned)count,
               (unsigned)status);
    return true;
  }
  test_assert(count == 0);
  test_assert(!hw_block_read(_card, 0, _block));
  sys_printf("[hw_037] %s: out, status 0x%02x\n", when, (unsigned)status);
  return false;
}

test_main_hw(0) {
  // The screen first, as it can set the clock SPI's speed comes from
  dev_presto_t *presto = dev_presto_init(NULL);
  test_assert(presto != NULL);
  _display = dev_presto_display(presto);
  pix_display_set_callback(_display, _draw, NULL);

  hw_deviceio_t *spi = hw_spi_init_default(400000, NULL);
  hw_gpio_t *cs = hw_gpio_init(0, PRESTO_SD_CS_PIN, hw_gpio_output);
  test_assert(spi != NULL && cs != NULL);
  _card = hw_sdcard_init(spi, cs);
  test_assert(_card != NULL);
  hw_sdcard_set_callback(_card, _on_change, NULL);

  bool in = _report("at the start");
  sys_printf("[hw_037] watching for %u s: pull the card out and push it in\n", WATCH_MS / 1000);
  unsigned ins = 0, outs = 0;
  uint64_t start = sys_timestamp_ms();
  while (sys_timestamp_ms() - start < WATCH_MS) {
    hw_poll();
    pix_poll();
    if (_changed) {
      _changed = false;
      char when[24];
      sys_sprintf(when, sizeof(when), "at %u ms", (unsigned)(sys_timestamp_ms() - start));
      bool now = _report(when);
      if (now && !in) {
        test_assert(_status & hw_sdcard_inserted);
        ins++;
      } else if (!now && in) {
        outs++;
      }
      in = now;
    }
    sys_sleep_ms(10);
  }
  sys_printf("[hw_037] in %u times, out %u times\n", ins, outs);

  hw_block_deinit(_card);
  hw_gpio_deinit(cs);
  hw_deviceio_deinit(spi);
  dev_presto_deinit(presto);
}
