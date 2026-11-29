#include <picofuse/net.h>
#include <picofuse/sys.h>
#include <test/test.h>

// net_ntp_init() from several threads at once: exactly one gets the handle, each
// round, and once it's released, it can be got again. And net_dns_init() from
// several at once shares one resolver. Up to four threads contend, and this one:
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

test_main_sys(0) {
  g_dns = net_dns_init(0); // held, so each thread shares it
  g_wg = sys_waitgroup_init();
  test_assert(g_dns != NULL && g_wg != NULL);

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
