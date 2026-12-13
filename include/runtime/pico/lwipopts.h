/**
 * @file
 *
 * lwIP Options Configuration
 */
#pragma once

#include <picofuse/sys/mem.h>

// allow override in some examples
#ifndef NO_SYS
#define NO_SYS 1
#endif

// allow override in some examples
#ifndef LWIP_SOCKET
#define LWIP_SOCKET 0
#endif

#if PICO_CYW43_ARCH_POLL
#define MEM_LIBC_MALLOC 0
#define MEM_CUSTOM_ALLOCATOR 1
#define MEM_CUSTOM_MALLOC sys_malloc
#define MEM_CUSTOM_CALLOC sys_calloc
#define MEM_CUSTOM_FREE sys_free
#else
// MEM_LIBC_MALLOC is incompatible with non polling versions
#define MEM_LIBC_MALLOC 0
#endif

#define MEM_ALIGNMENT 4
#ifndef MEM_SIZE
#define MEM_SIZE 4000
#endif

// https://github.com/raspberrypi/pico-sdk/issues/1281
#define MEMP_NUM_SYS_TIMEOUT (LWIP_NUM_SYS_TIMEOUT_INTERNAL + 3)

#define MEMP_NUM_TCP_SEG 32
#define MEMP_NUM_ARP_QUEUE 10
#define PBUF_POOL_SIZE 24
#define LWIP_ARP 1
#define LWIP_ETHERNET 1
#define LWIP_ICMP 1
#define LWIP_RAW 1
#define TCP_WND (8 * TCP_MSS)
#define TCP_MSS 1460
#define TCP_SND_BUF (8 * TCP_MSS)
#define TCP_SND_QUEUELEN ((4 * (TCP_SND_BUF) + (TCP_MSS - 1)) / (TCP_MSS))
#define LWIP_NETIF_STATUS_CALLBACK 1
#define LWIP_NETIF_LINK_CALLBACK 1
#define LWIP_NETIF_HOSTNAME 1
#define LWIP_NETCONN 0
#define MEM_STATS 0
#define SYS_STATS 0
#define MEMP_STATS 0
#define LINK_STATS 0
#define LWIP_CHKSUM_ALGORITHM 3
#define LWIP_DHCP 1
#define LWIP_IPV4 1
#define LWIP_IPV6 1
#define LWIP_IPV6_AUTOCONFIG 1 // SLAAC - assign a global address via RA
#define LWIP_TCP 1
#define LWIP_UDP 1
#define LWIP_DNS 0 // net has its own resolver, net/dns.h

// DHCP's DNS servers, for net's resolver: lwIP keeps them only with LWIP_DNS,
// so they're requested, and passed to net as they're parsed. A weak reference,
// so an application without net's resolver links, and DHCP passes them nowhere.
#define DHCP_ADD_EXTRA_REQUEST_OPTIONS , DHCP_OPTION_DNS_SERVER
#if !defined(__ASSEMBLER__)
#include <stdint.h>
struct pbuf;
extern void _net_dhcp_parse_option(uint8_t option, uint8_t len, struct pbuf *p,
                                   uint16_t offset) __attribute__((weak));
extern void _net_dhcp_send(uint8_t state, uint8_t msg_type) __attribute__((weak));
#endif
// As DHCP sends: a new lease, or one released, clears the last one's servers
#define LWIP_HOOK_DHCP_APPEND_OPTIONS(netif, dhcp, state, msg, msg_type,        \
                                      options_len_ptr)                          \
  do {                                                                          \
    if (_net_dhcp_send != NULL) {                                               \
      _net_dhcp_send(state, msg_type);                                          \
    }                                                                           \
  } while (0)
#define LWIP_HOOK_DHCP_PARSE_OPTION(netif, dhcp, state, msg, msg_type, option,  \
                                    len, pbuf, offset)                          \
  do {                                                                          \
    LWIP_UNUSED_ARG(msg);                                                       \
    if (_net_dhcp_parse_option != NULL) {                                       \
      _net_dhcp_parse_option(option, len, pbuf, offset);                        \
    }                                                                           \
  } while (0)

// Loopback: 127.0.0.1 and ::1 on their own interface, and an interface's own
// address. lwIP queues each packet for netif_poll(), and without an OS, it only
// asks for one in its "multithreaded" mode, through tcpip_try_callback(): here
// that sets an async context worker pending, which polls in lwIP's context -
// see src/runtime/pico/lwip.c. Packets queued per interface are capped, as each is a
// copy from the heap.
#define LWIP_HAVE_LOOPIF 1
#define LWIP_NETIF_LOOPBACK 1
#define LWIP_LOOPBACK_MAX_PBUFS 8
#define LWIP_NETIF_LOOPBACK_MULTITHREADING 1
#if !defined(__ASSEMBLER__)
typedef void (*tcpip_callback_fn)(void *ctx);
extern int _runtime_lwip_poll_loopback(tcpip_callback_fn function, void *ctx);
#define tcpip_try_callback(function, ctx)                                       \
  _runtime_lwip_poll_loopback((function), (ctx))
#endif

// A UDP socket for each lookup waiting, and NTP's, besides an application's own
#define MEMP_NUM_UDP_PCB 8
#define LWIP_TCP_KEEPALIVE 1
#define LWIP_NETIF_TX_SINGLE_PBUF 1
#define DHCP_DOES_ARP_CHECK 0
#define LWIP_DHCP_DOES_ACD_CHECK 0

#ifndef NDEBUG
#define LWIP_DEBUG 1
#define LWIP_STATS 1
#define LWIP_STATS_DISPLAY 1
#endif

#define ETHARP_DEBUG LWIP_DBG_OFF
#define NETIF_DEBUG LWIP_DBG_OFF
#define PBUF_DEBUG LWIP_DBG_OFF
#define API_LIB_DEBUG LWIP_DBG_OFF
#define API_MSG_DEBUG LWIP_DBG_OFF
#define SOCKETS_DEBUG LWIP_DBG_OFF
#define ICMP_DEBUG LWIP_DBG_OFF
#define INET_DEBUG LWIP_DBG_OFF
#define IP_DEBUG LWIP_DBG_OFF
#define IP_REASS_DEBUG LWIP_DBG_OFF
#define RAW_DEBUG LWIP_DBG_OFF
#define MEM_DEBUG LWIP_DBG_OFF
#define MEMP_DEBUG LWIP_DBG_OFF
#define SYS_DEBUG LWIP_DBG_OFF
#define TCP_DEBUG LWIP_DBG_OFF
#define TCP_INPUT_DEBUG LWIP_DBG_OFF
#define TCP_OUTPUT_DEBUG LWIP_DBG_OFF
#define TCP_RTO_DEBUG LWIP_DBG_OFF
#define TCP_CWND_DEBUG LWIP_DBG_OFF
#define TCP_WND_DEBUG LWIP_DBG_OFF
#define TCP_FR_DEBUG LWIP_DBG_OFF
#define TCP_QLEN_DEBUG LWIP_DBG_OFF
#define TCP_RST_DEBUG LWIP_DBG_OFF
#define UDP_DEBUG LWIP_DBG_OFF
#define TCPIP_DEBUG LWIP_DBG_OFF
#define PPP_DEBUG LWIP_DBG_OFF
#define SLIP_DEBUG LWIP_DBG_OFF
#define DHCP_DEBUG LWIP_DBG_OFF
#define IP6_DEBUG LWIP_DBG_OFF
#define ND6_DEBUG LWIP_DBG_OFF
#define DHCP6_DEBUG LWIP_DBG_OFF
