// SPDX-License-Identifier: MIT
#pragma once

#include <chrono>
#include <cstdint>

#include "pico_http/tcp/posix/posix_transport.hpp"

/// \file support.hpp
/// What the PosixTransport tests share: a transport whose clock the test can
/// own, and a bounded polling loop.

namespace pico_http::posix_test {

/// A PosixTransport that reads the real monotonic clock until a test takes
/// over the clock, after which time moves only when the test advances it. The
/// override is the transport's own clock hook, so no test-only API exists on
/// the transport.
class ClockedTransport final : public PosixTransport {
   public:
    /// Replace the clock with `now_ms`; it stays still until advance().
    void use_fake_clock(std::uint32_t now_ms) noexcept {
        fake_ = true;
        now_ms_ = now_ms;
    }

    /// Move the fake clock forward, wrapping at 32 bits as the real one does.
    void advance(std::uint32_t ms) noexcept { now_ms_ += ms; }

   protected:
    [[nodiscard]] std::uint32_t clock_ms() const override {
        return fake_ ? now_ms_ : PosixTransport::clock_ms();
    }

   private:
    bool fake_ = false;
    std::uint32_t now_ms_ = 0;
};

/// How long a test waits for something that must happen. It is an upper bound
/// for a failing run; a passing run returns as soon as the condition holds.
inline constexpr std::chrono::seconds WAIT_LIMIT{10};

/// Call poll_once() on `transport` until `done()` is true or WAIT_LIMIT
/// passes. `done` may do work, such as reading a peer. Returns whether it
/// became true.
template <typename Transport, typename Done>
bool pump_until(Transport& transport, const Done& done) {
    const auto deadline = std::chrono::steady_clock::now() + WAIT_LIMIT;
    while (!done()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        transport.poll_once(5);
    }
    return true;
}

}  // namespace pico_http::posix_test
