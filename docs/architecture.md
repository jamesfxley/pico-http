# pico-http Architecture

This guide describes the adapters in this repository: the lwIP raw-API
transport, its Pico cyw43 platform, the POSIX transport, the application
configuration they require and the benchmark image. The portable core, meaning
the HTTP service, parser, slot table, deadline scheduler, `TxRing`, sizing
configuration and `FakeTcpTransport`, is documented in
[emb-http's architecture](https://github.com/jamesfxley/emb-http/blob/v0.1.1/docs/architecture.md).
Requirement IDs of this repository refer to the
[technical specification](technical-specification.md); `emb_http:` IDs are
emb-http's at v0.1.1 (EN-02.8).

```
             handlers (your code)
                    │
   ┌────────────────▼─────────────────────┐
   │ emb_http::HttpService                │  routing · parsing · responses ·
   │                                      │  keep-alive · timeouts · statistics
   └────────────────┬─────────────────────┘
                    │  emb_http::tcp::ITcpTransport (no lwIP types)
   ┌────────────────▼─────────────────────┐
   │ emb_http::tcp::TransportBase         │  ConnectionId · SlotTable ·
   │                                      │  TimeoutScheduler
   ├──────────────────────────────────────┤
   │ LwipRawTransport  src/tcp/lwip_raw/  │  lwIP raw API; the platform
   │   uses ILwipPlatform                 │  supplies lock, clocks, scan
   │                                      │  and completion path
   │ LwipPicoCyw43Platform                │  firmware: cyw43_arch, async
   │   src/tcp/lwip_pico_cyw43/           │  context, NO_SYS=1
   │ PosixTransport    src/tcp/posix/     │  Linux host: POSIX sockets,
   │                                      │  poll(2) + self-pipe, app thread
   └──────────────────────────────────────┘

   src/lwipopts/ what is required of the application's lwipopts.h
   src/lwipopts_reference/
                 a reference configuration meeting it
```

The three transports derive from emb-http's `TransportBase` and implement
`ITcpTransport`. The core owns slot counts, buffer sizes, header caps and
parser limits; this repository's targets link `emb_http::config`, so the
adapters and the service share one layout. `PICO_HTTP_PROFILE` selects it
(see the [README](../README.md#sizing-profiles)). The application owns lwIP
configuration; the reference module supplies an example (AR-10).
Compile-time assertions in `src/lwipopts/` and `lwip_raw_transport.cpp` bind
the profile's sizes to lwIP options, and the advertised receive window must
equal `TCP_WND`.

`PosixTransport` has no lwIP dependency. `LwipRawTransport` builds without the
Pico SDK, so host tests run it over lwIP's loopback interface with a fake
`ILwipPlatform` (`tests/lwip_raw/`). Its Pico glue, and the transport on the
device's network path, require hardware tests.

## Connection identity and slots

`emb_http::ConnectionId` packs an 8-bit slot, 16-bit generation and 8-bit tag
(`emb_http:AR-4`). `SlotTable` stores fixed connection slots and advances the
generation on release. The transport slot (`LwipRawTransport::Slot`) holds the
`tcp_pcb*`, a `TxRing` and drain-close state; raw PCB pointers do not cross the
public interface. A connection beyond `MAX_CONNECTIONS` receives TCP RST before
HTTP state is created (`emb_http:RR-3`), and `on_refused` increments
`refusals_slot_full`.

## POSIX transport

`PosixTransport` (`src/tcp/posix/`) implements `ITcpTransport` over sockets on
a Linux host, on `TransportBase` like `LwipRawTransport`. It starts no thread.
The application calls `poll_once()`, which builds a `poll(2)` set on the stack
from the wake-up pipe, the listener and the live slots, sleeps until the
nearest deadline or the caller's timeout, then services what is ready under a
`CallbackScope` per unit of work. All callbacks run there.

- Slots hold the socket, the TX ring and the unconsumed-byte count. The ring
  keeps bytes the kernel has not yet taken; a successful `send(2)` releases
  them at once, because the kernel owns them from then.
- `send()` copies into the ring, writes through at once, and sets a flag so
  that `poll_once()` raises `on_writable()` when ring space is free. A write
  error found inside `send()` marks the slot failed instead of tearing it down,
  so no disconnect callback can run inside `send()`; the next `poll_once()`
  reports it.
- The RX window is the slot's unconsumed-byte count (AR-16). One buffer shared
  by all slots serves every read, since `on_receive()` borrows its span.
- A drain close is `shutdown(SHUT_WR)` after the ring empties, then reading
  and discarding until the peer's FIN (`emb_http:TR-5`). This repository's specification states how both differ from lwIP (AR-16, `emb_http:TR-5`).
- `signal_completion()` writes one byte to a non-blocking self-pipe. `poll_once()`
  drains the pipe before `on_poll()`, so a completion published before its
  signal is either seen by that `on_poll()` or leaves a byte for the next call
  (`emb_http:AR-9`). The completion lock is a `std::mutex`.
- The clock is a `TransportBase` hook, so host tests replace it to move
  time without sleeping.

Host tests run it over loopback sockets with a real peer socket
(`tests/posix/`).

## Connection teardown

Peer FIN, peer RST, timeouts, drained close and `close_server()` all reach
`TransportBase::teardown()`. It disarms the deadline, releases stack
resources, advances the slot generation and reports a typed disconnect reason.
Two callback rules govern the lwIP release path:

- The PCB is already freed when `tcp_err` runs. The callback clears the slot
  pointer before teardown. The callback argument names the slot, giving
  constant-time access to connection state.
- A callback that aborts its own PCB must return `ERR_ABRT`. `consume_abort()`
  reports the latched self-abort. External aborts leave no latch that could
  alias a reused PCB address.

A teardown with pending NOCOPY data must call `tcp_abort()`. A graceful close
would leave lwIP retransmitting from ring memory about to be reused. Normal
drain-close reaches teardown with an empty ring and closes gracefully.

## RX path

```
lwIP pbuf ──► on_receive ──► service RX assembly buffer ──► parser
                                    │
                    consume(n) after the parser takes n bytes
                                    │
                            tcp_recved(n) — reopens the window
```

The adapter returns receive-window credit with `tcp_recved()` only when the
service calls `consume()` after parsing (AR-16, `emb_http:AR-6`). The service's buffer
covers the advertised window: 2×MSS by default or 4×MSS for P8-RP2350.
`lwip_raw_transport.cpp` asserts that `TCP_WND` equals the advertised window
(AR-10), so a full window always fits and no delivered byte is dropped. Bytes
the service has not parsed hold the window closed.

## TX path

`send()` returns accepted bytes. A short return stalls the writer until
`on_writable` reports ACK progress; the writer's states belong to emb-http
(`emb_http:AR-5`). The adapter sizes each write to the send queue (AR-15) and writes ring bytes with `tcp_write()` without
`TCP_WRITE_FLAG_COPY`, so `TxRing` retains them until ACK because
retransmission can read them again. `LWIP_NETIF_TX_SINGLE_PBUF` is zero so
lwIP does not force copying (AR-10). Written bytes become in-flight and are
released only on ACK. A body larger than the ring streams in bounded storage
(`emb_http:PR-8`).

## Timeouts

A 100 ms async-context worker scans one deadline per slot through
`run_timeout_scan()`. A linear scan suffices for eight slots. Signed-difference
arithmetic in the core handles the 32-bit millisecond wrap
(`emb_http:AR-7`). The service arms the deadline for each connection phase;
the phases and their defaults are emb-http's (`emb_http:TR-1` to `emb_http:TR-6`). The
transport arms `emb_http:TR-5`'s drain linger itself in `close_client()`.

## Allocation

The service, transport, routes and handler wiring allocate before `start()`.
The benchmark and soak check subsequent heap growth against emb-http's budget
(`emb_http:AR-1`), through emb-util's `HeapWatermark` (`emb_util:MR-1`). The
adapters allocate nothing after start-up. Copied `set_body()` is the core's
bounded exception.

## Observability

The core's `statistics()` and the benchmark routes belong to emb-http
(`emb_http:OR-1` to `emb_http:OR-4`). The benchmark image supplies the figures behind
them: `LwipBenchPlatform` in `examples/bench/main.cpp` implements
`emb_http::bench::Platform` from lwIP statistics, the CYW43 driver and the
transport's lock and receive counters. The
[usage guide](usage-guide.md#the-benchmark-image) lists each mapping.

## Test coverage

| Concern | Host-tested (GoogleTest) | Device-tested |
|---|---|---|
| Generic lwIP transport (`LwipRawTransport`) over loopback lwIP, a fake platform and a raw-API client | `pico_http_lwip_raw_tests`, `pico_http_lwip_raw_tcp_options_tests` | t1 receive-callback timing (`emb_http:PR-2`), t8 RST robustness, t9 slowloris, t11 256 KB download, t14 timeout precision, t22 every receive window held at once |
| POSIX transport (`PosixTransport`) over loopback sockets with a real peer | `pico_http_posix_tests` | none |
| Pico glue (`LwipPicoCyw43Platform`, `LwipPicoCyw43Transport`) | none | the cases above and the loopback `tests/device/` image |
| lwipopts assertions | the `consumer` gate, the static asserts in the transport and `pico_http_lwipopts_fallback_tests` (the reference configuration against the active profile) | none |
| Portable core | emb-http's own tests | emb-http's bench driver, t1–t22 |

The t-cases are emb-http's `tools/bench/bench.py` on a Pico 2 W. The
[benchmark](../examples/bench/README.md) produces the
[baseline records](../examples/bench/baselines/).

## Scope exclusions

HTTP/2+, client-side HTTP, WebSockets, mutual TLS and wall-clock time are
outside scope. HTTP/2 changes framing, a client reverses connection ownership,
and WebSockets outlive a request. Applications needing wall-clock time can use
pico-time without adding it to this library's dependencies.

Server-side TLS is outside the supported surface (FW-3).

## Transmit-ring credit bounds

`flush_tx` calls `mark_sent` only after a successful `tcp_write`, with a count
bounded by the contiguous `peek` span, itself bounded by unsent bytes.
`sent_callback` passes the acknowledged byte count from the same PCB to `ack`.
lwIP's `tcp_sent` contract defines that count as bytes of sent data acknowledged
by the peer (`lwip/tcp.h`, SDK 2.3.0); this adapter is the only writer to that
PCB. The ring increments in-flight credit only on successful writes and
releases it only on these callbacks. Its count therefore covers each callback.
Teardown unregisters the callbacks before clearing the ring and aborts a PCB
that still references ring bytes, so a reused ring cannot receive stale credit.

Saturating credit cannot underflow ring counts or advance beyond live storage.
The adapter bounds credit using successful writes and ACK callbacks, so
conforming lwIP callbacks never need saturation. `OverAckIsClampedToInFlight`
checks the defensive invariant. `ring_index` uses comparison instead of
division under the occupancy bound `head + offset < 2 * Capacity`.
