// SPDX-License-Identifier: MIT
// Output hooks of the second host lwIP build (lwipopts/lwipopts.h). lwIP's C
// sources and pico-http's transport include this file through
// LWIP_HOOK_FILENAME, as they would an application's hook header. The types
// are those lwIP's unix port gives u8_t and u32_t.
#ifndef PICO_HTTP_TCP_OPTION_HOOKS_H
#define PICO_HTTP_TCP_OPTION_HOOKS_H

#ifdef __cplusplus
#include <cstdint>
extern "C" {
#else
#include <stdint.h>
#endif

struct pbuf;
struct tcp_hdr;
struct tcp_pcb;

// Option bytes in a segment: lwIP's own plus the 20 the hooks add. lwIP may
// pass pcb as NULL or as a listening pcb (opt.h); it is not read.
uint8_t pico_http_test_tcpopt_length(const struct tcp_pcb* pcb,
                                     uint8_t internal_len);

// Writes 20 bytes of NOP options (kind 1) at opts and returns the word after
// them.
uint32_t* pico_http_test_add_tcpopts(struct pbuf* packet, struct tcp_hdr* hdr,
                                     const struct tcp_pcb* pcb, uint32_t* opts);

#ifdef __cplusplus
}
#endif

#endif  // PICO_HTTP_TCP_OPTION_HOOKS_H
