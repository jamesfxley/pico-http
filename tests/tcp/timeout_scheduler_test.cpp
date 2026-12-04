// SPDX-License-Identifier: MIT
#include "pico_http/tcp/detail/timeout_scheduler.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

using pico_http::tcp::detail::time_reached;
using pico_http::tcp::detail::TimeoutScheduler;

namespace {

constexpr std::uint8_t KIND_HEADER = 1;
constexpr std::uint8_t KIND_IDLE = 3;

template <std::size_t N>
std::vector<std::pair<std::size_t, std::uint8_t>> collect_expired(
    TimeoutScheduler<N>& sched, std::uint32_t now) {
    std::vector<std::pair<std::size_t, std::uint8_t>> fired;
    sched.for_each_expired(now, [&](std::size_t i, std::uint8_t kind) {
        fired.emplace_back(i, kind);
    });
    return fired;
}

}  // namespace

TEST(TimeReachedTest, BasicOrdering) {
    EXPECT_FALSE(time_reached(100U, 200U));
    EXPECT_TRUE(time_reached(200U, 200U));
    EXPECT_TRUE(time_reached(201U, 200U));
}

TEST(TimeReachedTest, CorrectAcrossThe32BitWrap) {
    constexpr std::uint32_t MAX = std::numeric_limits<std::uint32_t>::max();
    const std::uint32_t deadline = MAX - 5U;
    const std::uint32_t now = 10U;

    // Across wrap, 10 is 16 ms after MAX - 5.
    EXPECT_TRUE(time_reached(now, deadline));
    EXPECT_FALSE(time_reached(MAX - 10U, deadline));
}

TEST(TimeoutSchedulerTest, FiresOnlyExpiredArmedSlots) {
    TimeoutScheduler<4> sched;
    sched.arm(0, 100U, KIND_HEADER);
    sched.arm(2, 300U, KIND_IDLE);

    auto fired = collect_expired(sched, 150U);
    ASSERT_EQ(fired.size(), 1U);
    EXPECT_EQ(fired[0].first, 0U);
    EXPECT_EQ(fired[0].second, KIND_HEADER);
}

TEST(TimeoutSchedulerTest, FiredSlotIsDisarmedAndDoesNotRefire) {
    TimeoutScheduler<2> sched;
    sched.arm(0, 100U, KIND_HEADER);
    EXPECT_TRUE(sched.armed(0));

    auto first = collect_expired(sched, 100U);
    EXPECT_EQ(first.size(), 1U);
    EXPECT_FALSE(sched.armed(0));

    auto second = collect_expired(sched, 500U);
    EXPECT_TRUE(second.empty());
}

TEST(TimeoutSchedulerTest, DisarmPreventsFiring) {
    TimeoutScheduler<2> sched;
    sched.arm(1, 100U, KIND_IDLE);
    sched.disarm(1);
    EXPECT_TRUE(collect_expired(sched, 1000U).empty());
}

TEST(TimeoutSchedulerTest, ReArmDuringExpiryScanReschedules) {
    TimeoutScheduler<2> sched;
    sched.arm(0, 100U, KIND_HEADER);

    // The re-armed slot must not fire twice in this pass and must remain
    // pending for a later time.
    int calls = 0;
    sched.for_each_expired(150U, [&](std::size_t i, std::uint8_t) {
        ++calls;
        sched.arm(i, 400U, KIND_IDLE);
    });
    EXPECT_EQ(calls, 1);
    EXPECT_TRUE(sched.armed(0));
    EXPECT_TRUE(collect_expired(sched, 400U).size() == 1U);
}

// AR-7: a transport that sleeps until the nearest deadline uses the same
// wrap-safe arithmetic as expiry.
TEST(TimeoutSchedulerTest, MsUntilNextIsEmptyWithNothingArmed) {
    const TimeoutScheduler<2> sched;
    EXPECT_FALSE(sched.ms_until_next(0U).has_value());
}

TEST(TimeoutSchedulerTest, MsUntilNextReportsTheNearestArmedDeadline) {
    TimeoutScheduler<3> sched;
    sched.arm(0, 500U, KIND_HEADER);
    sched.arm(1, 300U, KIND_IDLE);
    sched.arm(2, 100U, KIND_IDLE);
    sched.disarm(2);

    EXPECT_EQ(sched.ms_until_next(100U), 200U);
    EXPECT_EQ(sched.ms_until_next(299U), 1U);
}

TEST(TimeoutSchedulerTest, MsUntilNextIsZeroOncePast) {
    TimeoutScheduler<1> sched;
    sched.arm(0, 300U, KIND_IDLE);

    EXPECT_EQ(sched.ms_until_next(300U), 0U);
    EXPECT_EQ(sched.ms_until_next(450U), 0U);
}

TEST(TimeoutSchedulerTest, MsUntilNextIsCorrectAcrossThe32BitWrap) {
    constexpr std::uint32_t MAX = std::numeric_limits<std::uint32_t>::max();
    TimeoutScheduler<1> sched;
    sched.arm(0, 10U, KIND_IDLE);  // 16 ms after MAX - 5

    EXPECT_EQ(sched.ms_until_next(MAX - 5U), 16U);
    EXPECT_EQ(sched.ms_until_next(11U), 0U);
}
