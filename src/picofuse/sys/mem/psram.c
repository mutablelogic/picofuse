#include "private.h"
#include <picofuse/sys.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#if defined(SYSTEM_NAME_PICO)
#include <pico.h>
#if PICO_RP2350
#include <hardware/psram.h>
#define _SYS_MEM_PSRAM_REAL 1
#endif
#endif

// The arena over PSRAM: on an RP2350, what the SDK set up as it started, from
// where the linker's static PSRAM variables end; on another Pico, none; and on
// a host, a stand-in from the heap, so code which uses it can be run there.
// One region, which is the arena's, handed out once.

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

// The stand-in's size on a host, 8MB
#ifndef SYS_MEM_PSRAM_HOST_SIZE
#define SYS_MEM_PSRAM_HOST_SIZE (8u * 1024u * 1024u)
#endif

// Less than an arena's own header and alignment, which come out of its region
#define _SYS_MEM_PSRAM_OVERHEAD 128u

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

static sys_mem_arena_t *_sys_mem_psram = NULL;
static bool _sys_mem_psram_taken = false;

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

#if _SYS_MEM_PSRAM_REAL

// Where the linker puts PSRAM, as in the SDK's memory_psram.incl, and the end
// of the static variables placed there
#define _SYS_MEM_PSRAM_BASE 0x11000000u
extern uint32_t __psram_end__;

static uintptr_t _sys_mem_psram_begin(void) {
  return ((uintptr_t)&__psram_end__ + 63u) & ~(uintptr_t)63u;
}

static size_t _sys_mem_psram_size(void) {
  uintptr_t end = _SYS_MEM_PSRAM_BASE + psram_get_size();
  uintptr_t begin = _sys_mem_psram_begin();
  return begin < end ? (size_t)(end - begin) : 0;
}

static void *_sys_mem_psram_region(size_t size) {
  if (_sys_mem_psram_taken || size > _sys_mem_psram_size()) {
    return NULL;
  }
  _sys_mem_psram_taken = true;
  return (void *)_sys_mem_psram_begin();
}

static void _sys_mem_psram_region_free(void *ptr) {
  (void)ptr;
  _sys_mem_psram_taken = false;
}

#elif defined(SYSTEM_NAME_PICO)

static size_t _sys_mem_psram_size(void) { return 0; }

static void *_sys_mem_psram_region(size_t size) {
  (void)size;
  return NULL;
}

static void _sys_mem_psram_region_free(void *ptr) {
  (void)ptr;
  (void)_sys_mem_psram_taken;
}

#else

static size_t _sys_mem_psram_size(void) { return SYS_MEM_PSRAM_HOST_SIZE; }

static void *_sys_mem_psram_region(size_t size) {
  if (_sys_mem_psram_taken || size > SYS_MEM_PSRAM_HOST_SIZE) {
    return NULL;
  }
  void *region = malloc(size);
  _sys_mem_psram_taken = region != NULL;
  return region;
}

static void _sys_mem_psram_region_free(void *ptr) {
  free(ptr);
  _sys_mem_psram_taken = false;
}

#endif

///////////////////////////////////////////////////////////////////////////////
// MODULE LIFECYCLE

// From sys_init(), after the default arena, as an arena needs a mutex
void _sys_mem_psram_init(void) {
  // Whole 64-byte blocks, as the arena rounds its region up to them
  size_t size = _sys_mem_psram_size() & ~(size_t)63u;
  if (_sys_mem_psram == NULL && size > 2u * _SYS_MEM_PSRAM_OVERHEAD) {
    _sys_mem_psram =
        sys_mem_arena_init(size - _SYS_MEM_PSRAM_OVERHEAD, NULL,
                           _sys_mem_psram_region, _sys_mem_psram_region_free);
  }
}

void _sys_mem_psram_exit(void) {
  if (_sys_mem_psram != NULL) {
    sys_mem_arena_delete(_sys_mem_psram);
    _sys_mem_psram = NULL;
  }
}

///////////////////////////////////////////////////////////////////////////////
// PUBLIC METHODS

sys_mem_arena_t *sys_mem_psram(void) { return _sys_mem_psram; }
