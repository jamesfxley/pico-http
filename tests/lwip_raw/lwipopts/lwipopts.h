// SPDX-License-Identifier: MIT
/*
 * lwIP configuration for the host tests of pico_http::lwip_raw. It is a
 * configuration of the test application (AR-10), not one this library ships.
 *
 * lwIP runs without an operating system, as on the device, with only the
 * loopback interface. The test drives lwIP timers and loopback delivery
 * itself.
 */
#ifndef PICO_HTTP_HOST_LWIPOPTS_H
#define PICO_HTTP_HOST_LWIPOPTS_H

#define NO_SYS 1
/* lwIP defaults this to 1 whatever NO_SYS is. It is 0 because the port's
   sys_arch.c, which provides sys_arch_protect(), is not built (see
   tests/lwip_raw/CMakeLists.txt). */
#define SYS_LIGHTWEIGHT_PROT 0
#define LWIP_SOCKET 0
#define LWIP_NETCONN 0

#define MEM_ALIGNMENT 8

/* Only IPv4 TCP and RAW, on the loopback interface. Options this file omits
   (IPv6, DNS, DHCP, AUTOIP, IGMP, Ethernet) are off in lwIP by default, and
   the loopback interface and its single-thread mode follow from the options
   below. */
#define LWIP_IPV4 1
#define LWIP_TCP 1
#define LWIP_RAW 1
#define LWIP_UDP 0
#define LWIP_ICMP 0
#define LWIP_ARP 0

/* Loopback delivery is polled by the test with netif_poll_all(). */
#define LWIP_NETIF_LOOPBACK 1
#define LWIP_LOOPBACK_MAX_PBUFS 16

/* Zero-copy transmit (emb_http:AR-2): lwIP's default, stated because the
   library asserts it. */
#define LWIP_NETIF_TX_SINGLE_PBUF 0

/* The test's client connections share the pool with the server's: a full
   table of MAX_CONNECTIONS needs both ends, a listener, and headroom for
   connections in TIME_WAIT. */
#define MEMP_NUM_TCP_PCB 24
#define MEMP_NUM_TCP_PCB_LISTEN 2
#define TCP_MSL 1000
#define TCP_MSS 1460
#define TCP_SND_BUF (4 * TCP_MSS)
#ifdef EMB_HTTP_PROFILE_P8_RP2350
#define TCP_WND (4 * TCP_MSS)
#define PBUF_POOL_SIZE 40
#else
#define TCP_WND (2 * TCP_MSS)
#define PBUF_POOL_SIZE 24
#endif
#define TCP_SND_QUEUELEN ((4 * (TCP_SND_BUF) + (TCP_MSS - 1)) / (TCP_MSS))
#define TCP_SEGMENTS_PER_CONN (((TCP_SND_BUF) + (TCP_MSS - 1)) / (TCP_MSS))
#define MEMP_NUM_TCP_SEG (MEMP_NUM_TCP_PCB * (TCP_SEGMENTS_PER_CONN + 8))
#define MEMP_NUM_PBUF (MEMP_NUM_TCP_PCB * TCP_SND_QUEUELEN)
#define MEM_SIZE (128 * 1024)
#define TCP_QUEUE_OOSEQ 1
#define TCP_OOSEQ_MAX_PBUFS 4

/* The second test build (tests/lwip_raw/CMakeLists.txt) defines
   PICO_HTTP_HOST_LWIP_TCP_OPTIONS so that every data segment carries option
   bytes: the 12-byte timestamp option, which both loopback ends agree, and
   20 bytes of NOP options (kind 1) that the output hooks add to every
   segment. A SYN then carries the MSS option, the timestamp option and the
   hook's bytes, 36 of TCP's 40 option bytes; window scaling and SACK, which
   would add more, are off by lwIP's defaults. The hooks are functions with C
   linkage in tests/lwip_raw/hooks/, whose header is the LWIP_HOOK_FILENAME. */
#ifdef PICO_HTTP_HOST_LWIP_TCP_OPTIONS
#define LWIP_TCP_TIMESTAMPS 1
#define LWIP_HOOK_FILENAME "tcp_option_hooks.h"
#define LWIP_HOOK_TCP_OUT_TCPOPT_LENGTH(pcb, internal_len) \
    pico_http_test_tcpopt_length((pcb), (internal_len))
#define LWIP_HOOK_TCP_OUT_ADD_TCPOPTS(p, hdr, pcb, opts) \
    pico_http_test_add_tcpopts((p), (hdr), (pcb), (opts))
#endif

#endif /* PICO_HTTP_HOST_LWIPOPTS_H */
