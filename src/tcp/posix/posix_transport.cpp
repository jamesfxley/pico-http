// SPDX-License-Identifier: MIT
#include "pico_http/tcp/posix/posix_transport.hpp"

#include <asm-generic/socket.h>  // where include-cleaner finds SOL_SOCKET, SO_*
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/poll.h>  // where include-cleaner finds pollfd and POLL*
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>

#include "emb_http/config/sizing.hpp"
#include "emb_http/tcp/tcp_transport.hpp"

/// \file posix_transport.cpp
/// Transport over non-blocking POSIX sockets. The header documents the
/// threading contract and the semantics that differ from lwIP.

namespace pico_http {

namespace {

// The flag arguments of the socket calls are plain ints, so combining them
// goes through unsigned arithmetic, as the rest of the library combines flags.
constexpr int combine(int first, int second) noexcept {
    return static_cast<int>(static_cast<unsigned>(first) |
                            static_cast<unsigned>(second));
}

constexpr bool has_any(int revents, int mask) noexcept {
    return (static_cast<unsigned>(revents) & static_cast<unsigned>(mask)) != 0U;
}

// The type of pollfd::events, which the system header spells short.
using PollMask = decltype(pollfd::events);

constexpr int ACCEPT_FLAGS = combine(SOCK_NONBLOCK, SOCK_CLOEXEC);
constexpr int PIPE_FLAGS = combine(O_NONBLOCK, O_CLOEXEC);
constexpr int ERROR_EVENTS = combine(POLLERR, POLLHUP);
constexpr int READ_EVENTS = combine(POLLIN, ERROR_EVENTS);

// Bounds one wake-up drain, in bytes per read.
constexpr std::size_t WAKE_DRAIN_CHUNK = 64;

void close_fd(int& fd) noexcept {
    if (fd >= 0) {
        static_cast<void>(::close(fd));
        fd = -1;
    }
}

bool set_option(int fd, int level, int name, int value) noexcept {
    return ::setsockopt(fd, level, name, &value, sizeof value) == 0;
}

// Closing with a zero linger sends RST instead of FIN and discards unsent
// data.
void close_with_reset(int& fd) noexcept {
    if (fd >= 0) {
        const linger abort_now{.l_onoff = 1, .l_linger = 0};
        static_cast<void>(::setsockopt(fd, SOL_SOCKET, SO_LINGER, &abort_now,
                                       sizeof abort_now));
        close_fd(fd);
    }
}

// EWOULDBLOCK equals EAGAIN on Linux, the only platform this transport
// targets.
bool would_block(int error) noexcept { return error == EAGAIN; }

emb_http::DisconnectReason reason_for_error(int error) noexcept {
    return (error == ECONNRESET || error == EPIPE)
               ? emb_http::DisconnectReason::PEER_RESET
               : emb_http::DisconnectReason::ABORTED;
}

// Holds a flag set for the lifetime of the scope.
class FlagScope {
   public:
    explicit FlagScope(bool& flag) noexcept : flag_(flag) { flag_ = true; }

    ~FlagScope() { flag_ = false; }

    FlagScope(const FlagScope&) = delete;
    FlagScope& operator=(const FlagScope&) = delete;
    FlagScope(FlagScope&&) = delete;
    FlagScope& operator=(FlagScope&&) = delete;

   private:
    bool& flag_;
};

// accept4() failures that leave the connection queued, so the listener stays
// readable: no descriptor or no kernel memory.
bool leaves_connection_queued(int error) noexcept {
    return error == EMFILE || error == ENFILE || error == ENOBUFS ||
           error == ENOMEM;
}

struct AddrInfoDeleter {
    void operator()(addrinfo* info) const noexcept { ::freeaddrinfo(info); }
};

using AddrInfoPtr = std::unique_ptr<addrinfo, AddrInfoDeleter>;

// A listening socket for `family` on the wildcard address, or -1 with the
// errno of the failing call in `error`. getaddrinfo supplies the address, so
// no socket address type is cast.
int open_listener(int family, std::uint16_t port, int& error) {
    std::array<char, 8> service{};
    const auto converted = std::to_chars(
        service.data(), service.data() + service.size() - 1, port);
    *converted.ptr = '\0';

    addrinfo hints{};
    hints.ai_family = family;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = combine(AI_PASSIVE, AI_NUMERICSERV);
    addrinfo* raw = nullptr;
    if (::getaddrinfo(nullptr, service.data(), &hints, &raw) != 0) {
        error = EAFNOSUPPORT;
        return -1;
    }
    const AddrInfoPtr info(raw);

    int fd = ::socket(info->ai_family, combine(info->ai_socktype, ACCEPT_FLAGS),
                      info->ai_protocol);
    if (fd < 0) {
        error = errno;
        return -1;
    }
    const bool ready =
        (family != AF_INET6 || set_option(fd, IPPROTO_IPV6, IPV6_V6ONLY, 0)) &&
        set_option(fd, SOL_SOCKET, SO_REUSEADDR, 1) &&
        ::bind(fd, info->ai_addr, info->ai_addrlen) == 0 &&
        ::listen(fd, SOMAXCONN) == 0;
    if (!ready) {
        error = errno;
        close_fd(fd);
        return -1;
    }
    return fd;
}

// The port of a bound socket. sin_port and sin6_port both follow the address
// family field, inside the first bytes of a generic sockaddr, so a buffer that
// is too small for an IPv6 address still holds the port.
std::uint16_t local_port(int fd) noexcept {
    sockaddr address{};
    socklen_t length = sizeof address;
    if (::getsockname(fd, &address, &length) != 0) {
        return 0;
    }
    const auto high = static_cast<std::uint16_t>(
        static_cast<std::uint8_t>(address.sa_data[0]));
    const auto low = static_cast<std::uint16_t>(
        static_cast<std::uint8_t>(address.sa_data[1]));
    return static_cast<std::uint16_t>((high * 256U) + low);
}

}  // namespace

struct PosixTransport::PollSet {
    std::array<pollfd, POLL_SET_CAPACITY> fds{};
    // The connection behind fds[index + FIRST_SLOT_ENTRY].
    std::array<ConnectionId, emb_http::MAX_CONNECTIONS> ids{};
    std::size_t count = 0;

    static constexpr std::size_t WAKE_ENTRY = 0;
    static constexpr std::size_t LISTENER_ENTRY = 1;
    static constexpr std::size_t FIRST_SLOT_ENTRY = 2;
};

PosixTransport::PosixTransport() {
    std::array<int, 2> ends{-1, -1};
    if (::pipe2(ends.data(), PIPE_FLAGS) == 0) {
        wake_read_ = ends[0];
        wake_write_ = ends[1];
    }
}

// The qualified call names PosixTransport::close_server(); it cannot dispatch
// to a derived override during destruction.
PosixTransport::~PosixTransport() {
    PosixTransport::close_server();
    close_fd(wake_read_);
    close_fd(wake_write_);
}

std::uint32_t PosixTransport::clock_ms() const {
    const auto since_epoch =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch());
    // The conversion keeps the low 32 bits: the wrap emb_http:AR-7 handles.
    return static_cast<std::uint32_t>(since_epoch.count());
}

bool PosixTransport::listen(std::uint16_t port) {
    if (listen_fd_ >= 0 || wake_read_ < 0) {
        return false;
    }
    int error = 0;
    int fd = open_listener(AF_INET6, port, error);
    // Address in use and permission are the same answer for IPv4; anything
    // else means this host has no usable IPv6.
    if (fd < 0 && error != EADDRINUSE && error != EACCES) {
        fd = open_listener(AF_INET, port, error);
    }
    if (fd < 0) {
        return false;
    }
    // A bound socket has a port, so zero means getsockname() failed and the
    // caller could not learn where to connect.
    const std::uint16_t bound = local_port(fd);
    if (bound == 0) {
        close_fd(fd);
        return false;
    }
    listen_fd_ = fd;
    bound_port_ = bound;
    return true;
}

void PosixTransport::close_server() {
    close_all_clients();
    close_fd(listen_fd_);
    bound_port_ = 0;
    accept_starved_ = false;
}

void PosixTransport::close_client(ConnectionId client) {
    const CallbackScope scope(*this);
    close_client_impl(client);
    const Slot* slot = clients_.get(client);
    // A failed slot is left to service_deferred(), as in service_slot().
    if (slot != nullptr && !slot->failed) {
        write_slot(client);  // flushes, then sends FIN once the ring is empty
    }
}

std::size_t PosixTransport::send(ConnectionId client,
                                 std::span<const std::uint8_t> data) {
    Slot* slot = clients_.get(client);
    if (slot == nullptr || slot->close_pending || slot->failed ||
        slot->fd < 0) {
        return 0;
    }
    const std::size_t accepted = slot->tx.write(data);
    if (!data.empty()) {
        // The writer resumes on on_writable(), which poll_once() raises once
        // ring space is free, even if the socket takes every byte now
        // (AR-15).
        slot->writable_due = true;
    }
    int error = 0;
    flush_tx(*slot, error);
    if (error != 0) {
        // Teardown reports through callbacks, so it waits for poll_once().
        slot->failed = true;
        slot->failure = reason_for_error(error);
    }
    return accepted;
}

std::size_t PosixTransport::send_credit(ConnectionId client) const {
    const Slot* slot = clients_.get(client);
    if (slot == nullptr || slot->close_pending || slot->failed) {
        return 0;
    }
    return slot->tx.free_space();
}

void PosixTransport::consume(ConnectionId client, std::size_t bytes) {
    Slot* slot = clients_.get(client);
    if (slot == nullptr) {
        return;
    }
    // poll_once() reads the socket again once unconsumed bytes are below the
    // window (AR-16).
    slot->unconsumed -= std::min(bytes, slot->unconsumed);
}

void PosixTransport::signal_completion() {
    if (wake_write_ < 0) {
        return;
    }
    // Only async-signal-safe calls, and errno is restored for the code a
    // signal handler interrupted.
    const int saved_errno = errno;
    const std::uint8_t wake = 1;
    // A full pipe already holds a pending wake-up, so a failed write loses
    // nothing.
    const ssize_t written = ::write(wake_write_, &wake, sizeof wake);
    static_cast<void>(written);
    errno = saved_errno;
}

void PosixTransport::lock_completions() { completion_mutex_.lock(); }

void PosixTransport::unlock_completions() { completion_mutex_.unlock(); }

bool PosixTransport::wants_read(const Slot& slot) noexcept {
    if (slot.close_pending) {
        return !slot.peer_closed;  // read and discard until the peer's FIN
    }
    return slot.unconsumed < emb_http::ADVERTISED_RX_WINDOW;
}

bool PosixTransport::work_pending() const {
    for (std::size_t index = 0; index < CAPACITY; ++index) {
        const Slot* slot = clients_.get(clients_.id_at(index));
        if (slot == nullptr) {
            continue;
        }
        if (slot->failed || (slot->writable_due && !slot->close_pending &&
                             slot->tx.free_space() > 0)) {
            return true;
        }
    }
    return false;
}

int PosixTransport::wait_ms(std::uint32_t timeout_ms) const {
    if (work_pending()) {
        return 0;
    }
    std::uint32_t wait = timeout_ms;
    const auto next = timeouts_.ms_until_next(clock_ms());
    if (next.has_value()) {
        wait = std::min(wait, *next);
    }
    return static_cast<int>(
        std::min(wait, static_cast<std::uint32_t>(INT_MAX)));
}

PollStatus PosixTransport::poll_once(std::uint32_t timeout_ms) {
    if (polling_) {
        return PollStatus::FAILED;  // called from a callback
    }
    const FlagScope polling(polling_);
    if (listen_fd_ < 0) {
        return PollStatus::NOT_LISTENING;
    }
    // While descriptors are short the listener is not polled, so this call is
    // the one place that finds out whether one has been freed since.
    const bool resumed = accept_starved_ && accept_pending();

    PollSet set;
    set.fds.at(PollSet::WAKE_ENTRY) = {
        .fd = wake_read_, .events = POLLIN, .revents = 0};
    set.fds.at(PollSet::LISTENER_ENTRY) = {
        .fd = listen_fd_,
        .events = static_cast<PollMask>(accept_starved_ ? 0 : POLLIN),
        .revents = 0};
    set.count = PollSet::FIRST_SLOT_ENTRY;
    for (std::size_t index = 0; index < CAPACITY; ++index) {
        const ConnectionId id = clients_.id_at(index);
        const Slot* slot = clients_.get(id);
        if (slot == nullptr) {
            continue;
        }
        const int events = combine(wants_read(*slot) ? POLLIN : 0,
                                   slot->tx.unsent() > 0 ? POLLOUT : 0);
        set.ids.at(set.count - PollSet::FIRST_SLOT_ENTRY) = id;
        set.fds.at(set.count) = {.fd = slot->fd,
                                 .events = static_cast<PollMask>(events),
                                 .revents = 0};
        ++set.count;
    }

    const int ready = ::poll(set.fds.data(), set.count, wait_ms(timeout_ms));
    if (ready < 0) {
        return errno == EINTR ? PollStatus::INTERRUPTED : PollStatus::FAILED;
    }

    bool worked = resumed || ready > 0;
    // The pipe is drained before on_poll() runs: a completion published before
    // its signal is then either seen by on_poll() or leaves a byte for the
    // next call.
    const bool woken = has_any(set.fds.at(PollSet::WAKE_ENTRY).revents, POLLIN);
    if (woken) {
        drain_wake_pipe();
    }
    if (has_any(set.fds.at(PollSet::LISTENER_ENTRY).revents, POLLIN)) {
        accept_pending();
    }
    for (std::size_t entry = PollSet::FIRST_SLOT_ENTRY; entry < set.count;
         ++entry) {
        const int revents = set.fds.at(entry).revents;
        if (revents != 0) {
            service_slot(set.ids.at(entry - PollSet::FIRST_SLOT_ENTRY),
                         revents);
        }
    }
    worked = service_deferred() || worked;

    const std::size_t open_before = clients_.active_count();
    fire_expired_timeouts();
    worked = (clients_.active_count() != open_before) || worked;

    if (woken) {
        const CallbackScope scope(*this);
        notify_poll();
    }
    return (worked || woken) ? PollStatus::ACTIVE : PollStatus::IDLE;
}

void PosixTransport::drain_wake_pipe() const {
    std::array<std::uint8_t, WAKE_DRAIN_CHUNK> sink{};
    for (;;) {
        const ssize_t got = ::read(wake_read_, sink.data(), sink.size());
        if (got <= 0 || static_cast<std::size_t>(got) < sink.size()) {
            return;  // empty, or an error that leaves the bytes for next time
        }
    }
}

bool PosixTransport::accept_pending() {
    bool handled = false;
    // One pass per slot at most keeps a flood from holding poll_once().
    for (std::size_t attempt = 0; attempt < CAPACITY; ++attempt) {
        int fd = ::accept4(listen_fd_, nullptr, nullptr, ACCEPT_FLAGS);
        if (fd < 0) {
            const int error = errno;
            if (error == ECONNABORTED || error == EINTR) {
                continue;
            }
            // The queue is empty, or the connection stays queued and keeps the
            // listener readable until a descriptor is free.
            accept_starved_ = leaves_connection_queued(error);
            return handled;
        }
        accept_starved_ = false;
        handled = true;
        const CallbackScope scope(*this);
        const ConnectionId id = clients_.acquire();
        if (!id.valid()) {
            close_with_reset(fd);  // emb_http:RR-3: the peer sees RST
            notify_refused();      // emb_http:OR-1 refusals_slot_full
            continue;
        }
        Slot* slot = clients_.get(id);
        if (slot == nullptr || !set_option(fd, IPPROTO_TCP, TCP_NODELAY, 1)) {
            // acquire() just issued this id, so a null slot breaks the slot
            // invariant. A socket that cannot take TCP_NODELAY (AR-8) is
            // refused rather than served with Nagle on.
            clients_.release(id);
            close_with_reset(fd);
            continue;
        }
        // release_slot_resources() left the slot clean.
        slot->fd = fd;
        notify_connect(id);
    }
    return handled;
}

void PosixTransport::service_slot(ConnectionId id, int revents) {
    const CallbackScope scope(*this);
    const Slot* failed_slot = clients_.get(id);
    if (failed_slot == nullptr || failed_slot->failed) {
        // service_deferred() reports the reason send() recorded. send()
        // consumed the socket error, so a retried write here would report
        // EPIPE in its place.
        return;
    }
    if (has_any(revents, POLLOUT)) {
        write_slot(id);
    }
    const Slot* slot = clients_.get(id);
    if (slot == nullptr || !has_any(revents, READ_EVENTS)) {
        return;
    }
    if (wants_read(*slot)) {
        read_slot(id);
        return;
    }
    if (has_any(revents, ERROR_EVENTS)) {
        // Reading is held off (AR-16), so the socket error is fetched
        // directly. With no error pending the connection ends as PEER_CLOSED.
        // On Linux a held-off socket that has not failed was seen to report
        // POLLHUP only with an error pending (observed, UNCONFIRMED against
        // kernel or poll(2) documentation), so no test reaches the zero case.
        int error = 0;
        socklen_t length = sizeof error;
        static_cast<void>(
            ::getsockopt(slot->fd, SOL_SOCKET, SO_ERROR, &error, &length));
        teardown(id, error == 0 ? emb_http::DisconnectReason::PEER_CLOSED
                                : reason_for_error(error));
    }
}

void PosixTransport::read_slot(ConnectionId id) {
    Slot* slot = clients_.get(id);
    if (slot == nullptr) {
        return;
    }
    // A closing connection discards what it reads, so it may take a full
    // buffer. Otherwise at most one window is ever unconsumed, which is what
    // lets the service's receive buffer hold every delivered byte
    // (AR-16).
    const std::size_t room =
        slot->close_pending ? rx_scratch_.size()
                            : emb_http::ADVERTISED_RX_WINDOW - slot->unconsumed;
    const ssize_t got = ::recv(slot->fd, rx_scratch_.data(), room, 0);
    if (got > 0) {
        if (slot->close_pending) {
            return;
        }
        const auto count = static_cast<std::size_t>(got);
        // Counted first: the sink may consume() inside the callback.
        slot->unconsumed += count;
        notify_receive(
            id, std::span<const std::uint8_t>(rx_scratch_.data(), count));
        return;
    }
    if (got == 0) {
        if (slot->close_pending) {
            slot->peer_closed = true;
            finish_close_if_drained(id, *slot);
        } else {
            teardown(id, emb_http::DisconnectReason::PEER_CLOSED);
        }
        return;
    }
    const int error = errno;
    if (!would_block(error) && error != EINTR) {
        teardown(id, reason_for_error(error));
    }
}

void PosixTransport::write_slot(ConnectionId id) {
    Slot* slot = clients_.get(id);
    if (slot == nullptr) {
        return;
    }
    int error = 0;
    const std::size_t written = flush_tx(*slot, error);
    if (error != 0) {
        teardown(id, reason_for_error(error));
        return;
    }
    if (written > 0) {
        slot->writable_due = true;
    }
    advance_close(id);
}

// Once the ring is empty a pending close sends FIN, then waits for the peer's.
void PosixTransport::advance_close(ConnectionId id) {
    Slot* slot = clients_.get(id);
    if (slot == nullptr || !slot->close_pending) {
        return;
    }
    if (slot->tx.empty() && !slot->write_shutdown) {
        if (::shutdown(slot->fd, SHUT_WR) != 0) {
            teardown(id, reason_for_error(errno));
            return;
        }
        slot->write_shutdown = true;
    }
    finish_close_if_drained(id, *slot);
}

bool PosixTransport::service_deferred() {
    bool worked = false;
    for (std::size_t index = 0; index < CAPACITY; ++index) {
        const ConnectionId id = clients_.id_at(index);
        Slot* slot = clients_.get(id);
        if (slot == nullptr) {
            continue;
        }
        if (slot->failed) {
            const CallbackScope scope(*this);
            teardown(id, slot->failure);
            worked = true;
        } else if (slot->writable_due && !slot->close_pending &&
                   slot->tx.free_space() > 0) {
            const CallbackScope scope(*this);
            slot->writable_due = false;
            notify_writable(id, slot->tx.free_space());
            worked = true;
        }
    }
    return worked;
}

std::size_t PosixTransport::flush_tx(Slot& slot, int& error) {
    std::size_t total = 0;
    while (slot.tx.unsent() > 0) {
        const std::span<const std::uint8_t> chunk = slot.tx.peek();
        const ssize_t sent =
            ::send(slot.fd, chunk.data(), chunk.size(), MSG_NOSIGNAL);
        if (sent < 0) {
            const int failure = errno;
            if (failure == EINTR) {
                continue;
            }
            if (!would_block(failure)) {
                error = failure;
            }
            break;
        }
        const auto count = static_cast<std::size_t>(sent);
        // The kernel owns the bytes now, so they leave the ring at once.
        slot.tx.mark_sent(count);
        slot.tx.ack(count);
        total += count;
        if (count < chunk.size()) {
            break;  // the kernel buffer is full
        }
    }
    return total;
}

// The base disarms before this call and releases the slot afterwards.
void PosixTransport::release_slot_resources(ConnectionId /*client*/, Slot& slot,
                                            emb_http::DisconnectReason reason) {
    // A close that has not drained, or a peer that stopped cooperating, ends
    // with RST so the socket does not linger on unsent data.
    const bool reset = !slot.tx.empty() ||
                       reason == emb_http::DisconnectReason::ABORTED ||
                       reason == emb_http::DisconnectReason::TIMEOUT_DRAIN ||
                       reason == emb_http::DisconnectReason::TIMEOUT_WRITE;
    if (reset) {
        close_with_reset(slot.fd);
    } else {
        close_fd(slot.fd);
    }
    slot.tx.clear();
    slot.close_pending = false;
    slot.write_shutdown = false;
    slot.peer_closed = false;
    slot.writable_due = false;
    slot.failed = false;
    slot.unconsumed = 0;
}

}  // namespace pico_http
