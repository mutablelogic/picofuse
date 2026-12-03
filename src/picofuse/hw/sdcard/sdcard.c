#include "../block/private.h"
#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <string.h>

// An SD card in SPI mode, after the SD Physical Layer Simplified Specification
// (part 1, chapter 7). Each command is a frame of six bytes, answered after a
// byte or more by R1, whose top bit is clear; some add four bytes (R3, R7), and
// reads add a data block, which starts with a token. Chip select stays low
// from the command to the end of its response, data and busy wait.

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

#define SD_BLOCK_SIZE 512u
#define SD_INIT_BAUD_RATE 400000u

#define SD_CMD0 0   // GO_IDLE_STATE
#define SD_CMD8 8   // SEND_IF_COND
#define SD_CMD9 9   // SEND_CSD
#define SD_CMD13 13 // SEND_STATUS
#define SD_CMD16 16 // SET_BLOCKLEN
#define SD_CMD17 17 // READ_SINGLE_BLOCK
#define SD_CMD24 24 // WRITE_BLOCK
#define SD_CMD55 55 // APP_CMD
#define SD_CMD58 58 // READ_OCR
#define SD_ACMD41 41 // SD_SEND_OP_COND

#define SD_R1_IDLE 0x01u
#define SD_OCR_POWERED 0x80u // in the OCR's first byte: initialised
#define SD_R1_ILLEGAL 0x04u
#define SD_TOKEN_START 0xFEu
#define SD_DATA_ACCEPTED 0x05u

#define SD_CMD8_ARG 0x1AAu        // 2.7-3.6 V, and a pattern echoed back
#define SD_ACMD41_HCS (1u << 30) // the host supports SDHC/SDXC
#define SD_OCR_CCS 0x40u          // in the OCR's first byte: SDHC/SDXC

#define SD_RESPONSE_BYTES 10u    // NCR: at most 8 bytes before R1
#define SD_INIT_TIMEOUT_MS 1000u // ACMD41, until the card's ready
#define SD_READ_TIMEOUT_MS 200u  // for a data token: 100 ms, at most
#define SD_BUSY_TIMEOUT_MS 500u  // a write's busy, at most 250 ms (SDXC 500)

///////////////////////////////////////////////////////////////////////////////
// TYPES

typedef struct {
  hw_deviceio_t *deviceio;
  hw_sdcard_callback_t callback;
  const void *userdata;
  sys_mutex_t *lock;
  uint32_t baud;      // its SPI speed, set as each command begins
  uint32_t polled_ms; // when hw_poll() last checked it
  bool begun;         // a command's begun: the device's held, which selects the card
  uint8_t status;     // hw_sdcard_status_t
} _hw_sdcard_t;

_Static_assert(sizeof(_hw_sdcard_t) <= BLOCK_CONTEXT_SIZE,
               "_hw_sdcard_t too large for hw_block_t's embedded context");

///////////////////////////////////////////////////////////////////////////////
// FORWARD DECLARATIONS

static bool _hw_sdcard_read(const hw_block_t *block, void *userdata, size_t index, void *dst);
static bool _hw_sdcard_erase(hw_block_t *block, void *userdata, size_t index);
static bool _hw_sdcard_write(hw_block_t *block, void *userdata, size_t index, const void *src);
static void _hw_sdcard_deinit(hw_block_t *block, void *userdata);
static void _hw_sdcard_poll(hw_block_t *block, void *userdata);
static bool _hw_sdcard_hold(hw_block_t *block, void *userdata);
static void _hw_sdcard_release(hw_block_t *block, void *userdata);

static const hw_block_callbacks_t _hw_sdcard_callbacks = {
    .read = _hw_sdcard_read,
    .erase = _hw_sdcard_erase,
    .write = _hw_sdcard_write,
    .deinit = _hw_sdcard_deinit,
    .poll = _hw_sdcard_poll,
    .hold = _hw_sdcard_hold,
    .release = _hw_sdcard_release,
};

// SPI mode 0, sending 0xFF while reading, which keeps the card's data input
// high
static const hw_spi_config_t _hw_sdcard_spi = {
    .cs_active_low = true, .mode = hw_spi_mode_0, .bits_per_word = 8, .fill = 0xFF};

// The same, but with chip select active high: so, while the device's held,
// which asserts it, it's high, deselecting the card, for clocks it wants
// deselected
static const hw_spi_config_t _hw_sdcard_spi_deselected = {
    .cs_active_low = false, .mode = hw_spi_mode_0, .bits_per_word = 8, .fill = 0xFF};

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS - BUS

// The card's context, or NULL unless the block is an SD card
static _hw_sdcard_t *_hw_sdcard_context(const hw_block_t *block) {
  _hw_sdcard_t *sd = _hw_block_context(block);
  return sd != NULL && block->callbacks == &_hw_sdcard_callbacks ? sd : NULL;
}

// Selects or deselects the card, while a command's begun, by the polarity of
// the SPI device's chip select, which holding it asserts
static bool _hw_sdcard_select(_hw_sdcard_t *sd, bool selected) {
  return hw_spi_set_config(sd->deviceio, sd->baud,
                           selected ? &_hw_sdcard_spi : &_hw_sdcard_spi_deselected);
}

static bool _hw_sdcard_rx(_hw_sdcard_t *sd, void *data, size_t n) {
  return hw_deviceio_xfr(sd->deviceio, data, 0, n, 0) == n;
}

// A write only reads from the buffer, so it can be const
static bool _hw_sdcard_tx(_hw_sdcard_t *sd, const void *data, size_t n) {
  return hw_deviceio_xfr(sd->deviceio, (void *)data, n, 0, 0) == n;
}

// A byte from the card, or 0xFF (its idle) if the transfer fails
static uint8_t _hw_sdcard_byte(_hw_sdcard_t *sd) {
  uint8_t byte = 0xFF;
  return _hw_sdcard_rx(sd, &byte, 1) ? byte : 0xFF;
}

// Waits for the card to stop being busy, which it shows by sending 0xFF
static bool _hw_sdcard_wait_ready(_hw_sdcard_t *sd, uint32_t timeout_ms) {
  uint64_t start = sys_timestamp_ms();
  do {
    if (_hw_sdcard_byte(sd) == 0xFF) {
      return true;
    }
  } while (sys_timestamp_ms() - start < timeout_ms);
  return false;
}

// Starts a command: the SPI device held, so no one else's transfers come
// between its own, which selects the card; and set up for the card, as
// another driver on it may have set it up otherwise. If it can't be, the
// command isn't sent.
static void _hw_sdcard_begin(_hw_sdcard_t *sd) {
  sd->begun = hw_deviceio_lock(sd->deviceio);
  if (sd->begun && !_hw_sdcard_select(sd, true)) {
    hw_deviceio_unlock(sd->deviceio);
    sd->begun = false;
  }
}

// Ends a command which began: the card deselected, then a byte, so it lets
// go of MISO; set up as it was, which selects it again for a moment, without
// clocks; and the SPI device let go, which deselects it
static void _hw_sdcard_end(_hw_sdcard_t *sd) {
  if (sd->begun) {
    sd->begun = false;
    _hw_sdcard_select(sd, false);
    _hw_sdcard_byte(sd);
    _hw_sdcard_select(sd, true);
    hw_deviceio_unlock(sd->deviceio);
  }
}

// CRC7 of a command's first five bytes, shifted, with the end bit
static uint8_t _hw_sdcard_crc7(const uint8_t *data, size_t n) {
  uint8_t crc = 0;
  for (size_t i = 0; i < n; i++) {
    uint8_t byte = data[i];
    for (int bit = 0; bit < 8; bit++) {
      crc <<= 1;
      if (((byte << bit) ^ crc) & 0x80) {
        crc ^= 0x09;
      }
    }
  }
  return (uint8_t)((crc << 1) | 1);
}

// Sends a command, with the card selected, and returns its R1, or 0xFF if
// there's none
static uint8_t _hw_sdcard_command(_hw_sdcard_t *sd, uint8_t cmd, uint32_t arg) {
  if (!sd->begun) {
    return 0xFF;
  }
  if (cmd != SD_CMD0 && !_hw_sdcard_wait_ready(sd, SD_BUSY_TIMEOUT_MS)) {
    return 0xFF;
  }
  uint8_t frame[6] = {(uint8_t)(0x40 | cmd), (uint8_t)(arg >> 24), (uint8_t)(arg >> 16),
                      (uint8_t)(arg >> 8), (uint8_t)arg, 0};
  frame[5] = _hw_sdcard_crc7(frame, 5);
  if (!_hw_sdcard_tx(sd, frame, sizeof(frame))) {
    return 0xFF;
  }
  for (unsigned i = 0; i < SD_RESPONSE_BYTES; i++) {
    uint8_t r1 = _hw_sdcard_byte(sd);
    if ((r1 & 0x80) == 0) {
      return r1;
    }
  }
  return 0xFF;
}

// An application command: CMD55, then the command, each a command of its own,
// begun by the caller, which ends the last
static uint8_t _hw_sdcard_acommand(_hw_sdcard_t *sd, uint8_t cmd, uint32_t arg) {
  uint8_t r1 = _hw_sdcard_command(sd, SD_CMD55, 0);
  if (r1 > SD_R1_IDLE) {
    return r1;
  }
  _hw_sdcard_end(sd);
  _hw_sdcard_begin(sd);
  return _hw_sdcard_command(sd, cmd, arg);
}

// A data block, after its start token, and its CRC, which isn't checked
static bool _hw_sdcard_read_data(_hw_sdcard_t *sd, void *data, size_t n) {
  uint64_t start = sys_timestamp_ms();
  uint8_t token;
  while ((token = _hw_sdcard_byte(sd)) == 0xFF) {
    if (sys_timestamp_ms() - start >= SD_READ_TIMEOUT_MS) {
      return false;
    }
  }
  uint8_t crc[2];
  return token == SD_TOKEN_START && _hw_sdcard_rx(sd, data, n) && _hw_sdcard_rx(sd, crc, 2);
}

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS - CARD

// The number of blocks the CSD says the card has, or 0
static size_t _hw_sdcard_csd_blocks(const uint8_t csd[16]) {
  switch (csd[0] >> 6) {
  case 0: { // CSD 1.0: SDSC
    uint32_t read_bl_len = csd[5] & 0x0F;
    uint32_t c_size = ((uint32_t)(csd[6] & 0x03) << 10) | ((uint32_t)csd[7] << 2) | (csd[8] >> 6);
    uint32_t c_size_mult = ((uint32_t)(csd[9] & 0x03) << 1) | (csd[10] >> 7);
    if (read_bl_len < 9 || read_bl_len > 11) {
      return 0;
    }
    return (size_t)(c_size + 1) << (c_size_mult + 2 + read_bl_len - 9);
  }
  case 1: { // CSD 2.0: SDHC and SDXC, in units of 512 KB
    uint32_t c_size = ((uint32_t)(csd[7] & 0x3F) << 16) | ((uint32_t)csd[8] << 8) | csd[9];
    return (size_t)(c_size + 1) * 1024u;
  }
  default:
    return 0;
  }
}

// Initialises the card, slowly, then speeds it up: its number of blocks, and
// whether it's SDHC/SDXC, or false if it doesn't respond as an SD card, with
// *none set if nothing answers at all
static bool _hw_sdcard_start(_hw_sdcard_t *sd, size_t *count, bool *hc, bool *none) {
  *none = false;
  sd->baud = SD_INIT_BAUD_RATE;

  // At least 74 clocks, deselected, with MOSI high
  uint8_t ones[10];
  memset(ones, 0xFF, sizeof(ones));
  _hw_sdcard_begin(sd);
  if (!sd->begun) {
    return false;
  }
  _hw_sdcard_select(sd, false);
  _hw_sdcard_tx(sd, ones, sizeof(ones));
  _hw_sdcard_end(sd);

  // Into SPI mode, idle
  uint8_t r1 = 0xFF;
  for (int i = 0; i < 10 && r1 != SD_R1_IDLE; i++) {
    _hw_sdcard_begin(sd);
    r1 = _hw_sdcard_command(sd, SD_CMD0, 0);
    _hw_sdcard_end(sd);
  }
  if (r1 != SD_R1_IDLE) {
    *none = true;
    return false;
  }

  // Version 2 cards echo CMD8; version 1 cards don't know it
  bool v2 = false;
  uint8_t r7[4];
  _hw_sdcard_begin(sd);
  r1 = _hw_sdcard_command(sd, SD_CMD8, SD_CMD8_ARG);
  if (r1 == SD_R1_IDLE && _hw_sdcard_rx(sd, r7, sizeof(r7))) {
    v2 = (r7[2] & 0x0F) == 0x01 && r7[3] == (SD_CMD8_ARG & 0xFF);
    if (!v2) {
      _hw_sdcard_end(sd);
      sys_debugf("sdcard", "CMD8 echoed %02x%02x: wrong voltage", r7[2], r7[3]);
      return false;
    }
  } else if (!(r1 & SD_R1_ILLEGAL)) {
    _hw_sdcard_end(sd);
    sys_debugf("sdcard", "CMD8 returned 0x%02x", r1);
    return false;
  }
  _hw_sdcard_end(sd);

  // Until it's done initialising
  uint64_t start = sys_timestamp_ms();
  do {
    _hw_sdcard_begin(sd);
    r1 = _hw_sdcard_acommand(sd, SD_ACMD41, v2 ? SD_ACMD41_HCS : 0);
    _hw_sdcard_end(sd);
  } while (r1 == SD_R1_IDLE && sys_timestamp_ms() - start < SD_INIT_TIMEOUT_MS);
  if (r1 != 0) {
    sys_debugf("sdcard", "ACMD41 returned 0x%02x: not an SD card, or not ready", r1);
    return false;
  }

  // SDHC/SDXC, from the OCR, or else 512-byte blocks
  *hc = false;
  if (v2) {
    uint8_t ocr[4];
    _hw_sdcard_begin(sd);
    r1 = _hw_sdcard_command(sd, SD_CMD58, 0);
    bool ok = r1 == 0 && _hw_sdcard_rx(sd, ocr, sizeof(ocr));
    _hw_sdcard_end(sd);
    if (!ok) {
      return false;
    }
    *hc = (ocr[0] & SD_OCR_CCS) != 0;
  }
  if (!*hc) {
    _hw_sdcard_begin(sd);
    r1 = _hw_sdcard_command(sd, SD_CMD16, SD_BLOCK_SIZE);
    _hw_sdcard_end(sd);
    if (r1 != 0) {
      return false;
    }
  }

  // Its size
  uint8_t csd[16];
  _hw_sdcard_begin(sd);
  r1 = _hw_sdcard_command(sd, SD_CMD9, 0);
  bool ok = r1 == 0 && _hw_sdcard_read_data(sd, csd, sizeof(csd));
  _hw_sdcard_end(sd);
  *count = ok ? _hw_sdcard_csd_blocks(csd) : 0;
  if (*count == 0) {
    sys_debugf("sdcard", "can't read its size");
    return false;
  }

  sd->baud = HW_SDCARD_BAUD_RATE;
  return true;
}

// Initialises a card, if there is one, with the lock held: its blocks and
// state, with no blocks unless it's ready
static void _hw_sdcard_insert(hw_block_t *block, _hw_sdcard_t *sd) {
  size_t count = 0;
  bool hc = false, none = false;
  if (_hw_sdcard_start(sd, &count, &hc, &none)) {
    __atomic_add_fetch(&block->generation, 1u, __ATOMIC_RELAXED); // perhaps another card
    __atomic_store_n(&block->count, count, __ATOMIC_RELAXED);
    sd->status = hw_sdcard_ready | (hc ? hw_sdcard_hc : 0);
  } else {
    __atomic_store_n(&block->count, (size_t)0, __ATOMIC_RELAXED);
    sd->status = none ? hw_sdcard_removed : hw_sdcard_error;
  }
}

// Whether a card that's ready still answers, with the lock held: its OCR, with
// its powered-up bit, which neither a missing card's MISO, high or low, gives
static bool _hw_sdcard_answers(_hw_sdcard_t *sd) {
  uint8_t ocr[4];
  _hw_sdcard_begin(sd);
  bool ok = _hw_sdcard_command(sd, SD_CMD58, 0) == 0 && _hw_sdcard_rx(sd, ocr, sizeof(ocr)) &&
            (ocr[0] & SD_OCR_POWERED);
  _hw_sdcard_end(sd);
  return ok;
}

// Before a read or write, with the lock held: whether there's a card to use
static bool _hw_sdcard_ready(const _hw_sdcard_t *sd) {
  return (sd->status & hw_sdcard_ready) != 0;
}

// After a read or write, with the lock held: its state, with the error flag
// from whether it succeeded if it reached the card (not out of range), and
// whether that's changed
static bool _hw_sdcard_after(_hw_sdcard_t *sd, uint8_t before, bool tried, bool ok) {
  if (tried && (sd->status & hw_sdcard_ready)) {
    sd->status = ok ? (uint8_t)(sd->status & ~hw_sdcard_error)
                    : (uint8_t)(sd->status | hw_sdcard_error);
  }
  return sd->status != before;
}

// After a read or write: its state for the callback, taken with the lock held,
// and the "inserted" flag cleared, as it's only reported once
typedef struct {
  bool changed;
  uint8_t status;
  hw_sdcard_callback_t callback;
  const void *userdata;
} _hw_sdcard_change_t;

static _hw_sdcard_change_t _hw_sdcard_change(_hw_sdcard_t *sd, uint8_t before, bool tried,
                                             bool ok) {
  _hw_sdcard_change_t change = {.changed = _hw_sdcard_after(sd, before, tried, ok),
                                .status = sd->status,
                                .callback = sd->callback,
                                .userdata = sd->userdata};
  sd->status &= (uint8_t)~hw_sdcard_inserted;
  return change;
}

// Tells the callback, once the lock's released, so it can use the card
static void _hw_sdcard_notify(const hw_block_t *block, const _hw_sdcard_change_t *change) {
  if (change->changed && change->callback != NULL) {
    change->callback((hw_block_t *)block, (hw_sdcard_status_t)change->status, change->userdata);
  }
}

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS - BLOCK DEVICE

// Takes the card for a read or write: the SPI device first, then the card's
// mutex, always in that order, so a thread which holds the device already
// (hw_deviceio_lock()) can use the card while another waits for it
static bool _hw_sdcard_take(_hw_sdcard_t *sd) {
  if (sd == NULL || !hw_deviceio_lock(sd->deviceio)) {
    return false;
  }
  if (!sys_mutex_lock(sd->lock)) {
    hw_deviceio_unlock(sd->deviceio);
    return false;
  }
  return true;
}

static void _hw_sdcard_give(_hw_sdcard_t *sd) {
  sys_mutex_unlock(sd->lock);
  hw_deviceio_unlock(sd->deviceio);
}

static bool _hw_sdcard_read(const hw_block_t *block, void *userdata, size_t index, void *dst) {
  (void)userdata;
  _hw_sdcard_t *sd = _hw_sdcard_context(block);
  if (!_hw_sdcard_take(sd)) {
    return false;
  }
  const hw_block_t *card = block;
  uint8_t before = sd->status;
  bool tried = _hw_sdcard_ready(sd) && index < card->count;
  bool ok = tried;
  if (ok) {
    uint32_t address = (sd->status & hw_sdcard_hc) ? (uint32_t)index : (uint32_t)(index * SD_BLOCK_SIZE);
    _hw_sdcard_begin(sd);
    ok = _hw_sdcard_command(sd, SD_CMD17, address) == 0 &&
         _hw_sdcard_read_data(sd, dst, SD_BLOCK_SIZE);
    _hw_sdcard_end(sd);
  }
  _hw_sdcard_change_t change = _hw_sdcard_change(sd, before, tried, ok);
  _hw_sdcard_give(sd);
  _hw_sdcard_notify(card, &change);
  return ok;
}

static bool _hw_sdcard_write(hw_block_t *block, void *userdata, size_t index, const void *src) {
  (void)userdata;
  _hw_sdcard_t *sd = _hw_sdcard_context(block);
  if (!_hw_sdcard_take(sd)) {
    return false;
  }
  uint8_t before = sd->status;
  bool tried = _hw_sdcard_ready(sd) && index < block->count;
  bool ok = tried;
  if (ok) {
    uint32_t address = (sd->status & hw_sdcard_hc) ? (uint32_t)index : (uint32_t)(index * SD_BLOCK_SIZE);
    static const uint8_t start[2] = {0xFF, SD_TOKEN_START};
    static const uint8_t crc[2] = {0xFF, 0xFF};
    _hw_sdcard_begin(sd);
    ok = _hw_sdcard_command(sd, SD_CMD24, address) == 0 && _hw_sdcard_tx(sd, start, 2) &&
         _hw_sdcard_tx(sd, src, SD_BLOCK_SIZE) && _hw_sdcard_tx(sd, crc, 2) &&
         (_hw_sdcard_byte(sd) & 0x1F) == SD_DATA_ACCEPTED &&
         _hw_sdcard_wait_ready(sd, SD_BUSY_TIMEOUT_MS);
    _hw_sdcard_end(sd);

    // Accepted isn't written: the card's status says whether it was
    if (ok) {
      _hw_sdcard_begin(sd);
      ok = _hw_sdcard_command(sd, SD_CMD13, 0) == 0 && _hw_sdcard_byte(sd) == 0;
      _hw_sdcard_end(sd);
    }
  }
  _hw_sdcard_change_t change = _hw_sdcard_change(sd, before, tried, ok);
  _hw_sdcard_give(sd);
  _hw_sdcard_notify(block, &change);
  return ok;
}

static bool _hw_sdcard_erase(hw_block_t *block, void *userdata, size_t index) {
  (void)userdata;
  return _hw_sdcard_context(block) != NULL && index < hw_block_count(block);
}

static void _hw_sdcard_deinit(hw_block_t *block, void *userdata) {
  (void)userdata;
  _hw_sdcard_t *sd = _hw_sdcard_context(block);
  if (sd == NULL) {
    return;
  }
  // The card's deselected already: each command ends with the SPI device set
  // up as usual, and let go of
  sys_mutex_deinit(sd->lock);
  sd->lock = NULL;
}

// Its SPI device, which polling takes before it changes the card: so the card
// stays the same until it's released, as the device's lock is re-entrant
static bool _hw_sdcard_hold(hw_block_t *block, void *userdata) {
  (void)userdata;
  _hw_sdcard_t *sd = _hw_sdcard_context(block);
  return sd != NULL && hw_deviceio_lock(sd->deviceio);
}

static void _hw_sdcard_release(hw_block_t *block, void *userdata) {
  (void)userdata;
  _hw_sdcard_t *sd = _hw_sdcard_context(block);
  if (sd != NULL) {
    hw_deviceio_unlock(sd->deviceio);
  }
}

// From hw_poll(): every HW_SDCARD_POLL_MS, whether a card that's ready still
// answers, and otherwise whether one's been inserted. A card that's being
// read or written is left to that. The SPI device's taken before the card's
// mutex, as by reads and writes.
static void _hw_sdcard_poll(hw_block_t *block, void *userdata) {
  (void)userdata;
  _hw_sdcard_t *sd = _hw_sdcard_context(block);
  sys_mutex_t *lock = sd != NULL ? __atomic_load_n(&sd->lock, __ATOMIC_ACQUIRE) : NULL;
  if (lock == NULL) {
    return; // not initialised yet
  }
  uint32_t now = (uint32_t)sys_timestamp_ms();
  if (now - __atomic_load_n(&sd->polled_ms, __ATOMIC_RELAXED) < HW_SDCARD_POLL_MS ||
      !hw_deviceio_lock(sd->deviceio)) {
    return;
  }
  if (!sys_mutex_trylock(lock)) {
    hw_deviceio_unlock(sd->deviceio);
    return; // in use, which shows the card's there
  }
  __atomic_store_n(&sd->polled_ms, now, __ATOMIC_RELAXED);
  uint8_t before = sd->status;
  if (!_hw_sdcard_ready(sd)) {
    _hw_sdcard_insert(block, sd);
    if (sd->status & hw_sdcard_ready) {
      sd->status |= hw_sdcard_inserted;
    }
  } else if (!_hw_sdcard_answers(sd)) {
    __atomic_store_n(&block->count, (size_t)0, __ATOMIC_RELAXED);
    sd->status = hw_sdcard_removed;
  }
  _hw_sdcard_change_t change = _hw_sdcard_change(sd, before, false, true);
  _hw_sdcard_give(sd);
  _hw_sdcard_notify(block, &change);
}

///////////////////////////////////////////////////////////////////////////////
// PUBLIC METHODS

hw_block_t *hw_sdcard_init(hw_deviceio_t *deviceio) {
  if (deviceio == NULL) {
    return NULL;
  }
  if (!hw_spi_set_config(deviceio, SD_INIT_BAUD_RATE, &_hw_sdcard_spi)) {
    sys_debugf("sdcard", "the device can't be configured: not SPI?");
    return NULL;
  }
  sys_mutex_t *lock = sys_mutex_init();
  if (lock == NULL) {
    return NULL;
  }
  hw_block_t *block = _hw_block_alloc_handle(&_hw_sdcard_callbacks, NULL, 0, SD_BLOCK_SIZE);
  if (block == NULL) {
    sys_mutex_deinit(lock);
    return NULL;
  }

  // The card, if there is one, then its context, which hw_poll() leaves alone
  // until its lock's published, last
  _hw_sdcard_t sd = {.deviceio = deviceio};
  _hw_sdcard_insert(block, &sd);
  sd.polled_ms = (uint32_t)sys_timestamp_ms();
  _hw_sdcard_t *context = _hw_block_context(block);
  memcpy(context, &sd, sizeof(sd));
  __atomic_store_n(&context->lock, lock, __ATOMIC_RELEASE);
  return block;
}

void hw_sdcard_set_callback(hw_block_t *sdcard, hw_sdcard_callback_t callback,
                            const void *userdata) {
  _hw_sdcard_t *sd = _hw_sdcard_context(sdcard);
  if (sd == NULL || !sys_mutex_lock(sd->lock)) {
    return;
  }
  sd->callback = callback;
  sd->userdata = userdata;
  sys_mutex_unlock(sd->lock);
}

hw_sdcard_status_t hw_sdcard_status(const hw_block_t *sdcard) {
  _hw_sdcard_t *sd = _hw_sdcard_context(sdcard);
  if (sd == NULL || !sys_mutex_lock(sd->lock)) {
    return 0;
  }
  hw_sdcard_status_t status = (hw_sdcard_status_t)sd->status;
  sys_mutex_unlock(sd->lock);
  return status;
}
