// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>

#include "emb_http/config/sizing.hpp"
#include "emb_http/tcp/tcp_transport.hpp"
#include "emb_http/tcp/transport_base.hpp"
#include "emb_http/util/tx_ring.hpp"

/// \file posix_transport.hpp
/// Transport over non-blocking POSIX TCP sockets for Linux hosts, driven by
/// the application through poll_once() (emb_http:AR-1, emb_http:AR-4,
/// emb_http:AR-5, emb_http:AR-6, AR-15, AR-16).
///
/// The application owns the thread. It calls poll_once() in a loop, and every
/// event callback runs on that thread, inside poll_once(). The transport
/// starts no thread. Readiness comes from poll(2), and a self-pipe lets
/// another thread wake the loop (signal_completion()).
///
/// Threading contract: every ITcpTransport call except signal_completion(),
/// lock_completions() and unlock_completions() must come from the polling
/// thread, including from inside a callback. Those three may be called from
/// any thread. signal_completion() is also safe from a signal handler: it is
/// one write(2) to a non-blocking pipe and preserves errno. The completion
/// lock is a std::mutex and is not: a handler that took it could interrupt
/// the thread that holds it and deadlock, so a handler may signal but must
/// not publish a completion (HttpService::respond() takes the lock).

namespace pico_http {

class PosixTransport;

namespace detail {

/// Per-connection state of PosixTransport.
struct PosixSlot {
    /// The connected socket, or -1 when the slot is free.
    int fd = -1;
    /// Whether close_client() was called and the close waits to drain.
    bool close_pending = false;
    /// Whether shutdown(SHUT_WR) has sent our FIN after the last queued byte.
    bool write_shutdown = false;
    /// Whether the peer's FIN arrived while a close was pending.
    bool peer_closed = false;
    /// Whether the writer is owed an on_writable() once ring space is free.
    bool writable_due = false;
    /// Whether a socket error was found outside poll_once(), with its reason
    /// in `failure`; the next poll_once() tears the connection down.
    bool failed = false;
    /// The disconnect reason reported when `failed` is set.
    emb_http::DisconnectReason failure = emb_http::DisconnectReason::ABORTED;
    /// Bytes delivered through on_receive() and not yet returned by consume().
    std::size_t unconsumed = 0;
    /// Outbound bytes accepted by send() and not yet written to the socket.
    emb_http::TxRing<emb_http::TX_RING_CAPACITY> tx{};
};

}  // namespace detail

/// What one poll_once() call did.
enum class PollStatus : std::uint8_t {
    /// The wait ended with nothing to do.
    IDLE,
    /// At least one socket, timeout or wake-up was handled.
    ACTIVE,
    /// A signal interrupted poll(2) (EINTR) before anything was handled. No
    /// time is charged and nothing is lost; call poll_once() again.
    INTERRUPTED,
    /// The transport is not listening, so there is nothing to poll.
    NOT_LISTENING,
    /// poll(2) failed with an error other than EINTR, or a callback called
    /// poll_once().
    FAILED,
};

/// Transport over non-blocking POSIX sockets, for Linux hosts.
///
/// Sockets: the listener binds the IPv6 wildcard address with IPV6_V6ONLY off,
/// so it accepts IPv4 and IPv6 as lwIP's `IPADDR_TYPE_ANY` does, and falls back
/// to the IPv4 wildcard address where IPv6 is unavailable. It sets
/// SO_REUSEADDR. Every socket is non-blocking and close-on-exec. Accepted
/// sockets disable Nagle (AR-8). A write to a closed peer reports an error
/// and raises no SIGPIPE (MSG_NOSIGNAL).
///
/// Receive window and drain close: the kernel owns the TCP window, so
/// AR-16 and emb_http:TR-5 differ from the lwIP transport. The specification
/// states how (docs/technical-specification.md, AR-16 and emb_http:TR-5).
///
/// Descriptors: when accept4() fails for want of a descriptor or kernel
/// memory, the queued connection would keep the listener readable and
/// poll_once() would return at once on every call. The transport stops polling
/// the listener instead and tries to accept once at the start of each
/// poll_once(), so a call that finds nothing else to do waits its whole
/// timeout, and accepting resumes on the first call after a descriptor is
/// free. The connection waits in the kernel's backlog meanwhile.
///
/// Disconnect reasons: the peer's FIN is PEER_CLOSED; ECONNRESET and EPIPE
/// are PEER_RESET; any other socket error is ABORTED; deadlines report the
/// reason of their TimeoutKind.
class PosixTransport
    : public emb_http::tcp::TransportBase<detail::PosixSlot,
                                          ::emb_http::MAX_CONNECTIONS> {
   public:
    /// Per-connection state this transport keeps.
    using Slot = detail::PosixSlot;

    /// Creates the wake-up pipe. A transport whose pipe could not be created
    /// refuses listen().
    PosixTransport();
    ~PosixTransport() override;

    PosixTransport(const PosixTransport&) = delete;
    PosixTransport& operator=(const PosixTransport&) = delete;
    PosixTransport(PosixTransport&&) = delete;
    PosixTransport& operator=(PosixTransport&&) = delete;

    /// Bind the wildcard address on `port` and start listening; port 0 takes
    /// an ephemeral port that bound_port() then reports. Returns false when
    /// already listening, when the wake-up pipe is missing or when the socket
    /// cannot be bound. Allocates only here, never in steady state
    /// (emb_http:AR-1).
    bool listen(std::uint16_t port) override;

    /// The port the listener is bound to, or 0 when not listening.
    [[nodiscard]] std::uint16_t bound_port() const noexcept {
        return bound_port_;
    }

    /// Wait at most `timeout_ms` milliseconds, or until the nearest armed
    /// deadline if that is sooner, then accept connections, read, write, fire
    /// expired deadlines and, if signal_completion() was called, call
    /// on_poll(). A zero timeout polls without waiting. Callbacks run before
    /// it returns. A callback must not call poll_once(): a call made from one
    /// returns FAILED and does nothing else.
    ///
    /// EINTR: a signal that interrupts the wait makes the call return
    /// INTERRUPTED at once; it does not retry, so a handler that sets a stop
    /// flag ends the loop promptly. Allocates nothing (emb_http:AR-1).
    PollStatus poll_once(std::uint32_t timeout_ms);

    /// Close the listener and end every connection.
    void close_server() override;
    /// Flushes the ring, then completes the close as the class comment
    /// describes. A stale id is inert.
    void close_client(ConnectionId client) override;
    /// Copies up to the ring's free space; the rest is refused, never dropped.
    /// The bytes are written to the socket at once if it accepts them,
    /// otherwise when poll_once() finds it writable. After a send that took
    /// bytes, on_writable() follows from poll_once() once ring space is free.
    std::size_t send(ConnectionId client,
                     std::span<const std::uint8_t> data) override;
    /// The ring's free space; zero for a stale id or a closing connection.
    [[nodiscard]] std::size_t send_credit(ConnectionId client) const override;
    /// Return `bytes` of receive credit; see the class comment (AR-16).
    void consume(ConnectionId client, std::size_t bytes) override;

    /// Wake poll_once() and have it call on_poll(). Callable from any thread
    /// and from a signal handler. It does not block or allocate: it writes one
    /// byte to the wake-up pipe, and a full pipe means a wake-up is already
    /// pending. Must not run after the destructor starts (emb_http:AR-9).
    void signal_completion() override;
    /// Take the completion lock, a std::mutex valid for the transport's
    /// lifetime. Not usable from a signal handler.
    void lock_completions() override;
    /// Release the completion lock.
    void unlock_completions() override;

   protected:
    // --- TransportBase hooks ------------------------------------------------

    /// Monotonic milliseconds, wrapping at 32 bits (emb_http:AR-7).
    [[nodiscard]] std::uint32_t clock_ms() const override;

    /// A pending close is complete once the ring is empty and the peer has
    /// closed its side after our FIN.
    [[nodiscard]] bool slot_drained(const Slot& slot) const override {
        return slot.tx.empty() && slot.write_shutdown && slot.peer_closed;
    }

    /// Mark the slot as closing once its ring drains.
    void set_close_pending(Slot& slot) override { slot.close_pending = true; }

    /// Close the slot's socket, with a reset when bytes are unsent or the
    /// reason is an abort or a write or drain timeout, and clear the slot.
    void release_slot_resources(ConnectionId client, Slot& slot,
                                emb_http::DisconnectReason reason) override;

   private:
    /// The descriptors poll(2) is given: the wake-up pipe, the listener and
    /// one per connection.
    static constexpr std::size_t POLL_SET_CAPACITY =
        emb_http::MAX_CONNECTIONS + 2;

    /// The set built for one poll(2) call, with the connection each entry
    /// stands for so a slot reused during the call is not misread.
    struct PollSet;

    [[nodiscard]] static bool wants_read(const Slot& slot) noexcept;
    [[nodiscard]] bool work_pending() const;
    [[nodiscard]] int wait_ms(std::uint32_t timeout_ms) const;

    void drain_wake_pipe() const;
    /// Accept what is queued, up to one pass per slot. Returns whether it
    /// accepted or refused at least one connection.
    bool accept_pending();
    void service_slot(ConnectionId id, int revents);
    void read_slot(ConnectionId id);
    void write_slot(ConnectionId id);
    void advance_close(ConnectionId id);
    bool service_deferred();

    /// Write ring bytes to the socket. Returns bytes written and sets `error`
    /// to the errno of a failure, or zero.
    static std::size_t flush_tx(Slot& slot, int& error);

    int listen_fd_ = -1;
    int wake_read_ = -1;
    int wake_write_ = -1;
    std::uint16_t bound_port_ = 0;
    /// Whether accept4() last failed for want of a descriptor or memory.
    bool accept_starved_ = false;
    /// Whether poll_once() is running, which makes a call from a callback
    /// detectable.
    bool polling_ = false;
    std::mutex completion_mutex_;
    /// One shared read buffer: the borrowed span of on_receive() is valid for
    /// that call only, and callbacks never nest.
    std::array<std::uint8_t, emb_http::ADVERTISED_RX_WINDOW> rx_scratch_{};
};

}  // namespace pico_http
