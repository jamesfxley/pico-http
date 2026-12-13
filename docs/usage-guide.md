# Using pico-http

This guide covers the firmware setup, the Linux host transport, a port to
another lwIP platform and the benchmark image. The core's own topics, such as
routes, handlers, body modes and statistics, are in [emb-http's usage
guide](https://github.com/jamesfxley/emb-http/blob/v0.1.0/docs/usage-guide.md).
[Architecture](architecture.md) explains the implementation.

## Setting up

The firmware factory, declared in
`pico_http/tcp/lwip_pico_cyw43/default_service.hpp` and linked through
`pico_http::lwip_pico_cyw43`, constructs emb-http's `HttpService` over the lwIP
transport and the Pico cyw43 glue. The application links `emb_http::core` for
the service's own headers, initialises CYW43 with `cyw43_arch_init()` and joins
a network before `start()`. The [quick start](../README.md#quick-start) covers
build inputs.

<!-- example: setting_up -->
```cpp
#include <emb_http/emb_http.hpp>
#include <pico_http/tcp/lwip_pico_cyw43/default_service.hpp>

auto server = pico_http::make_http_service();
const bool routed = server->add_route(
    "GET", "/status",
    [](const emb_http::HTTPRequestView&, emb_http::HTTPResponse& res) {
        res.set_body("ok");
        return emb_http::Disposition::COMPLETE;
    });
if (!routed) { /* the method or pattern is too long */ }
if (!server->start(80)) { /* port bind failed */ }
```

Eight fixed connection slots make `HttpService` too large for the main stack.
`make_http_service()` returns a `unique_ptr`. Construction, registration and
`start()` form the one-time initialisation budget; static and generator
requests allocate nothing afterwards (`emb_http:AR-1`).

Transport callbacks drive the server after `start()`. The main loop only needs
to remain alive. Handlers run in the async context: keep them short and never
block, or defer the response as emb-http's [usage
guide](https://github.com/jamesfxley/emb-http/blob/v0.1.0/docs/usage-guide.md#deferring-a-response)
describes. Routes, body modes, keep-alive, timeouts, limits and statistics are
documented there too.

### Wi-Fi power save

The library leaves the CYW43 power-save mode to the application. The Pico
SDK's default, `CYW43_PERFORMANCE_PM` in the SDK's `cyw43.h`, is PM2: the radio
returns to sleep at most 200 ms after Wi-Fi activity. A request that reaches a
sleeping radio is answered late, by about 100 ms and sometimes by more than
600 ms on a Pico 2 W. Sustained traffic keeps the radio awake and is not
delayed. An application that needs prompt first responses sets
`cyw43_wifi_pm(&cyw43_state, CYW43_NONE_PM)` after joining the network, as the
[bench](../examples/bench/README.md) does. The cost is current: the CYW43439
datasheet gives about 37 mA for the radio listening without power save against
about 1.3 mA on average under PM2 (DTIM1, 100 ms beacons), as design goals
rather than board measurements. A longer PM2 sleep return, set through
`cyw43_pm_value()`, lies between the two and is not measured.

## Serving from a Linux host

`PosixTransport` (`pico_http/tcp/posix/posix_transport.hpp`, target
`pico_http::posix`) serves over non-blocking POSIX sockets. The application owns
the thread: it calls `poll_once()` in a loop, and every handler and event
callback runs inside that call. The service owns the transport, so keep a
reference to it before handing it over.

<!-- example: posix_serving -->
```cpp
#include <atomic>
#include <emb_http/emb_http.hpp>
#include <memory>
#include <pico_http/tcp/posix/posix_transport.hpp>
#include <utility>

std::atomic<bool> stop_requested{false};  // set by another thread or a signal handler

auto transport = std::make_unique<pico_http::PosixTransport>();
pico_http::PosixTransport& loop = *transport;  // the service owns the transport
auto server = std::make_unique<emb_http::HttpService>(std::move(transport));
const bool routed = server->add_route(
    "GET", "/status",
    [](const emb_http::HTTPRequestView&, emb_http::HTTPResponse& res) {
        res.set_body("ok");
        return emb_http::Disposition::COMPLETE;
    });
if (!routed || !server->start(8080)) { /* the route or the port failed */ }

while (!stop_requested.load()) {
    // Sleeps for traffic, a deadline or a wake-up, at most 100 ms.
    if (loop.poll_once(100) == pico_http::PollStatus::FAILED) {
        break;
    }
}
server->stop();
```

`poll_once(timeout_ms)` waits at most the timeout, or until the nearest armed
deadline if that is sooner, then accepts connections, reads, writes and fires
expired deadlines. It returns `PollStatus::IDLE` or `ACTIVE`, `INTERRUPTED`
when a signal ended the wait (EINTR; it does not retry, so call it again),
`NOT_LISTENING` before `start()` or after `stop()`, and `FAILED` if `poll(2)`
fails or a callback called `poll_once()`. `start(0)` takes an ephemeral port,
which `bound_port()` reports.

Threading: call everything on the polling thread, including from handlers,
except `signal_completion()` and the completion lock, which any thread may use.
`HttpService::respond()` is therefore safe from a worker thread: it publishes
under the completion lock and wakes `poll_once()`, and the response is sent on
the polling thread. `signal_completion()` is also safe from a signal handler,
since it is one `write(2)` that preserves `errno`. The completion lock is a
`std::mutex`, so a handler must not call `respond()`.

The receive window and the drain close differ from the lwIP transport; the
[specification](technical-specification.md) records how (AR-16, `emb_http:TR-5`). For
the application, a peer that is slow to close, and not only one that is slow to
read, is counted as `timeout_drain`.

## Porting to another lwIP platform

For another platform running lwIP's raw API, implement `ILwipPlatform`
(`pico_http/tcp/lwip_raw/lwip_platform.hpp`) and give it to `LwipRawTransport`:
the interface supplies the lwIP lock, a millisecond and a microsecond clock, the
periodic timeout scan, the completion signal and the completion lock.
`LwipPicoCyw43Platform` in `src/tcp/lwip_pico_cyw43/` is the reference
implementation. The `pico_http::lwip_raw` target builds without the Pico SDK:
set `PICO_HTTP_LWIP_TARGET` to the target or targets that supply lwIP's core
sources, the port's `arch/` headers and `lwipopts.h`, and request it from an
installed package as `find_package(pico_http COMPONENTS lwip_raw)` (README,
Building without the Pico SDK). A firmware build always uses the SDK's lwIP,
and the same component call works against a firmware package. `lwipopts.h`
must meet the assertions in `pico_http/lwipopts_assertions.hpp`.
`tests/lwip_raw/` is a working reference: a fake `ILwipPlatform` and a raw-API
client over lwIP's loopback interface.

A stack other than lwIP needs its own `ITcpTransport`, which emb-http's [usage
guide](https://github.com/jamesfxley/emb-http/blob/v0.1.0/docs/usage-guide.md#porting-a-custom-transport-or-profile)
describes with the transport contracts, and a replacement sizing profile is
described there too. The `PICO_HTTP_PROFILE` setting selects the profile for
the core and these adapters together (README, Sizing profiles).

## The benchmark image

`examples/bench/` is a firmware image that serves emb-http's benchmark routes
over `LwipPicoCyw43Transport`. `emb_http::bench::Bench` registers the routes,
and `examples/bench/main.cpp` implements `emb_http::bench::Platform` for lwIP
and the CYW43 radio. The routes, the figures they report and how emb-http's
driver `tools/bench/bench.py` judges them are in emb-http's [usage
guide](https://github.com/jamesfxley/emb-http/blob/v0.1.0/docs/usage-guide.md#benchmarking-an-adapter)
and §11 of its specification. The [benchmark suite](../examples/bench/README.md)
says how to run the driver against this image.

The platform maps lwIP to the bench's neutral figures like this:

| Figure | Source |
|---|---|
| `uptime_ms()` | `to_ms_since_boot()`, the SDK's 64-bit based millisecond clock, which does not wrap at 71.6 minutes as `time_us_32()` does |
| `burn_cpu_us()` | `busy_wait_us()` |
| `post_init_heap_growth_bytes()`, `reset_counters()` | `emb_util::HeapWatermark`; `heap_growth_measurable()` is false in a sanitizer build and true otherwise, and a firmware build has no sanitizer |
| `free_heap_bytes()` | The linker's `__StackLimit` less `__bss_end__`, less the heap in use; absent where the allocator cannot report it |
| `lock_hold_stats()`, `receive_stats()` | `LwipPicoCyw43Transport`'s samplers, reset by `reset_counters()`; lock holds are sampled in a Debug build only, so a Release build reports zero samples |
| `transport_stats()` | `lwip_stats`: `mem` is `heap`, `MEMP_PBUF_POOL` is `rx_buffer_pool`, `MEMP_TCP_SEG` is `tx_segment_pool`, `MEMP_TCP_PCB` is `connection_pool` and `tcp` is `tcp`. The `err` count of `MEMP_PBUF`, the pool for `PBUF_ROM` headers, is `alloc_failures`, because no reported pool counts it |
| `transport_connection_capacity()` | `MEMP_NUM_TCP_PCB` |
| `retransmission_timeout_ms()` | `LWIP_TCP_RTO_TIME` |
| `info_pairs()` | `wifi_pm`, the power-management value read back after the join |
| `lock_shared_state()`, `unlock_shared_state()` | `cyw43_arch_lwip_begin()` and `cyw43_arch_lwip_end()` |

