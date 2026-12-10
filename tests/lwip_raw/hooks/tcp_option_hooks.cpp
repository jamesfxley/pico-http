// SPDX-License-Identifier: MIT
#include "tcp_option_hooks.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace {
// Option words the hooks add to every segment: 20 bytes, which with the MSS
// and timestamp options keeps a SYN within TCP's 40 option bytes.
constexpr std::size_t HOOK_OPTION_WORDS = 5;
constexpr std::size_t BYTES_PER_WORD = 4;
// Four NOP options; the value reads the same in either byte order.
constexpr std::uint32_t NOP_WORD = 0x01010101U;
}  // namespace

extern "C" std::uint8_t pico_http_test_tcpopt_length(
    const struct tcp_pcb* /*pcb*/, std::uint8_t internal_len) {
    return static_cast<std::uint8_t>(internal_len +
                                     (HOOK_OPTION_WORDS * BYTES_PER_WORD));
}

extern "C" std::uint32_t* pico_http_test_add_tcpopts(
    struct pbuf* /*packet*/, struct tcp_hdr* /*hdr*/,
    const struct tcp_pcb* /*pcb*/, std::uint32_t* opts) {
    return std::fill_n(opts, HOOK_OPTION_WORDS, NOP_WORD);
}
