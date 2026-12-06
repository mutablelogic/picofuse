#include <picofuse/dev/pimoroni/presto.h>
#include <picofuse/fs.h>
#include <picofuse/hw.h>
#include <picofuse/pix.h>
#include <picofuse/sys.h>
#include <stdio.h>
#include <string.h>
#include <test/pix.h>
#include <test/test.h>
#include <hardware/clocks.h>

FS_VOLUME_LINK_LITTLEFS();

// LittleFS on a Pimoroni Presto's flash, written while its display streams from
// PSRAM, which shares flash's QSPI bus, at 480x480, which hung the chip once an
// erase or write started with the stream reading: files written, read back and
// removed, while a square moves across bars, drawn between each round; with a
// buffer in PSRAM checked after each, as PSRAM's set up again after each erase
// and write; then the display drawn as often as before. At 240x240 first, which
// isn't streamed, then at 480x480 at 150 MHz and at 200 MHz. A hang's reported,
// by the watchdog, rather than leaving a board over USB stuck. Pico-only, on the
// pimoroni_presto board.

#define REGION (128u * 1024u) // 32 sectors
#define ROUNDS 40u
#define FILE_BYTES 6000u // more than a sector
#define KEEP 4u          // files kept, so older ones are removed, and erased again
#define SQUARE 60
#define SENTINEL_WORDS (64u * 1024u)
#define SHOWN_MS 1000u
#define IDLE_MS 50u // after each round, for the display, at 480, to swap

static pix_point_t _square = {0, 200};
static uint32_t _draws = 0;

static void _draw(pix_display_t *display, pix_bitmap_t *bitmap, void *userdata) {
  (void)display;
  (void)userdata;
  static const pix_color_t bars[] = {PIX_COLOR_WHITE, PIX_COLOR_RED,   PIX_COLOR_GREEN,
                                     PIX_COLOR_BLUE,  0x00FFFFFFu,     0xFF00FFFFu,
                                     0xFFFF00FFu,     PIX_COLOR_BLACK};
  pix_size_t size = bitmap->size;
  int16_t w = (int16_t)(size.w / 8);
  for (int i = 0; i < 8; i++) {
    pix_bitmap_fill_rect(bitmap, (pix_point_t){(int16_t)(i * w), 0},
                         (pix_size_t){(uint16_t)w, size.h}, bars[i]);
  }
  pix_bitmap_fill_rect(bitmap, _square, (pix_size_t){SQUARE, SQUARE}, PIX_COLOR_WHITE);
  _draws++;
}

// The square one step on, and drawn, if the display's ready
static void _step(pix_display_t *display) {
  pix_display_invalidate(display, _square, (pix_size_t){SQUARE, SQUARE});
  _square.x = (int16_t)((_square.x + 8) % (pix_display_size(display).w - SQUARE));
  pix_display_invalidate(display, _square, (pix_size_t){SQUARE, SQUARE});
  test_pix_poll();
  hw_poll(); // which feeds the watchdog
}

static uint8_t _byte(uint32_t round, size_t i) { return (uint8_t)(round * 31u + i * 7u + (i >> 8)); }

static void _put(fs_volume_t *volume, uint32_t round) {
  static uint8_t data[FILE_BYTES];
  for (size_t i = 0; i < FILE_BYTES; i++) {
    data[i] = _byte(round, i);
  }
  char path[16];
  snprintf(path, sizeof(path), "/r%u.bin", (unsigned)round);
  sys_iostream_t *s = fs_file_open(volume, path,
                                   sys_iostream_event_write | sys_iostream_event_create |
                                       sys_iostream_event_truncate);
  test_assert(s != NULL);
  test_assert(sys_iostream_write(s, (const char *)data, FILE_BYTES) == FILE_BYTES);
  sys_iostream_close(s);
}

static bool _has(fs_volume_t *volume, uint32_t round) {
  static uint8_t data[FILE_BYTES + 1];
  char path[16];
  snprintf(path, sizeof(path), "/r%u.bin", (unsigned)round);
  sys_iostream_t *s = fs_file_open(volume, path, sys_iostream_event_read);
  if (s == NULL) {
    return false;
  }
  size_t n = sys_iostream_read(s, (char *)data, sizeof(data));
  sys_iostream_close(s);
  bool ok = n == FILE_BYTES;
  for (size_t i = 0; ok && i < FILE_BYTES; i++) {
    ok = data[i] == _byte(round, i);
  }
  return ok;
}

static void _remove(fs_volume_t *volume, uint32_t round) {
  char path[16];
  snprintf(path, sizeof(path), "/r%u.bin", (unsigned)round);
  test_assert(fs_file_remove(volume, path, NULL));
}

// How many of the PSRAM buffer's words aren't what was written
static size_t _sentinel_bad(volatile uint32_t *sentinel) {
  size_t bad = 0;
  for (size_t i = 0; i < SENTINEL_WORDS; i++) {
    bad += sentinel[i] != (uint32_t)(i * 2654435761u);
  }
  return bad;
}

static void _run(dev_presto_size_t size, dev_presto_clock_t clock) {
  dev_presto_config_t config = {.size = size, .clock = clock};
  dev_presto_t *presto = dev_presto_init(&config);
  test_assert(presto != NULL);
  pix_display_t *display = dev_presto_display(presto);
  test_assert(display != NULL);
  pix_display_set_callback(display, _draw, NULL);
  unsigned mhz = (unsigned)(clock_get_hz(clk_sys) / 1000000u);

  volatile uint32_t *sentinel =
      sys_mem_arena_alloc(sys_mem_psram(), SENTINEL_WORDS * sizeof(uint32_t));
  test_assert(sentinel != NULL);
  for (size_t i = 0; i < SENTINEL_WORDS; i++) {
    sentinel[i] = (uint32_t)(i * 2654435761u);
  }

  // Shown before flash is touched
  uint32_t before = _draws;
  pix_display_invalidate_all(display);
  for (uint64_t start = sys_timestamp_ms(); sys_timestamp_ms() - start < SHOWN_MS;) {
    _step(display);
    sys_sleep_ms(5);
  }
  before = _draws - before;
  sys_printf("[fs_006] %u MHz, %ux%u: drawn %u times in %u ms before\n", mhz,
             pix_display_size(display).w, pix_display_size(display).h, (unsigned)before,
             (unsigned)SHOWN_MS);
  sys_sleep_ms(100); // so it's seen if flash stops it
  hw_block_t *block = hw_block_init_flash(REGION);
  test_assert(block != NULL);
  fs_volume_t *volume = fs_volume_format(block, fs_volume_littlefs, "presto");
  test_assert(volume != NULL);

  // Written, read back and removed, the square moving between each
  uint32_t draws = _draws;
  uint64_t start = sys_timestamp_ms();
  for (uint32_t round = 0; round < ROUNDS; round++) {
    _put(volume, round);
    _step(display);
    test_assert(_has(volume, round));
    _step(display);
    if (round >= KEEP) {
      test_assert(_has(volume, round - KEEP));
      _remove(volume, round - KEEP);
      _step(display);
    }
    for (uint64_t idle = sys_timestamp_ms(); sys_timestamp_ms() - idle < IDLE_MS;) {
      _step(display);
      sys_sleep_ms(5);
    }
    size_t bad = _sentinel_bad(sentinel);
    if (bad != 0) {
      sys_printf("[fs_006] round %u: %u PSRAM words changed\n", (unsigned)round, (unsigned)bad);
    }
    test_assert(bad == 0);
  }
  uint64_t took = sys_timestamp_ms() - start;
  sys_printf("[fs_006] %u MHz: %u rounds of %u bytes in %u ms, drawn %u times\n", mhz,
             (unsigned)ROUNDS, (unsigned)FILE_BYTES, (unsigned)took, (unsigned)(_draws - draws));
  test_assert(_draws - draws >= ROUNDS); // the display kept up between rounds

  // Mounted again, with the last files there
  fs_volume_deinit(volume);
  volume = fs_volume_init(block);
  test_assert(volume != NULL);
  for (uint32_t round = ROUNDS - KEEP; round < ROUNDS; round++) {
    test_assert(_has(volume, round));
  }
  fs_volume_deinit(volume);
  hw_block_deinit(block);

  // The display still drawing and showing, once flash is left alone
  draws = _draws;
  for (start = sys_timestamp_ms(); sys_timestamp_ms() - start < SHOWN_MS;) {
    _step(display);
    sys_sleep_ms(5);
  }
  sys_printf("[fs_006] %u MHz: drawn %u times in %u ms after\n", mhz,
             (unsigned)(_draws - draws), (unsigned)SHOWN_MS);
  test_assert(before > 0 && _draws - draws >= before / 2); // as often as before
  test_assert(_sentinel_bad(sentinel) == 0);

  sys_mem_arena_free(sys_mem_psram(), (void *)sentinel);
  dev_presto_deinit(presto);
}

test_main_hw(0) {
  hw_watchdog_t *watchdog = hw_watchdog_init();
  test_assert(watchdog != NULL);
  if (hw_watchdog_did_reset(watchdog)) {
    hw_watchdog_deinit(watchdog);
    sys_printf("[fs_006] reset by the watchdog: it hung\n");
    test_assert(false);
  }
  hw_watchdog_enable(watchdog, true);
  _run(dev_presto_size_240, dev_presto_clock_150mhz); // in SRAM, so not streamed from PSRAM
  _run(dev_presto_size_480, dev_presto_clock_150mhz);
  _run(dev_presto_size_480, dev_presto_clock_200mhz);
  hw_watchdog_deinit(watchdog);
}
