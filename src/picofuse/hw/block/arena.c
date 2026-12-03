#include <picofuse/hw.h>
#include <picofuse/sys.h>

#include "private.h"
#include <string.h>

// A block device in memory: its blocks one after another, from an arena, or
// the heap

typedef struct {
  sys_mem_arena_t *arena; // or NULL, for the heap
  uint8_t *data;
} _hw_block_arena_t;

_Static_assert(sizeof(_hw_block_arena_t) <= BLOCK_CONTEXT_SIZE,
               "_hw_block_arena_t too large for hw_block_t's embedded context");

///////////////////////////////////////////////////////////////////////////////
// BLOCK DEVICE

static bool _hw_block_arena_read(const hw_block_t *block, void *userdata, size_t index,
                                 void *dst) {
  (void)userdata;
  const _hw_block_arena_t *ram = _hw_block_context(block);
  if (index >= hw_block_count(block)) {
    return false;
  }
  size_t size = hw_block_size(block);
  memcpy(dst, ram->data + index * size, size);
  return true;
}

static bool _hw_block_arena_write(hw_block_t *block, void *userdata, size_t index,
                                  const void *src) {
  (void)userdata;
  _hw_block_arena_t *ram = _hw_block_context(block);
  if (index >= hw_block_count(block)) {
    return false;
  }
  size_t size = hw_block_size(block);
  memcpy(ram->data + index * size, src, size);
  return true;
}

// Nothing to erase in memory
static bool _hw_block_arena_erase(hw_block_t *block, void *userdata, size_t index) {
  (void)userdata;
  return index < hw_block_count(block);
}

static void _hw_block_arena_deinit(hw_block_t *block, void *userdata) {
  (void)userdata;
  _hw_block_arena_t *ram = _hw_block_context(block);
  if (ram->arena != NULL) {
    sys_mem_arena_free(ram->arena, ram->data);
  } else {
    sys_free(ram->data);
  }
}

static const hw_block_callbacks_t _hw_block_arena_callbacks = {
    .read = _hw_block_arena_read,
    .erase = _hw_block_arena_erase,
    .write = _hw_block_arena_write,
    .deinit = _hw_block_arena_deinit,
};

///////////////////////////////////////////////////////////////////////////////
// PUBLIC METHODS

hw_block_t *hw_block_arena_init(sys_mem_arena_t *arena, size_t count, size_t size) {
  if (count == 0 || size == 0 || count > SIZE_MAX / size) {
    return NULL;
  }
  size_t bytes = count * size;
  uint8_t *data = arena != NULL ? sys_mem_arena_alloc(arena, bytes) : sys_malloc(bytes);
  if (data == NULL) {
    return NULL;
  }
  memset(data, 0, bytes);
  hw_block_t *block = _hw_block_alloc_handle(&_hw_block_arena_callbacks, NULL, count, size);
  if (block == NULL) {
    if (arena != NULL) {
      sys_mem_arena_free(arena, data);
    } else {
      sys_free(data);
    }
    return NULL;
  }
  _hw_block_arena_t *ram = _hw_block_context(block);
  ram->arena = arena;
  ram->data = data;
  return block;
}
