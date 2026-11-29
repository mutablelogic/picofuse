#include <picofuse/sys.h>
#include <stdint.h>
#include <test/test.h>

// sys_mem_psram(): the arena over PSRAM, or a stand-in on a host. A
// framebuffer's worth is allocated, written and read back, and freed. On a
// Pico without PSRAM it's NULL, and there's nothing else to test.

#define FRAMEBUFFER_BYTES (480u * 480u * 2u)

test_main_sys(0) {
  sys_mem_arena_t *psram = sys_mem_psram();
#if defined(SYSTEM_NAME_PICO)
  if (psram == NULL) {
    sys_printf("[sys_125] no PSRAM\n");
    return;
  }
#endif
  test_assert(psram != NULL);
  test_assert(sys_mem_psram() == psram);

  sys_mem_stats_t stats;
  test_assert(sys_mem_arena_next(psram, &stats) == NULL);
  test_assert(stats.size_bytes > 2u * FRAMEBUFFER_BYTES);
  test_assert(stats.allocations == 0);
  sys_printf("[sys_125] %u bytes\n", (unsigned)stats.size_bytes);

  // Two framebuffers, written and read back, which don't overlap
  uint32_t *a = sys_mem_arena_alloc(psram, FRAMEBUFFER_BYTES);
  uint32_t *b = sys_mem_arena_alloc(psram, FRAMEBUFFER_BYTES);
  test_assert(a != NULL && b != NULL);
  test_assert((uintptr_t)a % sizeof(uint32_t) == 0 && (uintptr_t)b % sizeof(uint32_t) == 0);
  size_t words = FRAMEBUFFER_BYTES / sizeof(uint32_t);
  for (size_t i = 0; i < words; i++) {
    a[i] = (uint32_t)i * 2654435761u;
    b[i] = ~a[i];
  }
  bool ok = true;
  for (size_t i = 0; i < words && ok; i++) {
    ok = a[i] == (uint32_t)i * 2654435761u && b[i] == ~a[i];
  }
  test_assert(ok);

  sys_mem_arena_next(psram, &stats);
  test_assert(stats.allocations == 2);
  test_assert(stats.used_bytes >= 2u * FRAMEBUFFER_BYTES);

  // More than there is
  test_assert(sys_mem_arena_alloc(psram, stats.size_bytes) == NULL);

  sys_mem_arena_free(psram, b);
  sys_mem_arena_free(psram, a);
  sys_mem_arena_next(psram, &stats);
  test_assert(stats.allocations == 0);
  test_assert(stats.used_bytes == 0);
}
