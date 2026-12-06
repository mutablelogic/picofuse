#include <picofuse/hw.h>
#include <picofuse/sys.h>
#include <string.h>
#include <test/test.h>

#define FLASH_SECTOR_BYTES 4096u
#define FLASH_EVENT_TEST_MAX_ROUNDS 60u

// hw_block_erase()/hw_block_write()/hw_block_read() from an event handler,
// which runs on either core, as a filesystem's would: each round, on either,
// erases, writes and reads back a sector, which must all succeed (#113). Rounds
// take a mutex both cores share, so they don't mix the sector's content, and so
// the core locked out for an erase or a write is often waiting on it: the SDK's
// lockout reaches it by an interrupt, where the pause between events this
// replaced deadlocked.

static hw_block_t *_block;
static sys_mutex_t *_round_lock;
static uint8_t _write_data[2][FLASH_SECTOR_BYTES];
static uint8_t _read_data[2][FLASH_SECTOR_BYTES];
static sys_event_queue_t *_queue;
static sys_atomic_t _rounds;
static sys_atomic_t _core_seen[2];
static sys_atomic_t _done;
static sys_atomic_t _worker_ready;

// A sector, written and read back a block at a time: its blocks are smaller
// than an erase, which is a sector
static bool _write_sector(hw_block_t *block, const uint8_t *data) {
  size_t size = hw_block_size(block);
  for (size_t i = 0; i < FLASH_SECTOR_BYTES / size; i++) {
    if (!hw_block_write(block, i, data + i * size)) {
      return false;
    }
  }
  return true;
}

static bool _read_sector(hw_block_t *block, uint8_t *data) {
  size_t size = hw_block_size(block);
  for (size_t i = 0; i < FLASH_SECTOR_BYTES / size; i++) {
    if (!hw_block_read(block, i, data + i * size)) {
      return false;
    }
  }
  return true;
}

static void on_init(uint8_t worker_index) {
  if (worker_index == 1u) {
    sys_atomic_set(&_worker_ready, 1);
  }
}

// Short and repeating, so both workers keep racing for events, once core 1's
// worker has started
static void on_timer(sys_timer_t *timer) {
  (void)timer;
  if (sys_atomic_get(&_worker_ready) == 0u) {
    return;
  }
  (void)sys_event_queue_try_push(_queue, (sys_event_t)(uintptr_t)1);
}

static void on_event(sys_event_t event) {
  (void)event;
  uint8_t core = sys_thread_core() & 1u;
  uint8_t *write_data = _write_data[core];
  uint8_t *read_data = _read_data[core];

  sys_mutex_lock(_round_lock);
  uint32_t round = sys_atomic_get(&_rounds);
  for (size_t i = 0; i < FLASH_SECTOR_BYTES; i++) {
    write_data[i] = (uint8_t)(i * 61u + round + core);
  }
  memset(read_data, 0, FLASH_SECTOR_BYTES);
  bool erase_ok = hw_block_erase(_block, 0);
  bool write_ok = _write_sector(_block, write_data);
  bool read_ok = _read_sector(_block, read_data);
  bool data_ok = read_ok && memcmp(read_data, write_data, FLASH_SECTOR_BYTES) == 0;
  sys_atomic_inc(&_rounds);
  sys_mutex_unlock(_round_lock);

  // Logged only when it fails, as output from both cores perturbs the timing
  bool ok = erase_ok && write_ok && read_ok && data_ok;
  if (!ok) {
    sys_printf("[hw_028] round=%u core=%u erase=%d write=%d read=%d data=%d\n",
               (unsigned)round, (unsigned)core, erase_ok, write_ok, read_ok, data_ok);
  }
  test_assert(ok);
  sys_atomic_set(&_core_seen[core], 1);
}

static void on_poll(void) {
  if (sys_atomic_get(&_done) != 0u) {
    return;
  }

  // The full count, so both cores race for a while, not just once each
  if (sys_atomic_get(&_rounds) >= FLASH_EVENT_TEST_MAX_ROUNDS) {
    sys_atomic_set(&_done, 1);
    sys_runloop_shutdown(0);
  }
}

test_main_hw(0) {
  _block = hw_block_init_flash(FLASH_SECTOR_BYTES);
  test_assert(_block != NULL);

  _round_lock = sys_mutex_init();
  test_assert(_round_lock != NULL);
  sys_atomic_init(&_rounds, 0);
  sys_atomic_init(&_core_seen[0], 0);
  sys_atomic_init(&_core_seen[1], 0);
  sys_atomic_init(&_done, 0);
  sys_atomic_init(&_worker_ready, 0);

  _queue = sys_event_queue_init(8);
  test_assert(_queue != NULL);

  sys_timer_t *timer = sys_timer_init(20, on_timer, NULL);
  test_assert(timer != NULL);
  test_assert(sys_timer_start(timer));

  test_assert(sys_runloop_run(2, _queue, on_init, on_event, on_poll, NULL) ==
              0);

  sys_timer_deinit(timer);
  sys_event_queue_deinit(_queue);
  _queue = NULL;

  sys_printf("[hw_028] rounds=%u on core 0 %d, on core 1 %d\n",
             (unsigned)sys_atomic_get(&_rounds), sys_atomic_get(&_core_seen[0]),
             sys_atomic_get(&_core_seen[1]));

  // Both cores wrote, or this proves nothing about core 1
  test_assert(sys_atomic_get(&_core_seen[0]) != 0u);
  test_assert(sys_atomic_get(&_core_seen[1]) != 0u);

  hw_block_deinit(_block);
  sys_mutex_deinit(_round_lock);
}
