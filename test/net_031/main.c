#include <picofuse/net.h>
#include <picofuse/sys.h>
#include <test/test.h>

// net_dns_init() from several threads at once, from a cold start: all get the one
// resolver, whose count is right, so it stops only with the last deinit. Then
// net_ntp_init() from several at once: exactly one gets the handle, each round,
// and once it's released, it can be got again; and net_dns_init() from several at
// once shares one resolver. Up to four threads contend, and this one:
// on a Pico, as many as it can make.
#define NET_031_ROUNDS 200
#define NET_031_THREADS 4

static sys_atomic_t g_go;
static sys_atomic_t g_got;
static sys_atomic_t g_shared;
static net_ntp_t *g_winner; // the one which got it, set once a round
static net_dns_t *g_dns;
static sys_waitgroup_t *g_wg;

static void contend(void) {
  while (sys_atomic_get(&g_go) == 0) {
  }
  net_ntp_t *ntp = net_ntp_init(NULL, 0, 0);
  if (ntp != NULL && sys_atomic_inc(&g_got) == 1) {
    g_winner = ntp;
  }
  net_dns_t *dns = net_dns_init(0);
  if (dns != NULL && dns == g_dns) {
    sys_atomic_inc(&g_shared);
  }
  net_dns_deinit(dns);
}

static void worker(void *arg) {
  (void)arg;
  contend();
  sys_waitgroup_done(g_wg);
}

// A cold start: each thread inits the resolver at once, and keeps it
static net_dns_t *g_cold[NET_031_THREADS + 1];

static void cold(void *arg) {
  while (sys_atomic_get(&g_go) == 0) {
  }
  g_cold[(uintptr_t)arg] = net_dns_init(0);
  sys_waitgroup_done(g_wg);
}

// From a cold start, each init gets the one resolver, and only the last deinit
// stops it, whatever the contention
static void test_cold_start(void) {
  for (int round = 0; round < NET_031_ROUNDS; round++) {
    sys_atomic_init(&g_go, 0);
    size_t n = 0;
    for (; n < NET_031_THREADS; n++) {
      test_assert(sys_waitgroup_add(g_wg, 1));
      if (!sys_thread_create(cold, (void *)(uintptr_t)n)) {
        sys_waitgroup_done(g_wg);
        break;
      }
    }
    sys_atomic_set(&g_go, 1);
    test_assert(sys_waitgroup_add(g_wg, 1));
    cold((void *)(uintptr_t)n); // this one too
    sys_waitgroup_wait(g_wg);
    net_dns_t *dns = g_cold[0];
    test_assert(dns != NULL);
    for (size_t i = 0; i <= n; i++) {
      test_assert(g_cold[i] == dns);
    }
    // Held by each, until the last lets it go
    for (size_t i = 0; i <= n; i++) {
      uint32_t id = net_dns_lookup(dns, "10.0.0.1", net_addr_family_v4);
      test_assert(id != 0);
      net_dns_cancel(dns, id);
      net_dns_deinit(g_cold[i]);
    }
    test_assert(net_dns_lookup(dns, "10.0.0.1", net_addr_family_v4) == 0);
  }
}

test_main_sys(0) {
  g_wg = sys_waitgroup_init();
  test_assert(g_wg != NULL);
  test_cold_start();

  g_dns = net_dns_init(0); // held, so each thread shares it
  test_assert(g_dns != NULL);

  unsigned threads = 0;
  for (int round = 0; round < NET_031_ROUNDS; round++) {
    sys_atomic_init(&g_go, 0);
    sys_atomic_init(&g_got, 0);
    sys_atomic_init(&g_shared, 0);
    g_winner = NULL;
    unsigned n = 0;
    for (; n < NET_031_THREADS; n++) {
      test_assert(sys_waitgroup_add(g_wg, 1));
      if (!sys_thread_create(worker, NULL)) {
        sys_waitgroup_done(g_wg);
        break;
      }
    }
    threads = n;
    sys_atomic_set(&g_go, 1);
    contend(); // this one too
    sys_waitgroup_wait(g_wg);

    unsigned got = sys_atomic_get(&g_got), shared = sys_atomic_get(&g_shared);
    if (got != 1 || shared != n + 1) {
      sys_printf("[net_031] round %d: %u got it, %u shared\n", round, got, shared);
      test_assert(false);
    }
    test_assert(net_ntp_init(NULL, 0, 0) == NULL); // still the winner's
    net_ntp_deinit(g_winner);
  }
  sys_printf("[net_031] %d rounds, %u threads and this one\n", NET_031_ROUNDS, threads);
  net_ntp_t *ntp = net_ntp_init(NULL, 0, 0); // free again
  test_assert(ntp != NULL);
  net_ntp_deinit(ntp);
  sys_waitgroup_deinit(g_wg);
  net_dns_deinit(g_dns);
}
