// SPDX-License-Identifier: MIT
#pragma once

#include <pico/async_context.h>
#include <pico/critical_section.h>

#include <cstdint>

#include "pico_http/tcp/lwip_raw/lwip_platform.hpp"

/// \file lwip_pico_cyw43_platform.hpp
/// ILwipPlatform for the Pico SDK with the cyw43 `threadsafe_background`
/// architecture: the stack lock is cyw43_arch's, and the scan and completion
/// workers run on its async context.

namespace pico_http {

/// Platform services over cyw43_arch, the async context and a critical
/// section.
class LwipPicoCyw43Platform final : public ILwipPlatform {
   public:
    /// The completion lock exists from here to destruction, even if
    /// scheduling never starts (emb_http:AR-3).
    LwipPicoCyw43Platform();
    ~LwipPicoCyw43Platform() override;

    LwipPicoCyw43Platform(const LwipPicoCyw43Platform&) = delete;
    LwipPicoCyw43Platform& operator=(const LwipPicoCyw43Platform&) = delete;
    LwipPicoCyw43Platform(LwipPicoCyw43Platform&&) = delete;
    LwipPicoCyw43Platform& operator=(LwipPicoCyw43Platform&&) = delete;

    void lock_stack() override;
    void unlock_stack() override;
    [[nodiscard]] std::uint32_t now_ms() const override;
    [[nodiscard]] std::uint32_t now_us() const override;
    void start_scheduling(ILwipPlatformEvents& events,
                          std::uint32_t scan_interval_ms) override;
    void stop_scheduling() override;
    /// Marks the completion worker pending on the async context. Safe from
    /// any core or ISR (async_context.h).
    void signal_completion() override;
    void lock_completions() override;
    void unlock_completions() override;

   private:
    static void timeout_worker_entry(async_context_t* context,
                                     async_at_time_worker_t* worker);
    static void completion_worker_entry(async_context_t* context,
                                        async_when_pending_worker_t* worker);

    async_at_time_worker_t timeout_worker_{};
    // signal_completion() can mark this worker pending from another core or
    // ISR. The worker runs on the async context (emb_http:AR-9).
    async_when_pending_worker_t completion_worker_{};
    // An IRQ-disabling spin lock guards HTTP completion records across both
    // cores for the entire object lifetime (emb_http:AR-3).
    critical_section_t completion_lock_{};
    ILwipPlatformEvents* events_ = nullptr;
    std::uint32_t scan_interval_ms_ = 0;
};

}  // namespace pico_http
