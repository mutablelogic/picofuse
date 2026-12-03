#include "../../src/picofuse/hw/deviceio/private.h"
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <pthread.h>
#include <string.h>
#include <test/test.h>

// hw_sdcard_init() and its block device against a card simulated in memory, as
// a device I/O backend which speaks SD's SPI protocol a byte at a time: SDHC
// (addressed by block) and SDSC (by byte, with a version 1 CSD), reads and
// writes back, out of range, no card, a failure reported to the callback, a
// card removed and inserted again, found by hw_poll(), and what the driver
// must do: 400 kHz to start, 0xFF while reading, and CRCs; selected by holding
// the device, and deselected for its power-up clocks; the device set up
// again for each command, after another driver's changed it; and the device
// let go of once, when an application command fails, while the caller holds
// it.

#define BLOCK 512
#define HC_BLOCKS 1024 // C_SIZE 0: 512 KB
#define SC_BLOCKS 512  // C_SIZE 127, C_SIZE_MULT 0, READ_BL_LEN 9

///////////////////////////////////////////////////////////////////////////////
// THE CARD

static struct {
  bool present, hc, v1;
  uint8_t data[HC_BLOCKS][BLOCK];
  size_t blocks;

  // The driver's side
  uint32_t baud_rate;
  uint8_t fill;
  bool slow_start;  // CMD0 at 400 kHz or less
  bool bad_crc;     // a command with a wrong CRC
  bool bad_fill;    // read with anything but 0xFF
  uint32_t address; // of the last read or write
  int fail_reads;   // reads to answer with an error
  bool fail_app;    // answer CMD55 with an error

  // Its state: a card answers nothing but CMD0 until it's in SPI mode
  bool spi, idle, app;
  int starting; // ACMD41s until it's ready
  uint8_t cmd[6];
  size_t cmd_len;
  int writing; // -1, or bytes of a write's block received, after its token
  bool write_token;
  uint8_t block[BLOCK + 2];
  uint8_t out[BLOCK + 32];
  size_t out_head, out_len;
} _card;

// The bus: whether the device's held (hw_deviceio_lock()), which asserts chip
// select, and its polarity; the card's selected while it's low. What the card
// is sent while it's deselected, before it's in SPI mode (its power-up
// clocks), and after (as a command ends), is counted, and talking to it
// deselected, other than with 0xFF, noted.
static struct {
  bool held, cs_active_low;
  size_t clocks_before, clocks_after;
  bool talked_deselected;
} _bus = {.cs_active_low = true};

static bool _selected(void) { return _bus.held ? _bus.cs_active_low : !_bus.cs_active_low; }

static void _queue(uint8_t byte) {
  _card.out[(_card.out_head + _card.out_len++) % sizeof(_card.out)] = byte;
}

static uint8_t _pop(void) {
  if (_card.out_len == 0) {
    return 0xFF;
  }
  uint8_t byte = _card.out[_card.out_head];
  _card.out_head = (_card.out_head + 1) % sizeof(_card.out);
  _card.out_len--;
  return byte;
}

static uint8_t _crc7(const uint8_t *data, size_t n) {
  uint8_t crc = 0;
  for (size_t i = 0; i < n; i++) {
    for (int bit = 0; bit < 8; bit++) {
      crc = (uint8_t)(crc << 1);
      if ((((data[i] << bit) & 0xFF) ^ crc) & 0x80) {
        crc ^= 0x09;
      }
    }
  }
  return (uint8_t)((crc << 1) | 1);
}

// A data block: a byte's wait, its token, the bytes and a CRC
static void _queue_data(const uint8_t *data, size_t n) {
  _queue(0xFF);
  _queue(0xFE);
  for (size_t i = 0; i < n; i++) {
    _queue(data[i]);
  }
  _queue(0x00);
  _queue(0x00);
}

static size_t _block_of(uint32_t address, bool *ok) {
  size_t index = _card.hc ? address : address / BLOCK;
  *ok = index < _card.blocks && (_card.hc || address % BLOCK == 0);
  return index;
}

static void _command(void) {
  uint8_t cmd = _card.cmd[0] & 0x3F;
  uint32_t arg = ((uint32_t)_card.cmd[1] << 24) | ((uint32_t)_card.cmd[2] << 16) |
                 ((uint32_t)_card.cmd[3] << 8) | _card.cmd[4];
  if (_card.cmd[5] != _crc7(_card.cmd, 5)) {
    _card.bad_crc = true;
  }
  bool app = _card.app;
  _card.app = false;
  uint8_t idle = _card.idle ? 0x01 : 0x00;
  if (!_card.spi && cmd != 0) {
    return;
  }
  _queue(0xFF); // NCR

  if (cmd == 0) {
    _card.spi = true;
    _card.idle = true;
    _card.starting = 3;
    _card.slow_start = _card.baud_rate <= 400000;
    _queue(0x01);
  } else if (cmd == 8) {
    if (_card.v1) {
      _queue(0x05); // illegal, idle
    } else {
      _queue(idle);
      _queue(0x00);
      _queue(0x00);
      _queue((uint8_t)(arg >> 8));
      _queue((uint8_t)arg);
    }
  } else if (cmd == 55) {
    _card.app = !_card.fail_app;
    _queue(_card.fail_app ? 0x04 : idle);
  } else if (app && cmd == 41) {
    if (_card.hc && !(arg & (1u << 30))) {
      _queue(0x01); // SDHC never finishes without HCS
    } else if (--_card.starting <= 0) {
      _card.idle = false;
      _queue(0x00);
    } else {
      _queue(0x01);
    }
  } else if (cmd == 58) {
    _queue(idle);
    _queue(_card.hc ? 0xC0 : 0x80);
    _queue(0xFF);
    _queue(0x80);
    _queue(0x00);
  } else if (_card.idle) {
    _queue(0x05); // not initialised: illegal
  } else if (cmd == 16) {
    _queue(arg == BLOCK ? 0x00 : 0x40);
  } else if (cmd == 9) {
    uint8_t csd[16] = {0};
    if (_card.hc) {
      csd[0] = 0x40; // CSD 2.0, C_SIZE 0
    } else {
      csd[5] = 0x09;          // READ_BL_LEN 9
      csd[6] = 0x00;          // C_SIZE 127 = 0b00_0001_1111_11
      csd[7] = 0x1F;
      csd[8] = 0xC0;
      csd[9] = 0x00;          // C_SIZE_MULT 0
      csd[10] = 0x00;
    }
    _queue(0x00);
    _queue_data(csd, sizeof(csd));
  } else if (cmd == 17) {
    bool ok;
    size_t index = _block_of(arg, &ok);
    _card.address = arg;
    if (!ok) {
      _queue(0x40); // parameter error
    } else if (_card.fail_reads > 0) {
      _card.fail_reads--;
      _queue(0x00);
      _queue(0xFF);
      _queue(0x08); // a data error token
    } else {
      _queue(0x00);
      _queue_data(_card.data[index], BLOCK);
    }
  } else if (cmd == 24) {
    bool ok;
    _block_of(arg, &ok);
    _card.address = arg;
    _queue(ok ? 0x00 : 0x40);
    if (ok) {
      _card.writing = 0;
      _card.write_token = false;
    }
  } else if (cmd == 13) {
    _queue(0x00);
    _queue(0x00);
  } else {
    _queue(0x04);
  }
}

// A byte the driver sends
static void _in(uint8_t byte) {
  if (_card.writing >= 0) {
    if (!_card.write_token) {
      _card.write_token = byte == 0xFE;
      return;
    }
    _card.block[_card.writing++] = byte;
    if (_card.writing == BLOCK + 2) {
      bool ok;
      size_t index = _block_of(_card.address, &ok);
      memcpy(_card.data[index], _card.block, BLOCK);
      _card.writing = -1;
      _queue(0x05); // accepted
      _queue(0x00); // busy
      _queue(0x00);
    }
    return;
  }
  if (_card.cmd_len == 0 && (byte & 0xC0) != 0x40) {
    return; // not a command's start
  }
  _card.cmd[_card.cmd_len++] = byte;
  if (_card.cmd_len == sizeof(_card.cmd)) {
    _card.cmd_len = 0;
    _command();
  }
}

static size_t _xfr(hw_deviceio_t *device, void *data, size_t tx, size_t rx, uint32_t timeout_ms) {
  (void)device;
  (void)timeout_ms;
  uint8_t *bytes = data;
  for (size_t i = 0; i < tx + rx; i++) {
    if (!_selected()) {
      // Deselected, it ignores what it's sent, and lets go of MISO,
      // abandoning a command, or its response
      if (i < tx && bytes[i] != 0xFF) {
        _bus.talked_deselected = true;
      }
      if (i >= tx) {
        bytes[i] = 0xFF;
      }
      if (_card.spi) {
        _bus.clocks_after++;
      } else {
        _bus.clocks_before++;
      }
      _card.cmd_len = _card.out_len = 0;
      continue;
    }
    if (!_card.present) {
      if (i >= tx) {
        bytes[i] = 0xFF;
      }
      continue;
    }
    if (i < tx) {
      _pop(); // what the card sends while it's written to is lost
      _in(bytes[i]);
    } else {
      if (_card.fill != 0xFF) {
        _card.bad_fill = true;
      }
      bytes[i] = _pop();
      _in(_card.fill);
    }
  }
  return tx + rx;
}

static bool _set_config(hw_deviceio_t *device, uint32_t baud_rate, const hw_spi_config_t *config) {
  (void)device;
  _card.baud_rate = baud_rate;
  if (config != NULL) {
    _card.fill = config->fill;
    _bus.cs_active_low = config->cs_active_low;
  }
  return true;
}

static void _hold(hw_deviceio_t *device, bool held) {
  (void)device;
  _bus.held = held;
}

static const hw_deviceio_ops_t _ops = {
    .xfr = _xfr, .set_config = _set_config, .hold = _hold};
static const hw_deviceio_ops_t _not_spi = {.xfr = _xfr};

static void _insert(bool present, bool hc, bool v1) {
  memset(&_card, 0, sizeof(_card));
  _card.present = present;
  _card.hc = hc;
  _card.v1 = v1;
  _card.blocks = hc ? HC_BLOCKS : SC_BLOCKS;
  _card.baud_rate = 10000000;
  _card.writing = -1;
}

// The card out, and back in, with its data, but out of SPI mode
static void _pull(void) { _card.present = false; }

static void _push(void) {
  _card.present = true;
  _card.spi = _card.app = false;
  _card.cmd_len = _card.out_len = 0;
  _card.writing = -1;
}

// hw_poll(), once a card's due to be checked
static void _poll(void) {
  sys_sleep_ms(HW_SDCARD_POLL_MS + 10);
  hw_poll();
}

///////////////////////////////////////////////////////////////////////////////
// TESTS

// Another thread's transfer in the background, which fails while the device's
// held
static volatile bool _async = true;
static void _ignore(hw_deviceio_t *device, size_t transferred, void *userdata) {
  (void)device;
  (void)transferred;
  (void)userdata;
}
// Another thread's read
static hw_block_t *_reader_card;
static bool _reader_ok = false;
static void *_reader(void *arg) {
  (void)arg;
  static uint8_t block[BLOCK];
  _reader_ok = hw_block_read(_reader_card, 1, block);
  return NULL;
}

static void *_try_async(void *arg) {
  static uint8_t byte = 0xFF;
  _async = hw_deviceio_xfr_async(arg, &byte, 1, 0, _ignore, NULL);
  return NULL;
}

static int _callbacks = 0;
static hw_sdcard_status_t _last = 0;

static void _on_change(hw_block_t *sdcard, hw_sdcard_status_t status, const void *userdata) {
  (void)sdcard;
  test_assert(userdata == &_callbacks);
  _callbacks++;
  _last = status;
}

static void _pattern(uint8_t *block, size_t index) {
  for (size_t i = 0; i < BLOCK; i++) {
    block[i] = (uint8_t)(index * 7 + i);
  }
}

// Writes, then reads back, the first, a middle and the last block
static void _write_read(hw_block_t *card, size_t count) {
  size_t indexes[] = {0, 5, count - 1};
  uint8_t out[BLOCK], in[BLOCK];
  for (size_t i = 0; i < 3; i++) {
    _pattern(out, indexes[i]);
    test_assert(hw_block_write(card, indexes[i], out));
    test_assert(memcmp(_card.data[indexes[i]], out, BLOCK) == 0);
  }
  for (size_t i = 0; i < 3; i++) {
    memset(in, 0, sizeof(in));
    test_assert(hw_block_read(card, indexes[i], in));
    _pattern(out, indexes[i]);
    test_assert(memcmp(in, out, BLOCK) == 0);
  }
  test_assert(!hw_block_read(card, count, in));
  test_assert(!hw_block_write(card, count, out));
  test_assert(!(hw_sdcard_status(card) & hw_sdcard_error)); // the caller's mistake, not the card's
  test_assert(hw_block_erase(card, 0));
}

test_main_sys(0) {
  hw_deviceio_t *device = _hw_deviceio_alloc_handle(&_ops, hw_deviceio_spi);
  test_assert(device != NULL);

  // SDHC: addressed by block
  _insert(true, true, false);
  hw_block_t *card = hw_sdcard_init(device);
  test_assert(card != NULL);
  test_assert(hw_block_count(card) == HC_BLOCKS && hw_block_size(card) == BLOCK);
  test_assert(hw_sdcard_status(card) == (hw_sdcard_ready | hw_sdcard_hc));
  _write_read(card, HC_BLOCKS);
  test_assert(_card.slow_start && _card.baud_rate == HW_SDCARD_BAUD_RATE);
  uint8_t block[BLOCK];
  test_assert(hw_block_read(card, 7, block) && _card.address == 7);
  test_assert(!_card.bad_crc && !_card.bad_fill);
  sys_printf("[hw_035] SDHC: %d blocks, read and written by block\n", HC_BLOCKS);

  // Selected by holding the device, from each command's start to its end;
  // deselected for its power-up clocks, at least 74, and a byte after each
  // command; and let go of, deselected, after
  test_assert(_bus.clocks_before >= 10 && _bus.clocks_after > 0 && !_bus.talked_deselected);
  test_assert(!_bus.held && !_selected());
  sys_printf("[hw_035] selected by the lock, deselected for %u power-up bytes\n",
             (unsigned)_bus.clocks_before);

  // Set up otherwise by another driver: set up again for the next command
  static const hw_spi_config_t other_config = {.mode = hw_spi_mode_3, .bits_per_word = 8, .fill = 0x00};
  test_assert(hw_spi_set_config(device, 1000000, &other_config));
  test_assert(hw_block_read(card, 3, block));
  test_assert(_card.baud_rate == HW_SDCARD_BAUD_RATE && _card.fill == 0xFF && !_card.bad_fill);
  hw_block_deinit(card);
  test_assert(!_selected()); // left deselected
  sys_printf("[hw_035] set up again, after another driver\n");

  // An application command which fails, while the caller holds the device:
  // it's still held, by the caller, after
  _insert(true, true, false);
  _card.fail_app = true;
  test_assert(hw_deviceio_lock(device));
  card = hw_sdcard_init(device);
  test_assert(card != NULL && !(hw_sdcard_status(card) & hw_sdcard_ready));
  pthread_t thread;
  test_assert(pthread_create(&thread, NULL, _try_async, device) == 0);
  pthread_join(thread, NULL);
  test_assert(!_async);
  hw_deviceio_unlock(device);
  hw_block_deinit(card);
  sys_printf("[hw_035] a failed application command, while it's held\n");

  // Held by a thread which reads, while another's waiting to: the device's
  // taken before the card, so neither waits for the other
  _insert(true, true, false);
  card = hw_sdcard_init(device);
  test_assert(card != NULL && (hw_sdcard_status(card) & hw_sdcard_ready));
  test_assert(hw_deviceio_lock(device));
  _reader_card = card;
  test_assert(pthread_create(&thread, NULL, _reader, NULL) == 0);
  sys_sleep_ms(20); // waiting for the device
  test_assert(hw_block_read(card, 2, block));
  hw_deviceio_unlock(device);
  pthread_join(thread, NULL);
  test_assert(_reader_ok);
  hw_block_deinit(card);
  sys_printf("[hw_035] read while it's held, and another thread waits\n");

  // SDSC, version 1: addressed by byte
  _insert(true, false, true);
  card = hw_sdcard_init(device);
  test_assert(card != NULL);
  test_assert(hw_block_count(card) == SC_BLOCKS);
  test_assert(hw_sdcard_status(card) == hw_sdcard_ready);
  _write_read(card, SC_BLOCKS);
  test_assert(hw_block_read(card, 7, block) && _card.address == 7 * BLOCK);
  test_assert(!_card.bad_crc && !_card.bad_fill);
  sys_printf("[hw_035] SDSC: %d blocks, read and written by byte\n", SC_BLOCKS);

  // A failure, reported once, and then the recovery
  hw_sdcard_set_callback(card, _on_change, &_callbacks);
  _card.fail_reads = 2;
  test_assert(!hw_block_read(card, 1, block));
  test_assert(_callbacks == 1 && _last == (hw_sdcard_ready | hw_sdcard_error));
  test_assert(!hw_block_read(card, 1, block));
  test_assert(_callbacks == 1);
  test_assert(hw_sdcard_status(card) & hw_sdcard_error);
  test_assert(hw_block_read(card, 1, block));
  test_assert(_callbacks == 2 && _last == hw_sdcard_ready);
  test_assert(hw_sdcard_status(card) == hw_sdcard_ready);
  sys_printf("[hw_035] a failure reported, and the recovery\n");

  // Removed: noticed by hw_poll(), not before it's due, and reported once
  _callbacks = 0;
  _pull();
  hw_poll();
  test_assert(_callbacks == 0 && hw_block_count(card) == SC_BLOCKS);
  _poll();
  test_assert(_callbacks == 1 && _last == hw_sdcard_removed);
  test_assert(hw_sdcard_status(card) == hw_sdcard_removed && hw_block_count(card) == 0);
  test_assert(!hw_block_read(card, 0, block));
  _poll();
  test_assert(_callbacks == 1);

  // Inserted again: initialised from CMD0, and reported once
  _push();
  _poll();
  test_assert(_callbacks == 2 && _last == (hw_sdcard_inserted | hw_sdcard_ready));
  test_assert(hw_sdcard_status(card) == hw_sdcard_ready && hw_block_count(card) == SC_BLOCKS);
  test_assert(hw_block_read(card, 5, block));
  test_assert(_card.slow_start && _card.baud_rate == HW_SDCARD_BAUD_RATE);
  _poll();
  test_assert(_callbacks == 2);
  hw_block_deinit(card);
  sys_printf("[hw_035] removed and inserted again, by hw_poll()\n");

  // No card at first: no blocks, until one's inserted
  _insert(false, true, false);
  card = hw_sdcard_init(device);
  test_assert(card != NULL);
  test_assert(hw_sdcard_status(card) == hw_sdcard_removed && hw_block_count(card) == 0);
  test_assert(!hw_block_read(card, 0, block));
  hw_sdcard_set_callback(card, _on_change, &_callbacks);
  _callbacks = 0;
  _push();
  _poll();
  test_assert(_callbacks == 1 && _last == (hw_sdcard_inserted | hw_sdcard_ready | hw_sdcard_hc));
  test_assert(hw_block_count(card) == HC_BLOCKS && hw_block_read(card, 0, block));
  hw_block_deinit(card);
  sys_printf("[hw_035] no card, then one inserted\n");

  // Not SPI, and not an SD card's handle
  hw_deviceio_t *other = _hw_deviceio_alloc_handle(&_not_spi, hw_deviceio_i2c);
  test_assert(other != NULL);
  test_assert(hw_sdcard_init(other) == NULL);
  hw_deviceio_deinit(other);
  test_assert(hw_sdcard_init(NULL) == NULL);
  test_assert(hw_sdcard_status(NULL) == 0);

  hw_deviceio_deinit(device);
}
