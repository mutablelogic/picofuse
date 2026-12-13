#include <lwip/netif.h>
#include <pico/cyw43_arch.h>

// lwIP's loopback, without an OS: lwIP queues a packet for netif_poll(), and asks
// for one through tcpip_try_callback(), which lwipopts.h makes this. Each
// interface's queue is then delivered in lwIP's context, by a worker of cyw43's
// async context, which is pending, without a timer.

static void _runtime_lwip_loopback_work(async_context_t *context,
                                        async_when_pending_worker_t *worker) {
  (void)context;
  (void)worker;
  struct netif *netif;
  NETIF_FOREACH(netif) { netif_poll(netif); }
}

static async_when_pending_worker_t _runtime_lwip_loopback_worker = {
    .do_work = _runtime_lwip_loopback_work,
};

// In lwIP's context, so with the async context's lock. The worker's added the
// first time, and again for a context started since, which doesn't have it, as
// cyw43_arch_init() and cyw43_arch_deinit() are the application's. Returns 0,
// ERR_OK, or else lwIP asks again with the next packet.
int _runtime_lwip_poll_loopback(tcpip_callback_fn function, void *ctx) {
  (void)function;
  (void)ctx;
  async_context_t *context = cyw43_arch_async_context();
  bool added = false;
  for (async_when_pending_worker_t *worker = context->when_pending_list;
       worker != NULL && !added; worker = worker->next) {
    added = worker == &_runtime_lwip_loopback_worker;
  }
  if (!added &&
      !async_context_add_when_pending_worker(context, &_runtime_lwip_loopback_worker)) {
    return -1;
  }
  async_context_set_work_pending(context, &_runtime_lwip_loopback_worker);
  return 0;
}
