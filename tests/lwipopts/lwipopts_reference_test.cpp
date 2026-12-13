// SPDX-License-Identifier: MIT
/// \file lwipopts_reference_test.cpp
/// The reference lwIP configuration, reached through
/// `pico_http::lwipopts_fallback`, against the sizes emb-http's active profile
/// gives the transports (AR-10). The `lwip_raw` host tests run over their own
/// test-local configuration, and the host gates otherwise compile the
/// reference only into firmware builds; this checks it on the host, pool
/// sizing included.
#include <gtest/gtest.h>

#include <cstddef>

#include "emb_http/config/sizing.hpp"
#include "lwipopts.h"

namespace {

// The option macros use int arithmetic. size_t keeps the comparisons between
// like types.
constexpr auto LWIP_TCP_WND = static_cast<std::size_t>(TCP_WND);
constexpr auto LWIP_TCP_MSS = static_cast<std::size_t>(TCP_MSS);
constexpr auto LWIP_TCP_SND_BUF = static_cast<std::size_t>(TCP_SND_BUF);
constexpr auto LWIP_TCP_SND_QUEUELEN =
    static_cast<std::size_t>(TCP_SND_QUEUELEN);
constexpr auto LWIP_PBUF_POOL_SIZE = static_cast<std::size_t>(PBUF_POOL_SIZE);
constexpr auto LWIP_MEMP_NUM_PBUF = static_cast<std::size_t>(MEMP_NUM_PBUF);
constexpr auto LWIP_MEMP_NUM_TCP_PCB =
    static_cast<std::size_t>(MEMP_NUM_TCP_PCB);

TEST(LwipoptsReferenceTest, SelectedProfileMatchesTheLwipConfiguration) {
    EXPECT_EQ(emb_http::ADVERTISED_RX_WINDOW, LWIP_TCP_WND);
    EXPECT_EQ(emb_http::TCP_MSS_BYTES, LWIP_TCP_MSS);
    EXPECT_LE(emb_http::TX_RING_CAPACITY, LWIP_TCP_SND_BUF);
}

TEST(LwipoptsReferenceTest, ProfileSelectionPairsTheWindowAndThePool) {
#ifdef EMB_HTTP_PROFILE_P8_RP2350
    EXPECT_EQ(LWIP_TCP_WND, 4U * LWIP_TCP_MSS);
    EXPECT_EQ(LWIP_PBUF_POOL_SIZE, 40U);
#else
    EXPECT_EQ(LWIP_TCP_WND, 2U * LWIP_TCP_MSS);
    EXPECT_EQ(LWIP_PBUF_POOL_SIZE, 24U);
#endif
}

// The pbuf pool backs a full advertised window on every slot at once. One
// pool buffer holds at most an MSS here, so this is the stricter bound.
TEST(LwipoptsReferenceTest, ThePbufPoolBacksEveryReceiveWindow) {
    EXPECT_GE(LWIP_PBUF_POOL_SIZE * LWIP_TCP_MSS,
              emb_http::MAX_CONNECTIONS * emb_http::ADVERTISED_RX_WINDOW);
}

// What the transports need of the send side and the connection pools.
TEST(LwipoptsReferenceTest, TheConnectionPoolsCoverEverySlot) {
    EXPECT_GE(LWIP_MEMP_NUM_TCP_PCB, emb_http::MAX_CONNECTIONS);
    EXPECT_GE(LWIP_MEMP_NUM_PBUF,
              emb_http::MAX_CONNECTIONS * LWIP_TCP_SND_QUEUELEN);
}

}  // namespace
