// SPDX-License-Identifier: MIT
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <span>
#include <string_view>

// cyw43.h declares the power-management calls and cyw43_ll.h the security
// constants; neither has a C++ linkage guard, which pico/cyw43_arch.h
// supplies when it includes them.
extern "C" {
#include "cyw43.h"
#include "cyw43_ll.h"
}

#include "emb_http/bench/bench.hpp"
#include "emb_http/bench/platform.hpp"
#include "emb_http/http/http_service.hpp"
#include "emb_util/heap/heap_watermark.hpp"
#include "hardware/timer.h"
#include "lwip/ip4_addr.h"
#include "lwip/memp.h"
#include "lwip/netif.h"
#include "lwip/stats.h"
#include "lwipopts.h"
#include "pico/cyw43_arch.h"
#include "pico/stdio.h"
// misc-include-cleaner: pico/stdlib.h supplies board constants and
// tight_loop_contents through headers that cannot stand alone.
// NOLINTNEXTLINE(misc-include-cleaner)
#include "pico/stdlib.h"
#include "pico/time.h"
#include "pico_http/tcp/lwip_pico_cyw43/lwip_pico_cyw43_transport.hpp"
#include "pico_logging/logging/logging.hpp"

/// \file main.cpp
/// Benchmark firmware: emb-http's benchmark routes (emb_http:AR-14) over
/// LwipPicoCyw43Transport. The routes and the figures they report are
/// emb-http's; this file supplies the lwIP and CYW43 side through
/// emb_http::bench::Platform. The suite is described in README.md.

using emb_http::HttpService;
using pico_http::LwipPicoCyw43Transport;

namespace {

constexpr uint16_t HTTP_PORT = 80;
constexpr uint32_t HEARTBEAT_INTERVAL_MS = 500;
// The main-loop poll period in ms must stay small beside the deferred work,
// or it dominates measured deferral latency.
constexpr uint32_t LOOP_POLL_MS = 1;
constexpr uint32_t STARTUP_FAILURE_BLINK_MS = 50;

// Linker bounds provide the free-heap estimate.
extern "C" {
// bugprone-reserved-identifier, readability-identifier-naming: the SDK linker
// script fixes __StackLimit.
// NOLINTNEXTLINE(bugprone-reserved-identifier,readability-identifier-naming)
extern char __StackLimit;
// bugprone-reserved-identifier, readability-identifier-naming: the SDK linker
// script fixes __bss_end__.
// NOLINTNEXTLINE(bugprone-reserved-identifier,readability-identifier-naming)
extern char __bss_end__;
}

// CMake supplies the build identity that /info reports (emb_http:OR-4). Each
// text is at most Platform::MAX_INFO_TEXT_BYTES bytes.
constexpr std::string_view BUILD_VERSION = PICO_HTTP_BENCH_VERSION;
constexpr std::string_view BUILD_BOARD = PICO_HTTP_BENCH_BOARD;
constexpr std::string_view BUILD_PROFILE = PICO_HTTP_BENCH_PROFILE;
constexpr std::string_view BUILD_TYPE = PICO_HTTP_BENCH_BUILD_TYPE;
constexpr std::size_t MAX_TEXT = emb_http::bench::Platform::MAX_INFO_TEXT_BYTES;
static_assert(BUILD_VERSION.size() <= MAX_TEXT &&
                  BUILD_BOARD.size() <= MAX_TEXT &&
                  BUILD_PROFILE.size() <= MAX_TEXT &&
                  BUILD_TYPE.size() <= MAX_TEXT,
              "a build identity text is longer than /info allows");

// The Wi-Fi power-management value read back after the join is one of a run's
// conditions, so /info reports it under this key.
constexpr std::string_view WIFI_PM_KEY = "wifi_pm";
static_assert(WIFI_PM_KEY.size() <=
                  emb_http::bench::Platform::MAX_INFO_KEY_BYTES,
              "the wifi_pm key is longer than /info allows");

emb_http::bench::PoolStats pool_stats(const struct stats_mem& pool) {
    return {.avail = pool.avail,
            .used = pool.used,
            .max = pool.max,
            .err = pool.err};
}

/// The benchmark platform over lwIP and the CYW43 driver. Every member that
/// reads lwIP's state runs in the async context, inside a request handler, so
/// it needs no lock; lock_shared_state() serves the main loop.
class LwipBenchPlatform final : public emb_http::bench::Platform {
   public:
    /// wifi_pm is the power-management value read back after the join.
    explicit LwipBenchPlatform(uint32_t wifi_pm)
        : info_pairs_{{{.key = WIFI_PM_KEY, .value = wifi_pm}}} {}

    /// Begin heap-growth tracking. Call it once the service is constructed,
    /// its routes are registered and it has started (emb_http:AR-1).
    void arm_heap_growth_tracking() { heap_.arm(); }

    [[nodiscard]] std::uint32_t uptime_ms() const override {
        return to_ms_since_boot(get_absolute_time());
    }

    // The SDK wait handles timer wrap (emb_http:AR-7).
    void burn_cpu_us(std::uint32_t microseconds) override {
        busy_wait_us(microseconds);
    }

    void reset_counters() override {
        LwipPicoCyw43Transport::reset_lock_hold_stats();
        LwipPicoCyw43Transport::reset_receive_stats();
        arm_heap_growth_tracking();
    }

    [[nodiscard]] emb_http::bench::BuildIdentity identity() const override {
        return {.version = BUILD_VERSION,
                .board = BUILD_BOARD,
                .profile = BUILD_PROFILE,
                .build_type = BUILD_TYPE};
    }

    // The linker bounds the heap region and the allocator reports the part in
    // use.
    [[nodiscard]] std::optional<std::uint32_t> free_heap_bytes()
        const override {
        if (!emb_util::HeapWatermark::measuring()) {
            return std::nullopt;  // the allocator cannot report what is in use
        }
        // clang-analyzer-security.PointerSub: the linker symbols bound one
        // heap region, which the analyser cannot infer.
        // NOLINTNEXTLINE(clang-analyzer-security.PointerSub)
        const auto region = &__StackLimit - &__bss_end__;
        const auto total = static_cast<std::uint32_t>(region);
        return total - static_cast<std::uint32_t>(
                           emb_util::HeapWatermark::in_use_bytes());
    }

    // A firmware build has no sanitizer, so its allocator reports its use.
    [[nodiscard]] bool heap_growth_measurable() const override {
        return emb_util::HeapWatermark::measuring();
    }

    [[nodiscard]] std::uint32_t post_init_heap_growth_bytes() const override {
        return static_cast<std::uint32_t>(heap_.growth_bytes());
    }

    // LWIP_STATS supplies the pools and the TCP counters. The MEMP_PBUF pool
    // holds the PBUF_ROM headers of the zero-copy sends and has no neutral
    // field, so its failed allocations are what alloc_failures counts.
    [[nodiscard]] emb_http::bench::TransportStats transport_stats()
        const override {
        const struct stats_proto& tcp = lwip_stats.tcp;
        return {.alloc_failures = lwip_stats.memp[MEMP_PBUF]->err,
                .rx_buffer_pool = pool_stats(*lwip_stats.memp[MEMP_PBUF_POOL]),
                .tx_segment_pool = pool_stats(*lwip_stats.memp[MEMP_TCP_SEG]),
                .connection_pool = pool_stats(*lwip_stats.memp[MEMP_TCP_PCB]),
                .heap = pool_stats(lwip_stats.mem),
                .tcp = emb_http::bench::TcpCounters{.xmit = tcp.xmit,
                                                    .recv = tcp.recv,
                                                    .drop = tcp.drop,
                                                    .memerr = tcp.memerr}};
    }

    // Lock holds are sampled in a Debug build only; a Release build reports
    // zero samples (emb_http:AR-3).
    [[nodiscard]] emb_http::bench::LockHoldStats lock_hold_stats()
        const override {
        const LwipPicoCyw43Transport::LockHoldStats lock =
            LwipPicoCyw43Transport::lock_hold_stats();
        return {.samples = lock.samples,
                .within_500us = lock.within_500us,
                .max_us = lock.max_us};
    }

    [[nodiscard]] emb_http::bench::ReceiveStats receive_stats() const override {
        const LwipPicoCyw43Transport::ReceiveStats receive =
            LwipPicoCyw43Transport::receive_stats();
        return {.samples = receive.samples,
                .within_1ms = receive.within_1ms,
                .max_us = receive.max_us,
                .total_within_1ms = receive.total_within_1ms,
                .total_max_us = receive.total_max_us};
    }

    [[nodiscard]] std::optional<std::uint32_t> transport_connection_capacity()
        const override {
        return static_cast<std::uint32_t>(MEMP_NUM_TCP_PCB);
    }

    // The driver uses the configured initial RTO for its send-gap expectation
    // (emb_http:PR-9).
    [[nodiscard]] std::optional<std::uint32_t> retransmission_timeout_ms()
        const override {
        return static_cast<std::uint32_t>(LWIP_TCP_RTO_TIME);
    }

    [[nodiscard]] std::span<const emb_http::bench::InfoPair> info_pairs()
        const override {
        return info_pairs_;
    }

    // The async-context lock keeps the transport's callbacks from pre-empting
    // the main loop's access to the deferred-work table.
    void lock_shared_state() override { cyw43_arch_lwip_begin(); }

    void unlock_shared_state() override { cyw43_arch_lwip_end(); }

   private:
    // The heap tracker samples post-init growth (emb_http:AR-1,
    // emb_util:MR-1). HeapWatermark is a single-threaded diagnostic, so its
    // callers run in the async context or hold the async-context lock
    // (lock_shared_state()), which excludes the callbacks.
    emb_util::HeapWatermark heap_;
    std::array<emb_http::bench::InfoPair, 1> info_pairs_;
};

void blink_forever(uint32_t interval_ms) {
    bool led_on = false;
    while (true) {
        // misc-include-cleaner: pico/stdlib.h supplies the CYW43 board
        // constant.
        // NOLINTNEXTLINE(misc-include-cleaner)
        cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, led_on);
        led_on = !led_on;
        sleep_ms(interval_ms);
    }
}

// Returns the power management value read back once power save is off.
uint32_t connect_wifi() {
    // PICO_HTTP_WIFI_SSID is a compile definition and is empty only in an
    // unconfigured build, which is the build clang-tidy sees. Reading that as a
    // redundant initialiser and dropping it leaves SSID permanently empty, so
    // the guard below always fires and the firmware blinks instead of ever
    // joining. NOLINTNEXTLINE(readability-redundant-string-init)
    constexpr std::string_view SSID = PICO_HTTP_WIFI_SSID;
    constexpr uint32_t CONNECT_TIMEOUT_MS = 30000;
    constexpr uint32_t ERROR_BLINK_MS = 100;

    if (SSID.empty()) {
        PICO_LOG_ERROR << "PICO_HTTP_WIFI_SSID is empty. Configure with: "
                          "cmake -B build-firmware -DPICO_HTTP_WIFI_SSID=... "
                          "-DPICO_HTTP_WIFI_PASSWORD=...";
        blink_forever(ERROR_BLINK_MS);
    }

    cyw43_arch_enable_sta_mode();
    PICO_LOG_INFO << "Connecting to Wi-Fi SSID '" << SSID << "'...";

    const auto auth = CYW43_AUTH_WPA2_AES_PSK;
    while (cyw43_arch_wifi_connect_timeout_ms(PICO_HTTP_WIFI_SSID,
                                              PICO_HTTP_WIFI_PASSWORD, auth,
                                              CONNECT_TIMEOUT_MS) != 0) {
        PICO_LOG_WARN << "Wi-Fi connect failed, retrying...";
    }

    // baselines/README.md gives the reason for running with power save off.
    // The driver ignores the chip's answer to both calls, so only the value
    // read back shows whether the mode took.
    uint32_t pm_mode = 0;
    if (cyw43_wifi_pm(&cyw43_state, CYW43_NONE_PM) != 0 ||
        cyw43_wifi_get_pm(&cyw43_state, &pm_mode) != 0 ||
        pm_mode != CYW43_NONE_PM) {
        PICO_LOG_ERROR << "Wi-Fi power save could not be turned off";
        blink_forever(ERROR_BLINK_MS);
    }

    cyw43_arch_lwip_begin();
    const char* ip = ip4addr_ntoa(netif_ip4_addr(netif_default));
    cyw43_arch_lwip_end();
    PICO_LOG_INFO << "Wi-Fi connected, IP address: " << ip
                  << ", power management mode: " << pm_mode;
    return pm_mode;
}

}  // namespace

int main() {
    stdio_init_all();

    if (cyw43_arch_init() != 0) {
        std::puts("Wi-Fi/BT chip init failed");
        return -1;
    }

    LwipBenchPlatform platform(connect_wifi());

    // The inline connection buffers make HttpService too large for the main
    // stack, and the bench's scratch buffer and work table would take much of
    // what is left.
    auto server = std::make_unique<HttpService>(
        std::make_unique<LwipPicoCyw43Transport>());
    auto bench = std::make_unique<emb_http::bench::Bench>(*server, platform);
    if (!bench->register_routes()) {
        PICO_LOG_ERROR << "A route was rejected: pattern exceeds the table's "
                          "fixed capacity";
        blink_forever(STARTUP_FAILURE_BLINK_MS);
    }

    if (!server->start(HTTP_PORT)) {
        PICO_LOG_ERROR << "Failed to start HTTP server on port " << HTTP_PORT;
        blink_forever(STARTUP_FAILURE_BLINK_MS);
    }
    PICO_LOG_INFO << "Benchmark server listening on port " << HTTP_PORT;

    // Heap tracking begins after service construction and route registration
    // (emb_http:AR-1). The service is already listening, so a request handler
    // may run in the async context and read the tracker: the main loop arms
    // it under the lock that excludes the callbacks.
    platform.lock_shared_state();
    platform.arm_heap_growth_tracking();
    platform.unlock_shared_state();

    bool led_on = false;
    uint32_t last_toggle = to_ms_since_boot(get_absolute_time());
    while (true) {
        const uint32_t now = to_ms_since_boot(get_absolute_time());
        if (now - last_toggle >= HEARTBEAT_INTERVAL_MS) {
            led_on = !led_on;
            cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, led_on);
            last_toggle = now;
        }
        // The main loop completes deferred work outside the async callback
        // (emb_http:AR-9).
        bench->poll();
        sleep_ms(LOOP_POLL_MS);
    }
}
