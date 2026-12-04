// SPDX-License-Identifier: MIT
// The lwip_raw component of an installed package, linked to the lwIP of the
// consumer. Constructing the transport and listening reaches lwIP's TCP code,
// so a link without the consumer's lwIP fails.
#include <lwip/init.h>

#include <cstdint>
#include <cstdio>

#include "pico_http/tcp/lwip_raw/lwip_platform.hpp"
#include "pico_http/tcp/lwip_raw/lwip_raw_transport.hpp"

// lwIP's NO_SYS port asks the application for a clock and a random source.
extern "C" std::uint32_t sys_now(void) { return 0; }

extern "C" unsigned int lwip_port_rand(void) { return 1; }

namespace {

constexpr std::uint16_t PORT = 8080;
constexpr std::uint32_t SCAN_INTERVAL_MS = 100;

// A single-threaded platform that records what the transport asks of it.
class ConsumerPlatform final : public pico_http::ILwipPlatform {
   public:
    void lock_stack() override {}

    void unlock_stack() override {}

    [[nodiscard]] std::uint32_t now_ms() const override { return 0; }

    [[nodiscard]] std::uint32_t now_us() const override { return 0; }

    void start_scheduling(pico_http::ILwipPlatformEvents& /*events*/,
                          std::uint32_t scan_interval_ms) override {
        scan_interval_ms_ = scan_interval_ms;
        scheduling_ = true;
    }

    void stop_scheduling() override { scheduling_ = false; }

    void signal_completion() override {}

    void lock_completions() override {}

    void unlock_completions() override {}

    [[nodiscard]] bool scheduling() const { return scheduling_; }

    [[nodiscard]] std::uint32_t scan_interval_ms() const {
        return scan_interval_ms_;
    }

   private:
    bool scheduling_ = false;
    std::uint32_t scan_interval_ms_ = 0;
};

}  // namespace

int main() {
    lwip_init();
    ConsumerPlatform platform;
    pico_http::LwipRawTransport transport(platform);

    // Listening allocates a TCP control block from the consumer's lwIP.
    if (!transport.listen(PORT) || !platform.scheduling() ||
        platform.scan_interval_ms() != SCAN_INTERVAL_MS) {
        std::puts("the lwip_raw component did not listen over lwIP");
        return 1;
    }
    transport.close_server();
    if (platform.scheduling()) {
        std::puts("the lwip_raw component did not stop scheduling");
        return 1;
    }
    return 0;
}
