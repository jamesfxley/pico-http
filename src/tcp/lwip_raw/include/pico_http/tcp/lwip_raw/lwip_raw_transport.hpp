// SPDX-License-Identifier: MIT
#pragma once

#include <lwip/err.h>

#include <cstddef>
#include <cstdint>
#include <span>

#include "emb_http/config/sizing.hpp"
#include "emb_http/tcp/tcp_transport.hpp"
#include "emb_http/tcp/transport_base.hpp"
#include "emb_http/util/tx_ring.hpp"
#include "pico_http/tcp/lwip_raw/lwip_platform.hpp"

// readability-identifier-naming: the forward-declared type names belong to
// lwIP.
// NOLINTNEXTLINE(readability-identifier-naming)
struct tcp_pcb;
// readability-identifier-naming: pbuf is an lwIP type.
// NOLINTNEXTLINE(readability-identifier-naming)
struct pbuf;

/// \file lwip_raw_transport.hpp
/// Raw-TCP transport over the lwIP callback API with fixed slots
/// (emb_http:AR-1). It reaches the platform only through ILwipPlatform. Each
/// callback argument names its slot, including tcp_err after the PCB is freed.
/// Sends retain ring bytes until ACK; consume() returns receive credit
/// (emb_http:AR-2, emb_http:AR-5, emb_http:AR-6, AR-15, AR-16).

namespace pico_http {

class LwipRawTransport;

namespace detail {

/// Per-connection transport state. `owner` lets a raw lwIP callback, whose arg
/// is this slot, reach the transport; `index` is the slot's physical position.
struct LwipSlot {
    /// The lwIP protocol control block, or nullptr when the slot is free.
    tcp_pcb* pcb = nullptr;
    /// The transport owning this slot, so a raw lwIP callback can reach it.
    LwipRawTransport* owner = nullptr;
    /// The slot's physical position in the table.
    std::uint8_t index = 0;
    /// Whether a close is waiting for the outbound data to drain.
    bool close_pending = false;
    /// Outbound bytes staged for this connection, handed to lwIP without a
    /// copy.
    emb_http::TxRing<emb_http::TX_RING_CAPACITY> tx{};
};

}  // namespace detail

/// Transport over raw lwIP. The platform supplies the stack lock, the clocks,
/// the periodic scan and the completion path, and must outlive the transport.
class LwipRawTransport
    : public emb_http::tcp::TransportBase<detail::LwipSlot,
                                          ::emb_http::MAX_CONNECTIONS>,
      private ILwipPlatformEvents {
   public:
    /// Per-connection state this transport keeps.
    using Slot = detail::LwipSlot;

    /// Debug lock-hold counts; within_500us / samples >= 0.99 establishes the
    /// p99 bound (emb_http:AR-3).
    struct LockHoldStats {
        /// Total lock spans timed.
        std::uint32_t samples;
        /// Spans that held the lock for 500 us or less.
        std::uint32_t within_500us;
        /// The worst hold observed, in microseconds.
        std::uint32_t max_us;
    };

    /// Lock-hold counts, all zero in Release. Read from the async context
    /// that writes them.
    static LockHoldStats lock_hold_stats() noexcept;
    /// Discard the sample and start a fresh measurement window. Call from the
    /// async context, as lock_hold_stats().
    static void reset_lock_hold_stats() noexcept;

    /// Receive-callback timing in every build type (emb_http:PR-2).
    /// Processing ends at the first send or callback return. Total includes
    /// the full callback. Split requests contribute several samples; deferred
    /// completion is outside them (emb_http:AR-9).
    struct ReceiveStats {
        /// Receive callbacks timed.
        std::uint32_t samples;
        /// Callbacks whose processing took 1 ms or less.
        std::uint32_t within_1ms;
        /// The longest processing observed, in microseconds.
        std::uint32_t max_us;
        /// Callbacks that took 1 ms or less in total.
        std::uint32_t total_within_1ms;
        /// The longest whole callback observed, in microseconds.
        std::uint32_t total_max_us;
    };

    /// The receive-callback sample so far. Call from the async context (a
    /// route handler), which the callbacks that write it also run in.
    static ReceiveStats receive_stats() noexcept;
    /// Discard the sample and start a fresh measurement window. Call from the
    /// async context, as receive_stats().
    static void reset_receive_stats() noexcept;

    /// A transport using `platform` for every service it needs. The platform
    /// must outlive the transport.
    explicit LwipRawTransport(ILwipPlatform& platform);
    ~LwipRawTransport() override;

    LwipRawTransport(const LwipRawTransport&) = delete;
    LwipRawTransport& operator=(const LwipRawTransport&) = delete;
    LwipRawTransport(LwipRawTransport&&) = delete;
    LwipRawTransport& operator=(LwipRawTransport&&) = delete;

    /// Listen on `port` through the platform; false if the stack refuses it.
    bool listen(std::uint16_t port) override;
    /// Stop listening and end every connection.
    void close_server() override;
    /// The override takes the stack lock before the shared drain-close path.
    /// Timeout operations already run in the async context.
    void close_client(ConnectionId client) override;
    /// Copy up to the ring's free space and hand it to lwIP without copying;
    /// returns the bytes accepted.
    std::size_t send(ConnectionId client,
                     std::span<const std::uint8_t> data) override;
    /// The ring's free space; zero for a stale id.
    [[nodiscard]] std::size_t send_credit(ConnectionId client) const override;
    /// Return `bytes` of receive-window credit with `tcp_recved()` (AR-16).
    void consume(ConnectionId client, std::size_t bytes) override;
    // The HTTP layer arms idle deadlines through arm_timeout(); the idle hint
    // needs no override (emb_http:TR-3).

    /// Signals the platform's completion path from any context, including an
    /// ISR (emb_http:AR-9).
    void signal_completion() override;
    /// Take the platform's completion lock.
    void lock_completions() override;
    /// Release the platform's completion lock.
    void unlock_completions() override;

   protected:
    // --- TransportBase hooks ------------------------------------------------
    /// The platform's millisecond clock.
    [[nodiscard]] std::uint32_t clock_ms() const override {
        return platform_.now_ms();
    }

    /// A pending close is complete once the ring is empty.
    [[nodiscard]] bool slot_drained(const Slot& slot) const override {
        return slot.tx.empty();
    }

    /// Mark the slot as closing once its ring drains.
    void set_close_pending(Slot& slot) override { slot.close_pending = true; }

    /// Detach the callbacks and close or abort the PCB (see Connection
    /// teardown in the architecture guide).
    void release_slot_resources(ConnectionId client, Slot& slot,
                                emb_http::DisconnectReason reason) override;

   private:
    // lwIP raw callbacks. `arg` is the transport for accept, else the Slot*.
    static err_t accept_callback(void* arg, tcp_pcb* new_pcb, err_t err);
    static err_t recv_callback(void* arg, tcp_pcb* pcb, pbuf* head, err_t err);
    static err_t sent_callback(void* arg, tcp_pcb* pcb, std::uint16_t len);
    static err_t poll_callback(void* arg, tcp_pcb* pcb);
    static void error_callback(void* arg, err_t err);

    // ILwipPlatformEvents. Both run on the platform's lwIP-safe context.
    void run_timeout_scan() override;
    void run_completions() override;

    static constexpr std::uint32_t TIMEOUT_SCAN_INTERVAL_MS = 100;

    static void flush_tx(Slot& slot);

    // Only a self-abort inside the active PCB callback is latched so
    // consume_abort() returns ERR_ABRT. An external abort leaves no pointer
    // that could alias a reused PCB.
    err_t consume_abort(tcp_pcb* pcb) noexcept;

    ILwipPlatform& platform_;
    tcp_pcb* server_pcb_ = nullptr;
    tcp_pcb* aborted_pcb_ = nullptr;
    // The active callback PCB, or nullptr outside callbacks. Self-abort must
    // return ERR_ABRT; external abort must not latch aborted_pcb_.
    tcp_pcb* callback_pcb_ = nullptr;
    // The timed receive callback and its first-send timestamp (emb_http:PR-2).
    bool timing_receive_ = false;
    bool receive_sent_ = false;
    std::uint32_t first_send_us_ = 0;
};

}  // namespace pico_http
