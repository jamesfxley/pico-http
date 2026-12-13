// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>

/// \file lwip_platform.hpp
/// The services LwipRawTransport takes from its platform: the lwIP lock, two
/// clocks, a periodic scan, and the completion path (emb_http:AR-3,
/// emb_http:AR-9). The interface names no SDK or RTOS type, so a port
/// implements it for its own scheduler.

namespace pico_http {

/// What the platform calls back. Both calls run on the context that may use
/// lwIP, so the transport may call lwIP from them without taking the stack
/// lock again.
class ILwipPlatformEvents {
   public:
    ILwipPlatformEvents() = default;
    virtual ~ILwipPlatformEvents() = default;
    ILwipPlatformEvents(const ILwipPlatformEvents&) = delete;
    ILwipPlatformEvents& operator=(const ILwipPlatformEvents&) = delete;
    ILwipPlatformEvents(ILwipPlatformEvents&&) = delete;
    ILwipPlatformEvents& operator=(ILwipPlatformEvents&&) = delete;

    /// Expire deadlines that have passed (emb_http:TR-1..emb_http:TR-5).
    virtual void run_timeout_scan() = 0;
    /// Deliver the completions signalled through
    /// ILwipPlatform::signal_completion() (emb_http:AR-9).
    virtual void run_completions() = 0;
};

/// Platform services for LwipRawTransport. The platform outlives the transport
/// that uses it. A call that has a lock or context requirement below documents
/// it; the transport adds no further guarantee.
class ILwipPlatform {
   public:
    ILwipPlatform() = default;
    virtual ~ILwipPlatform() = default;
    ILwipPlatform(const ILwipPlatform&) = delete;
    ILwipPlatform& operator=(const ILwipPlatform&) = delete;
    ILwipPlatform(ILwipPlatform&&) = delete;
    ILwipPlatform& operator=(ILwipPlatform&&) = delete;

    /// Take the lock that serialises access to lwIP. The transport pairs each
    /// call with unlock_stack() and may nest them.
    virtual void lock_stack() = 0;
    /// Release the lock taken by lock_stack().
    virtual void unlock_stack() = 0;

    /// Monotonic milliseconds, wrapping at 32 bits.
    [[nodiscard]] virtual std::uint32_t now_ms() const = 0;
    /// Monotonic microseconds, wrapping at 32 bits. Interval timing only.
    [[nodiscard]] virtual std::uint32_t now_us() const = 0;

    /// Begin calling `events.run_timeout_scan()` every `scan_interval_ms` and
    /// `events.run_completions()` after each signal_completion(). `events`
    /// stays valid until stop_scheduling(). Allocates nothing. The transport
    /// calls it with lock_stack() held, so it must not take a lock that is
    /// ever held while waiting for lock_stack().
    virtual void start_scheduling(ILwipPlatformEvents& events,
                                  std::uint32_t scan_interval_ms) = 0;
    /// Stop both calls started by start_scheduling(). Called with
    /// lock_stack() held, under the same constraint as start_scheduling().
    virtual void stop_scheduling() = 0;

    /// Request a run_completions() call. Safe from any context, including an
    /// ISR; it does not block and makes no lwIP call (emb_http:AR-9).
    virtual void signal_completion() = 0;
    /// Take the lock guarding completion records. It is valid for the
    /// platform's lifetime and does not depend on start_scheduling()
    /// (emb_http:AR-3).
    virtual void lock_completions() = 0;
    /// Release the lock taken by lock_completions().
    virtual void unlock_completions() = 0;
};

}  // namespace pico_http
