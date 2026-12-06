#include <hardware/address_mapped.h>
#include <hardware/flash.h>
#include <hardware/structs/xip.h>
#include <hardware/sync.h>
#include <pico/multicore.h>
#include <pico/mutex.h>
#include <picofuse/hw.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "../block/private.h"

// Its blocks, which are read and written at once: a multiple of a page, which
// flash programs, and a part of a sector, which it erases, so a filesystem's
// buffers for them are small
#define HW_FLASH_BLOCK_BYTES 512u
static_assert(HW_FLASH_BLOCK_BYTES % FLASH_PAGE_SIZE == 0 &&
                  FLASH_SECTOR_SIZE % HW_FLASH_BLOCK_BYTES == 0,
              "a flash block is whole pages, and a part of a sector");

// How long the other core has to stop for an erase or a write
#define HW_FLASH_LOCKOUT_TIMEOUT_US 1000000u

extern char __flash_binary_end;

typedef struct hw_flash_block_state_t {
  uintptr_t offset_bytes;
  size_t size_bytes;
  size_t erase_size_bytes; // a sector
  size_t block_size_bytes; // HW_FLASH_BLOCK_BYTES
} hw_flash_block_state_t;

typedef struct hw_flash_reservation_t {
  hw_block_t *block;
  uintptr_t offset_bytes;
  size_t size_bytes;
} hw_flash_reservation_t;

static bool __no_inline_not_in_flash_func(_hw_flash_block_read_cb)(
    const hw_block_t *block, void *userdata, size_t index, void *dst);
static bool __no_inline_not_in_flash_func(_hw_flash_block_erase_cb)(
    hw_block_t *block, void *userdata, size_t index);
static bool __no_inline_not_in_flash_func(_hw_flash_block_write_cb)(
    hw_block_t *block, void *userdata, size_t index, const void *src);
static void _hw_flash_block_deinit_cb(hw_block_t *block, void *userdata);

static const hw_block_callbacks_t _hw_flash_block_callbacks = {
    .read = _hw_flash_block_read_cb,
    .erase = _hw_flash_block_erase_cb,
    .write = _hw_flash_block_write_cb,
    .deinit = _hw_flash_block_deinit_cb,
};

// A mutex rather than a critical section: a core waiting for it has its
// interrupts on, so the other core can lock it out to write
static mutex_t _hw_flash_lock;
static hw_flash_reservation_t _hw_flash_reservations[BLOCK_MAX_CAPACITY] = {0};

static bool _hw_flash_block_allocated(const hw_flash_block_state_t *state) {
  return state != NULL && state->size_bytes > 0u &&
         state->erase_size_bytes > 0u && state->block_size_bytes > 0u;
}

static bool _hw_flash_block_valid(const hw_block_t *block,
                                  const hw_flash_block_state_t *state) {
  return _hw_flash_block_allocated(state) && block != NULL &&
         block->userdata == state;
}

static bool _hw_flash_block_index_valid(const hw_block_t *block,
                                        const hw_flash_block_state_t *state,
                                        size_t index) {
  return _hw_flash_block_valid(block, state) &&
         index < state->size_bytes / state->block_size_bytes;
}

static bool _hw_flash_block_bounds(uintptr_t *free_start,
                                   uintptr_t *flash_end) {
  uintptr_t image_end = (uintptr_t)&__flash_binary_end;
  if (image_end < XIP_BASE) {
    return false;
  }

  uintptr_t used_bytes = image_end - XIP_BASE;
  uintptr_t free_offset =
      (used_bytes + FLASH_SECTOR_SIZE - 1u) & ~(FLASH_SECTOR_SIZE - 1u);
  if (free_offset >= PICO_FLASH_SIZE_BYTES) {
    return false;
  }

  *free_start = free_offset;
  *flash_end = PICO_FLASH_SIZE_BYTES;
  return true;
}

void _hw_flash_memory_get_usage(size_t *total_bytes, size_t *used_bytes,
                                size_t *reserved_bytes, size_t *free_bytes) {
  uintptr_t image_end = (uintptr_t)&__flash_binary_end;
  size_t used = image_end >= XIP_BASE ? (size_t)(image_end - XIP_BASE) : 0u;
  size_t aligned_used =
      (used + FLASH_SECTOR_SIZE - 1u) & ~(size_t)(FLASH_SECTOR_SIZE - 1u);
  size_t reserved = 0u;

  mutex_enter_blocking(&_hw_flash_lock);
  for (size_t i = 0; i < BLOCK_MAX_CAPACITY; i++) {
    reserved += _hw_flash_reservations[i].size_bytes;
  }
  mutex_exit(&_hw_flash_lock);

  if (total_bytes != NULL) {
    *total_bytes = PICO_FLASH_SIZE_BYTES;
  }
  if (used_bytes != NULL) {
    *used_bytes = used;
  }
  if (reserved_bytes != NULL) {
    *reserved_bytes = reserved;
  }
  if (free_bytes != NULL) {
    *free_bytes = aligned_used <= PICO_FLASH_SIZE_BYTES &&
                          reserved <= PICO_FLASH_SIZE_BYTES - aligned_used
                      ? PICO_FLASH_SIZE_BYTES - aligned_used - reserved
                      : 0u;
  }
}

static size_t _hw_flash_block_max_free(uintptr_t free_start,
                                       uintptr_t flash_end) {
  size_t maximum = 0;
  for (size_t i = 0; i <= BLOCK_MAX_CAPACITY; i++) {
    uintptr_t upper = i == BLOCK_MAX_CAPACITY
                          ? flash_end
                          : _hw_flash_reservations[i].offset_bytes;
    if (i < BLOCK_MAX_CAPACITY && _hw_flash_reservations[i].block == NULL) {
      continue;
    }

    uintptr_t lower = free_start;
    for (size_t j = 0; j < BLOCK_MAX_CAPACITY; j++) {
      const hw_flash_reservation_t *reservation = &_hw_flash_reservations[j];
      uintptr_t reservation_end =
          reservation->offset_bytes + reservation->size_bytes;
      if (reservation->block != NULL && reservation_end <= upper &&
          reservation_end > lower) {
        lower = reservation_end;
      }
    }
    if (upper > lower && upper - lower > maximum) {
      maximum = upper - lower;
    }
  }
  return maximum - maximum % FLASH_SECTOR_SIZE;
}

static bool _hw_flash_block_find_region(uintptr_t free_start,
                                        uintptr_t flash_end, size_t size,
                                        uintptr_t *offset) {
  uintptr_t end = flash_end;
  while (end >= free_start && size <= end - free_start) {
    uintptr_t start = end - size;
    uintptr_t next_end = 0;
    for (size_t i = 0; i < BLOCK_MAX_CAPACITY; i++) {
      const hw_flash_reservation_t *reservation = &_hw_flash_reservations[i];
      uintptr_t reservation_end =
          reservation->offset_bytes + reservation->size_bytes;
      if (reservation->block != NULL && start < reservation_end &&
          reservation->offset_bytes < end &&
          reservation->offset_bytes > next_end) {
        next_end = reservation->offset_bytes;
      }
    }
    if (next_end == 0) {
      *offset = start;
      return true;
    }
    end = next_end;
  }
  return false;
}

void _hw_flash_module_init(void) {
  if (!mutex_is_initialized(&_hw_flash_lock)) {
    mutex_init(&_hw_flash_lock);
  }
}

void _hw_flash_module_exit(void) {}

hw_block_t *hw_block_init_flash(size_t size_bytes) {
  size_t aligned_size = size_bytes - size_bytes % FLASH_SECTOR_SIZE;
  if (aligned_size == 0u) {
    return NULL;
  }

  mutex_enter_blocking(&_hw_flash_lock);
  uintptr_t free_start = 0;
  uintptr_t flash_end = 0;
  uintptr_t offset = 0;
  if (!_hw_flash_block_bounds(&free_start, &flash_end) ||
      !_hw_flash_block_find_region(free_start, flash_end, aligned_size,
                                   &offset)) {
    mutex_exit(&_hw_flash_lock);
    return NULL;
  }

  size_t reservation_index = BLOCK_MAX_CAPACITY;
  for (size_t i = 0; i < BLOCK_MAX_CAPACITY; i++) {
    if (_hw_flash_reservations[i].block == NULL) {
      reservation_index = i;
      break;
    }
  }
  if (reservation_index == BLOCK_MAX_CAPACITY) {
    mutex_exit(&_hw_flash_lock);
    return NULL;
  }

  hw_block_t *block = _hw_block_alloc_handle(&_hw_flash_block_callbacks, NULL,
                                             aligned_size / HW_FLASH_BLOCK_BYTES,
                                             HW_FLASH_BLOCK_BYTES);
  hw_flash_block_state_t *state = _hw_block_context(block);
  static_assert(sizeof(*state) <= BLOCK_CONTEXT_SIZE,
                "flash block state exceeds BLOCK_CONTEXT_SIZE");
  if (state == NULL) {
    mutex_exit(&_hw_flash_lock);
    return NULL;
  }
  _hw_block_set_erase_size(block, FLASH_SECTOR_SIZE); // a multiple, as asserted

  *state = (hw_flash_block_state_t){
      .offset_bytes = offset,
      .size_bytes = aligned_size,
      .erase_size_bytes = FLASH_SECTOR_SIZE,
      .block_size_bytes = HW_FLASH_BLOCK_BYTES,
  };
  block->userdata = state;
  _hw_flash_reservations[reservation_index] = (hw_flash_reservation_t){
      .block = block, .offset_bytes = offset, .size_bytes = aligned_size};
  mutex_exit(&_hw_flash_lock);
  return block;
}

size_t hw_block_flash_get_capacity(void) {
  mutex_enter_blocking(&_hw_flash_lock);
  uintptr_t free_start = 0;
  uintptr_t flash_end = 0;
  size_t capacity = _hw_flash_block_bounds(&free_start, &flash_end)
                        ? _hw_flash_block_max_free(free_start, flash_end)
                        : 0u;
  mutex_exit(&_hw_flash_lock);
  return capacity;
}

static bool __no_inline_not_in_flash_func(_hw_flash_block_read_cb)(
    const hw_block_t *block, void *userdata, size_t index, void *dst) {
  const hw_flash_block_state_t *state = userdata;
  mutex_enter_blocking(&_hw_flash_lock);
  if (dst == NULL || !_hw_flash_block_index_valid(block, state, index)) {
    mutex_exit(&_hw_flash_lock);
    return false;
  }

  uintptr_t offset = state->offset_bytes + index * state->block_size_bytes;
  memcpy(dst, (const void *)(XIP_BASE + offset), state->block_size_bytes);
  mutex_exit(&_hw_flash_lock);
  return true;
}

// The other core, stopped in RAM by an interrupt from the SDK's multicore
// lockout, if it's running, while flash is erased or written, with this core's
// interrupts off: from either core, which sys_init() and core 1's thread loop
// make lockout victims. False if it doesn't stop in time.
static bool _hw_flash_lockout_start(void) {
  return multicore_lockout_start_timeout_us(HW_FLASH_LOCKOUT_TIMEOUT_US);
}

static void _hw_flash_lockout_end(void) {
  multicore_lockout_end_blocking();
}

// An XIP stream, such as a display's from its framebuffer in PSRAM, which
// shares flash's bus, left to finish, and its FIFO emptied, before flash is
// erased or written, as one still reading then hangs the chip. With this core's
// interrupts off and the other core stopped, no other starts.
static void __no_inline_not_in_flash_func(_hw_flash_stream_wait)(void) {
  while (xip_ctrl_hw->stream_ctr != 0u || !(xip_ctrl_hw->stat & XIP_STAT_FIFO_EMPTY_BITS)) {
    tight_loop_contents();
  }
}

static bool __no_inline_not_in_flash_func(_hw_flash_block_erase_cb)(
    hw_block_t *block, void *userdata, size_t index) {
  const hw_flash_block_state_t *state = userdata;
  mutex_enter_blocking(&_hw_flash_lock);
  if (!_hw_flash_block_index_valid(block, state, index) ||
      (index * state->block_size_bytes) % state->erase_size_bytes != 0u) {
    mutex_exit(&_hw_flash_lock);
    return false;
  }

  uintptr_t offset = state->offset_bytes + index * state->block_size_bytes;
  if (!_hw_flash_lockout_start()) {
    mutex_exit(&_hw_flash_lock);
    return false;
  }
  uint32_t irq_state = save_and_disable_interrupts();
  _hw_flash_stream_wait();
  flash_range_erase((uint32_t)offset, state->erase_size_bytes);
  restore_interrupts(irq_state);
  _hw_flash_lockout_end();
  mutex_exit(&_hw_flash_lock);
  return true;
}

static bool __no_inline_not_in_flash_func(_hw_flash_block_write_cb)(
    hw_block_t *block, void *userdata, size_t index, const void *src) {
  const hw_flash_block_state_t *state = userdata;
  mutex_enter_blocking(&_hw_flash_lock);
  if (src == NULL || !_hw_flash_block_index_valid(block, state, index)) {
    mutex_exit(&_hw_flash_lock);
    return false;
  }

  uintptr_t offset = state->offset_bytes + index * state->block_size_bytes;
  if (!_hw_flash_lockout_start()) {
    mutex_exit(&_hw_flash_lock);
    return false;
  }
  uint32_t irq_state = save_and_disable_interrupts();
  _hw_flash_stream_wait();
  flash_range_program((uint32_t)offset, src, state->block_size_bytes);
  restore_interrupts(irq_state);
  _hw_flash_lockout_end();
  mutex_exit(&_hw_flash_lock);
  return true;
}

static void _hw_flash_block_deinit_cb(hw_block_t *block, void *userdata) {
  hw_flash_block_state_t *state = userdata;
  mutex_enter_blocking(&_hw_flash_lock);
  if (_hw_flash_block_valid(block, state)) {
    for (size_t i = 0; i < BLOCK_MAX_CAPACITY; i++) {
      if (_hw_flash_reservations[i].block == block) {
        _hw_flash_reservations[i] = (hw_flash_reservation_t){0};
        break;
      }
    }
    memset(state, 0, sizeof(*state));
  }
  mutex_exit(&_hw_flash_lock);
}