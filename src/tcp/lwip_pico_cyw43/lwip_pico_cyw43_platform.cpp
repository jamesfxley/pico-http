// SPDX-License-Identifier: MIT
#include "pico_http/tcp/lwip_pico_cyw43/lwip_pico_cyw43_platform.hpp"

#include <hardware/timer.h>
#include <pico/async_context.h>
#include <pico/critical_section.h>
#include <pico/cyw43_arch.h>
#include <pico/time.h>

#include <cstdint>

#include "lwipopts.h"
#include "pico_http/tcp/lwip_raw/lwip_platform.hpp"

/// \file lwip_pico_cyw43_platform.cpp
/// cyw43_arch, async_context and critical_section bindings for
/// ILwipPlatform.

namespace pico_http {

// This translation unit checks the lwIP option the Pico glue depends on
// (AR-10). The options any platform needs are asserted by
// pico_http/lwipopts_assertions.hpp.
namespace {

// A named constant avoids an identical-literal comparison after macro
// expansion.
constexpr int NO_SYS_VALUE = NO_SYS;

// The glue runs the raw API in the SDK async context without an OS thread.
static_assert(NO_SYS_VALUE == 1,
              "pico-http requires NO_SYS=1: the transport is the lwIP raw API "
              "driven from the SDK async context");

}  // namespace

LwipPicoCyw43Platform::LwipPicoCyw43Platform() {
    critical_section_init(&completion_lock_);
}

LwipPicoCyw43Platform::~LwipPicoCyw43Platform() {
    critical_section_deinit(&completion_lock_);
}

void LwipPicoCyw43Platform::lock_stack() { cyw43_arch_lwip_begin(); }

void LwipPicoCyw43Platform::unlock_stack() { cyw43_arch_lwip_end(); }

std::uint32_t LwipPicoCyw43Platform::now_ms() const {
    return to_ms_since_boot(get_absolute_time());
}

std::uint32_t LwipPicoCyw43Platform::now_us() const { return time_us_32(); }

void LwipPicoCyw43Platform::start_scheduling(ILwipPlatformEvents& events,
                                             std::uint32_t scan_interval_ms) {
    events_ = &events;
    scan_interval_ms_ = scan_interval_ms;

    // Scan deadlines on the async context at the requested interval
    // (emb_http:TR-1..emb_http:TR-5).
    timeout_worker_.do_work = timeout_worker_entry;
    timeout_worker_.user_data = this;
    async_context_add_at_time_worker_in_ms(cyw43_arch_async_context(),
                                           &timeout_worker_, scan_interval_ms_);

    // Pending work runs on the next async-context turn without waiting for
    // the timed scan (emb_http:AR-9).
    completion_worker_.do_work = completion_worker_entry;
    completion_worker_.user_data = this;
    async_context_add_when_pending_worker(cyw43_arch_async_context(),
                                          &completion_worker_);
}

void LwipPicoCyw43Platform::stop_scheduling() {
    async_context_remove_at_time_worker(cyw43_arch_async_context(),
                                        &timeout_worker_);
    async_context_remove_when_pending_worker(cyw43_arch_async_context(),
                                             &completion_worker_);
}

void LwipPicoCyw43Platform::timeout_worker_entry(
    async_context_t* context, async_at_time_worker_t* worker) {
    auto* self = static_cast<LwipPicoCyw43Platform*>(worker->user_data);
    self->events_->run_timeout_scan();
    // Reschedule: a self-renewing periodic scan on the lwIP-safe context.
    async_context_add_at_time_worker_in_ms(context, worker,
                                           self->scan_interval_ms_);
}

void LwipPicoCyw43Platform::completion_worker_entry(
    async_context_t* /*context*/, async_when_pending_worker_t* worker) {
    auto* self = static_cast<LwipPicoCyw43Platform*>(worker->user_data);
    // Not self-rescheduling: the worker runs when signal_completion() rings
    // it.
    self->events_->run_completions();
}

void LwipPicoCyw43Platform::signal_completion() {
    async_context_set_work_pending(cyw43_arch_async_context(),
                                   &completion_worker_);
}

void LwipPicoCyw43Platform::lock_completions() {
    critical_section_enter_blocking(&completion_lock_);
}

void LwipPicoCyw43Platform::unlock_completions() {
    critical_section_exit(&completion_lock_);
}

}  // namespace pico_http
