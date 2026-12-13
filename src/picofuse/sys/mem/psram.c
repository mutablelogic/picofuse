#include "private.h"
#include <picofuse/sys.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#if defined(SYSTEM_NAME_PICO)
#include <pico.h>
#if PICO_RP2350
#include <hardware/gpio.h>
#include <hardware/psram.h>
#include <hardware/structs/qmi.h>
#include <hardware/sync.h>
#include <pico/runtime_init.h>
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
// STARTUP

// The PSRAM's chip select, given to the QMI before the SDK sets the PSRAM up
// (PICO_RUNTIME_INIT_PSRAM is "11080"), which then clears the pin's isolation.
// With its pin and size fixed by the board, the SDK doesn't select its function
// first, so it's left pulled down, selecting the PSRAM while the core runs from
// flash. After a reset without a power cycle, such as a debug probe's, the
// PSRAM's still in quad mode, and drives the bus, corrupting the next fetch
// from flash, which faults. The QMI holds it deselected. Until the SDK does
// this itself: https://github.com/raspberrypi/pico-sdk/issues/3335
#if defined(_SYS_MEM_PSRAM_REAL) && defined(PICO_PSRAM_CS_PIN) &&              \
    !PICO_AUTO_DETECT_PSRAM_SIZE && !PICO_RUNTIME_SKIP_INIT_PSRAM
static void _sys_mem_psram_cs(void) {
  gpio_set_function(PICO_PSRAM_CS_PIN, GPIO_FUNC_XIP_CS1);
}
PICO_RUNTIME_INIT_FUNC_RUNTIME(_sys_mem_psram_cs, "11079");
#endif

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
extern uint32_t __psram_start__;
extern uint32_t __psram_end__;

// A command to PSRAM, in quad or serial, through the QMI's direct mode, which
// stops XIP, so from RAM
static void __no_inline_not_in_flash_func(_sys_mem_psram_cmd)(uint8_t cmd, bool quad) {
  qmi_hw->direct_csr |= QMI_DIRECT_CSR_ASSERT_CS1N_BITS;
  qmi_hw->direct_tx = QMI_DIRECT_TX_NOPUSH_BITS | (quad ? QMI_DIRECT_TX_OE_BITS : 0u) |
                      ((quad ? QMI_DIRECT_TX_IWIDTH_VALUE_Q : QMI_DIRECT_TX_IWIDTH_VALUE_S)
                       << QMI_DIRECT_TX_IWIDTH_LSB) |
                      cmd;
  while (qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS) {
    tight_loop_contents();
  }
  qmi_hw->direct_csr &= ~QMI_DIRECT_CSR_ASSERT_CS1N_BITS;
  busy_wait_at_least_cycles(100);
}

// The PSRAM chip reset to its power-on state - out of quad mode, if it's in
// it, and then reset - as the SDK only ever sends it into quad mode, so one
// left in another mode, which a reset of the RP2350 doesn't touch, would stay
// in it until its power's removed
static void __no_inline_not_in_flash_func(_sys_mem_psram_reset_chip)(void) {
  uint32_t irq = save_and_disable_interrupts();
  qmi_hw->direct_csr = 30u << QMI_DIRECT_CSR_CLKDIV_LSB | QMI_DIRECT_CSR_EN_BITS;
  while (qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS) {
    tight_loop_contents();
  }
  _sys_mem_psram_cmd(0xF5, true);  // exit quad mode
  _sys_mem_psram_cmd(0x66, false); // reset enable
  _sys_mem_psram_cmd(0x99, false); // reset
  busy_wait_at_least_cycles(10000);
  qmi_hw->direct_csr = 0;
  restore_interrupts(irq);
}

// The chip reset, and then the SDK's set up again, but only when nothing's
// been placed in it, as a reset may lose what's there
static void _sys_mem_psram_reset(void) {
  if (psram_is_available() && &__psram_start__ == &__psram_end__) {
    _sys_mem_psram_reset_chip();
    psram_reinitialize();
  }
}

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

static void _sys_mem_psram_reset(void) {}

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

static void _sys_mem_psram_reset(void) {}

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
  if (_sys_mem_psram == NULL) {
    _sys_mem_psram_reset();
  }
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
