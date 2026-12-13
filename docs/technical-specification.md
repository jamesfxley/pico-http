# pico-http Technical Specification

**Status:** Normative.

This specification defines the requirements of the transport adapters of
pico-http: the lwIP raw-API transport with its Pico glue, the POSIX transport
and the lwIP configuration they require. The portable core they serve,
including the HTTP parser, router, response writer, keep-alive and timeout
policy and statistics, is
[emb-http](https://github.com/jamesfxley/emb-http). Its
[specification at `v0.1.0`](https://github.com/jamesfxley/emb-http/blob/v0.1.0/docs/technical-specification.md)
owns these requirements under the IDs it has always carried:
`emb_http:AR-1` to `emb_http:AR-7`, `emb_http:AR-9`, `emb_http:AR-11`,
`emb_http:AR-13` and `emb_http:AR-14`, and every `emb_http:BR`, `emb_http:TR`,
`emb_http:NR`, `emb_http:PR`, `emb_http:RR` and `emb_http:OR` ID, the slot
and profile tables (its §3.1, §3.4 and §3.5) and its measurement
methodology (§11). This document cites them as `emb_http:<ID>` (EN-02.8) and
does not define them again; an unqualified ID is this repository's.

pico-http owns AR-8, AR-10, AR-12, AR-15 and AR-16, §3.2 (what the adapters
require of the application's `lwipopts.h`), §3.3 (the footprint totals and gates), its scope
(§1) and its platform constraints (§2). It also states what emb-http leaves to
an adapter: the target value of every network-measured figure of
`emb_http:PR-1` and `emb_http:PR-3` to `emb_http:PR-7` (§5), the values of the
reliability rows that name none (§6) and where its measured results live
(§11). Every ID is mapped to its evidence in the traceability matrix (§12).
[architecture.md](architecture.md) describes the implementation; measured
validation records are in
[examples/bench/baselines/](../examples/bench/baselines/).
Cryptographic layers (TLS/HTTPS) are out of scope (§1; server-side TLS: FW-3).

---

## 1. Scope and targets

| | |
|---|---|
| Hardware targets | **Supported:** Pico 2 W (RP2350, 520 KB SRAM); its validation records are the bench baselines run on 0.2.0. The Pico W (RP2040) is refused at configuration until it has a board run and a footprint budget (FW-1). Both named profiles are sized for the Pico 2 W |
| Firmware network stack | lwIP **raw API** only (`NO_SYS=1`, `LWIP_SOCKET=0`, `LWIP_NETCONN=0`) via `pico_cyw43_arch_lwip_threadsafe_background` |
| Host transport | `PosixTransport` (`pico_http::posix`) serves from a Linux host over non-blocking POSIX sockets, driven by the application's own thread through `poll_once()`. It carries the same `ITcpTransport` contract and the host tests of §12; where its behaviour differs from the lwIP transport, the requirement says so (AR-16, `emb_http:AR-7`, AR-8, `emb_http:TR-5`). The device suite, the footprint budgets and the PR requirements cover the Pico 2 W only |
| Core | emb-http at the revision `CMakeLists.txt` pins. Its public API is `namespace emb_http` under the `emb_http/` header prefix |
| Protocol | HTTP/1.1 server subset of emb-http's §9; HTTP/1.0 clients supported |
| Out of scope | TLS/HTTPS (server-side TLS: FW-3); HTTP/2+; client-side HTTP; off-core handler execution (`emb_http:AR-9`'s deferred-completion contract is written to admit it, but no off-core executor is provided (FW-2); lwIP raw is single-context regardless, so the transport, parser and response writer stay on the async-context core); NTP/wall-clock time (`to_ms_since_boot` suffices; the `pico-time` sibling stays unlinked) |

Two named profiles parameterise the numeric limits, and emb-http defines them
(its §1, §3.4): **default**, with 8 concurrent connections, a 2 KiB buffered
body and a 2xMSS receive window, and **P8-RP2350**, with larger buffers (§3.4).

The public API of this repository is the adapter targets `pico_http::lwip_raw`,
`pico_http::lwip_pico_cyw43` (with `make_http_service()`), `pico_http::posix`,
`pico_http::lwipopts_assertions` and `pico_http::lwipopts_fallback`, in
`namespace pico_http` under the `pico_http/` header prefix, and follows
[EN-06.1](../infra/house/standard/engineering/06-release-and-versioning.md).
`pico_http::strict` and `pico_http::device_lwipopts` are internal exports their
link closure needs. A consumer includes the core's headers from `emb_http/`
and links `emb_http::` targets itself.

## 2. Platform constraints and assumptions

These facts drive every number below. They describe the firmware; the Linux
host transport (§1) has its own scheduler and sockets, and the requirements it
meets differently say how.

1. **No scheduler.** `NO_SYS=1`: lwIP and all library callbacks run in the cyw43
   async-context (low-priority IRQ / alarm pool) path. There are no threads, no
   context switches, no RTOS primitives. A deferred handler (emb_http:AR-9) does not
   change where work runs: `respond()` may be called from any context — core 1
   or an ISR — but it only records the completion and signals the async-context,
   which serialises and sends on its next turn like every other response. The one
   piece of state genuinely shared across contexts is the per-slot completion
   record, guarded by a critical section (emb_http:AR-3); everything else stays
   single-context.
2. **Single lock.** All lwIP access is serialised by `cyw43_arch_lwip_begin()/end()`.
   User handlers must run outside that lock (emb_http:AR-3).
3. **Time base.** `to_ms_since_boot(get_absolute_time())` provides a monotonic 1 ms
   tick. It wraps at 2³² ms ≈ 49.7 days; all deadline arithmetic must be wrap-safe
   (signed-difference comparison, emb_http:AR-7).
4. **The radio is the bottleneck.** The cyw43 WiFi chip is attached over gSPI; practical
   TCP throughput over it is ~4–8 Mbit/s regardless of software quality, and LAN
   RTT over WiFi is typically 2–10 ms (both UNCONFIRMED: no source states them). Parsing a 1 KB request head at the RP2350's
   default 150 MHz (`SYS_CLK_HZ`, SDK `hardware/platform_defs.h`) with an
   O(n) parser costs tens of microseconds. **Performance targets are therefore
   network-bound**; the library's job is to never add milliseconds on top of the radio,
   and to stay predictable under load.
5. **No data cache in front of SRAM.** DMA/cache-line alignment concerns do not
   apply, and `MEM_ALIGNMENT 4` suffices. UNCONFIRMED for the RP2350: the SDK's
   register headers define a cache for XIP flash only, and the RP2350 datasheet
   that would settle it is not among this repository's sources.

## 3. Resource budgets

emb-http owns the per-connection slot (its §3.1), the P8-RP2350 profile (its
§3.4) and the header-storage knob (its §3.5), each under the same section
number. This section holds what the adapters add.

### 3.1 Per-connection slot

emb-http's (its §3.1).

### 3.2 Network stack — what is required of the application's lwipopts

**This library does not own `lwipopts.h` and does not ship one** (AR-10). lwIP
admits exactly one configuration per image and the Pico SDK compiles the whole
lwIP core into whichever target links its INTERFACE libraries, so two libraries
each supplying one produce two lwIP builds whose struct layouts and memory-pool
tables disagree — resolved by archive order, and failing as silent memory
corruption a long way from the cause (`CXX-10.3`). The application names its
configuration in `PICO_LWIPOPTS_TARGET`.

The generic lwIP transport does not need the Pico SDK. In a build without the
SDK, `PICO_HTTP_LWIP_TARGET` names the target or targets supplying lwIP's core
sources, the port's `arch/` headers and `lwipopts.h`; it is empty by default,
and a firmware build, which always uses the SDK's lwIP, fails to configure when
it is set. An installed package from a build without the SDK offers
`lwip_raw` as a component: `find_package(pico_http COMPONENTS lwip_raw)` needs
the consumer's own `PICO_HTTP_LWIP_TARGET`, naming existing targets, and
leaves the component not found otherwise or when the package was built
without it (`REQUIRED` reports the reason as an error and `COMPONENTS` alone
as a warning; with `OPTIONAL_COMPONENTS` the consumer tests
`pico_http_lwip_raw_FOUND`); a consumer that does not request
the component needs no lwIP. A firmware package answers the same component
call from its SDK-lwIP export and needs no `PICO_HTTP_LWIP_TARGET`.
`libpico_http_lwip_raw.a` is compiled against the producer's lwIP headers and
options, so a consumer's `lwipopts.h` must match the one the package was built
with. The host tests build lwIP from `PICO_HTTP_HOST_LWIP_DIR` (default the
toolchain image's copy, lwIP 2.2.1) with a test-local `lwipopts.h`, so §3.2's
assertions also hold against a host configuration. With the tests on, the
configure fails when that directory holds no lwIP. A build that names
`PICO_HTTP_LWIP_TARGET` runs no `lwip_raw` host tests, because they need that
test configuration, and the configure prints a status line saying so. A name in
`PICO_HTTP_LWIP_TARGET` that is not a target fails the configure.

What is normative is the *relation* each setting has to something this library
sizes from it, not a value. `MAX_CONNECTIONS`, `ADVERTISED_RX_WINDOW`,
`TCP_MSS_BYTES` and `TX_RING_CAPACITY` are emb-http's constants (its
specification, §3.1 and §3.4). Each is a `static_assert` in
`lwipopts_assertions.hpp`, included by one translation unit of the generic
lwIP transport, or in `lwip_pico_cyw43_platform.cpp` for the Pico glue, so an
inadequate configuration is a compile error naming the setting.

| Requirement | Why |
|---|---|
| `NO_SYS == 1` (Pico glue) | The Pico glue drives the raw API from the SDK async context without an OS thread. |
| `LWIP_RAW == 1`, `LWIP_TCP == 1`, `LWIP_SOCKET == 0` | The transport is written against the raw `tcp_*` callbacks; there is no thread for a socket or netconn API. |
| `LWIP_NETIF_TX_SINGLE_PBUF == 0` | The TX path hands `tcp_write` a pointer into the connection's own ring without `TCP_WRITE_FLAG_COPY` (emb_http:AR-2). At 1, lwIP forces that flag and copies every sent byte into its heap; lwIP's `opt.h` documents the option as a compatibility aid for DMA MACs without scatter-gather that a driver must not rely on. That the CYW43 driver needs none is UNCONFIRMED by its documentation. |
| `MEMP_NUM_PBUF >= MAX_CONNECTIONS * TCP_SND_QUEUELEN` | Each piece of ring queued takes a `PBUF_ROM` header, and `TCP_SND_QUEUELEN` caps the pbufs one connection may queue. Below it a write returns `ERR_MEM` and is retried when the transport polls, which appears as a stall rather than as a configuration error; lwIP's default of 16 is below what eight connections hold in flight. |
| `TCP_SND_QUEUELEN >= 3` | The transport sizes each zero-copy write to whole new segments of two pbufs each, and keeps one pbuf back in case the write extends the last queued segment. lwIP itself accepts a one-segment write at two. Below three the transport sizes no write, so a response never starts (AR-15). |
| `TCP_QUEUE_OOSEQ == 0` or `TCP_OOSEQ_MAX_PBUFS > 0` | An unbounded out-of-order queue lets a peer that withholds one segment pin RAM. |
| `MEMP_NUM_TCP_PCB >= MAX_CONNECTIONS` | Otherwise `accept()` starves before the service reaches its own connection limit. |
| `MEMP_NUM_TCP_PCB_LISTEN >= 1` | The service binds one listener. |
| `PBUF_POOL_SIZE * PBUF_POOL_BUFSIZE >= MAX_CONNECTIONS * TCP_WND` | The pool backs every connection's advertised window at once; below it the window is advertised and cannot be filled, which appears as a stall under concurrent upload rather than as a configuration error. |
| `ADVERTISED_RX_WINDOW == TCP_WND`, `TCP_MSS_BYTES == TCP_MSS`, `TX_RING_CAPACITY <= TCP_SND_BUF` | The host-safe mirrors this library sizes its buffers from must agree with the values lwIP was built against (AR-16). Asserted in `lwip_raw_transport.cpp`. |

An application may define lwIP's `LWIP_HOOK_TCP_OUT_TCPOPT_LENGTH` to add TCP options, and the transport sizes its writes with the hook's lengths (AR-15). lwIP 2.2.1 itself mis-sizes a segment its persist timer splits while a peer's window is partly open, because it leaves the hook's bytes out of the split (`tcp_split_unsent_seg`, `tcp_out.c:876`). With the hook defined, a reader that stalls and reopens part of its window can therefore meet a corrupted segment or an lwIP assertion that the transport cannot prevent.

`TX_RING_CAPACITY` is 5,840 B (4×MSS) in both named profiles, so either needs
`TCP_SND_BUF` of at least 5,840 B; lwIP's own default is 2×MSS.

`src/lwipopts_reference/include/lwipopts_reference.h` is a configuration meeting
all of these, for an application to copy or to name directly through
`pico_http::lwipopts_fallback`. It is outside the automatic link graph: naming
it is what puts it on the include path, and nothing else does.

### 3.3 Totals and normative gates

**Normative requirements:**

- Static RAM (all `ALLOC` sections except `LOAD, READONLY` sections with equal
  VMA and LMA, `.heap` and `.stack*` reservations) <= **104 KiB** for the
  default
  profile and <= **130 KiB** for the P8-RP2350 profile, gated in CI by
  the footprint gate over two legs: `pico2_w` with each profile. The budget is
  keyed on the profile, not on the board.
- Flash (all `LOAD` sections) of the benchmark image <= **464 KiB**, gated by
  the
  same tool. Loose against the measured figure on purpose: this bounds a step
  change, not a few hundred bytes, and a gate that fails on noise gets raised
  until it means nothing. It covers the whole image, most of which is the SDK
  and the CYW43 firmware blob.
- Flash attributed to this repository's own sources <= **48 KiB**, gated by
  `owned_kib` in `pico.toml`. This is the figure a regression here can move: it
  does
  not shift when the SDK or the firmware blob does, and it is what a consumer
  adds by taking the library.
- Post-init heap allocation on the steady-state paths == **0** (emb_http:AR-1).

Static RAM is dominated by the pbuf pool, the lwIP heap and the cyw43 driver; the
per-slot storage of §3.1 is init-time heap and is not part of it. Total RAM in use
is the sum of the two pools, against the RP2350's 520 KB.

### 3.4 P8-RP2350 profile and profile selection

emb-http defines the profile (its §3.4); this repository adds the selection and the lwIP pairing below.

`PICO_HTTP_PROFILE` (`default` or `p8-rp2350`) is the one setting that decides
the layout of both packages. The root `CMakeLists.txt` writes its value to
emb-http's `EMB_HTTP_PROFILE` before emb-http is configured, so a build cannot
mix profiles. The configure fails, naming both values, when `EMB_HTTP_PROFILE`
differs from `PICO_HTTP_PROFILE` (on the command line, or because a parent has
already configured emb-http), and does not overwrite it; the same value, and no
value, configure. A value this project wrote itself on an earlier configure of
the same build tree is replaced, so changing `PICO_HTTP_PROFILE` there works;
an `EMB_HTTP_PROFILE` given on the command line with that same earlier value
is indistinguishable from it and is replaced too. The `consumer` gate case
`profile-conflict` establishes the command-line failure; the parent case is
checked by review.
emb-http's `emb_http::config` carries the profile definitions to every
consumer, including the transports. The P8-RP2350 profile pairs with lwipopts `TCP_WND` 4xMSS and `PBUF_POOL_SIZE` 40
(`EMB_HTTP_PROFILE_P8_RP2350` selects them in the reference configuration).

### 3.5 Header-storage knob

emb-http's (its §3.5). `EMB_HTTP_MAX_HEADER_NAME` and `EMB_HTTP_MAX_HEADER_VALUE` size storage that the core and its consumers must agree on.

## 4. Architecture requirements (AR)

pico-http defines five requirements. Every other AR ID is emb-http's; the
adapter part of each is in the table that follows them.

| ID | Requirement |
|---|---|
| **AR-8** | **Nagle disabled** (`tcp_nagle_disable`; `TCP_NODELAY` on the POSIX transport) on every accepted connection. Latency targets in §5 assume no Nagle/delayed-ACK interaction on small responses. |
| **AR-10** | **The application owns `lwipopts.h`.** This library asserts what it requires of a configuration and provides none. lwIP admits one configuration per image and the SDK compiles lwIP into whichever target links its INTERFACE libraries, so a library supplying one gives an application linking two networking libraries two lwIP builds whose struct layouts disagree, resolved by archive order (`CXX-10.3`). A firmware configure fails unless `PICO_LWIPOPTS_TARGET` names the application's target — the variable is the family's, so an application linking pico-http and a sibling names its configuration once. The requirements are §3.2, each a `static_assert` in a single translation unit, so an inadequate configuration is a compile error naming the setting rather than a fault under load. |
| **AR-12** | **Configuration fails for a board without an RP2350 and the CYW43 radio.** The server runs over the radio, and the device suite and the footprint budget cover only the RP2350, so the library declares `PLATFORM rp2350 CYW43` to pico-tooling's bootstrap, which fails the configure for a board without what a library declares. A consumer adding it on such a board fails at configure, naming what the board lacks, rather than in the build or on the device. Configuration therefore fails for the Pico W (RP2040) (FW-1). |
| **AR-15** | **A transport sizes each write to what its network stack accepts, and keeps the rest.** The remainder of the TX ring stays queued until the stack reports room, and no accepted byte is dropped (`emb_http:AR-5`). `LwipRawTransport` sizes each `tcp_write` to whole new segments that fit the pbufs left in the connection's send queue (`TCP_SND_QUEUELEN`) at the connection's segment size: the payload lwIP puts in each new segment, which is the MSS, or half the largest window the peer has offered when that is smaller, less the option bytes of a data segment, those being the timestamp option once both ends agree it and any bytes the application's `LWIP_HOOK_TCP_OUT_TCPOPT_LENGTH` adds. A peer with a small MSS therefore slows a response instead of stalling it, and lwIP's `tcp.memerr` counts no queue-length refusal the transport caused. `PosixTransport` offers the kernel the ring's unsent bytes, accepts a `send()` larger than the ring in part, retains what the kernel does not take, and raises `on_writable()` after a send without waiting out the poll timeout and never while the ring has no space. |
| **AR-16** | **A transport turns the receive credit the core returns into its stack's window.** Credit returns only for consumed bytes (`emb_http:AR-6`). `LwipRawTransport` calls `tcp_recved()` only from `consume()`, for the bytes consumed, at most 65,535 per call, against a `TCP_WND` equal to `ADVERTISED_RX_WINDOW` (§3.2), so unconsumed data closes the advertised window. `PosixTransport` has no `tcp_recved()`: it stops reading a socket while its unconsumed bytes reach `ADVERTISED_RX_WINDOW` and reads again when `consume()` brings them below it, so no more than one window is ever delivered unconsumed and a partial consume reopens only the bytes it returns. The window the peer sees is the kernel's, not lwIP's byte-exact `ADVERTISED_RX_WINDOW`, and the kernel buffer may absorb more than one window before the peer blocks. A reset is still noticed while reading is held off. |

### What the adapters add to emb-http's requirements

| ID | What the adapter does |
|---|---|
| `emb_http:AR-1` | The firmware bench measures post-init heap growth with `emb_util::HeapWatermark` over mallinfo `uordblks`; the POSIX transport allocates nothing in steady state (§12). |
| `emb_http:AR-2` | `tcp_write` is called without `TCP_WRITE_FLAG_COPY`, from the connection's static TX ring (AR-10 asserts `LWIP_NETIF_TX_SINGLE_PBUF` 0, without which lwIP copies it again). The POSIX transport copies into its ring and writes through. |
| `emb_http:AR-3` | All lwIP calls run under `cyw43_arch_lwip_begin()/end()` and user callbacks run outside the lock. A Debug build samples each hold, and the bench judges them (500 µs, 99 %); a Release build samples none. The deferred-completion record is also guarded by a critical section held only for the stores that publish or claim it, containing no lwIP call, and safe to take from an ISR. |
| `emb_http:AR-4` | Connection handles are the core's `{slot index, generation}` IDs, never a `tcp_pcb*`. |
| `emb_http:AR-5` | A resumable response is driven by `tcp_sent`. How each `tcp_write` is sized to the send queue is AR-15. |
| `emb_http:AR-6` | How the transport turns consumed bytes into its stack's receive window is AR-16. |
| `emb_http:AR-7` | The firmware clock is `to_ms_since_boot`. The POSIX transport applies the same arithmetic to `std::chrono::steady_clock` (`CLOCK_MONOTONIC`), truncated to 32 bits. |
| `emb_http:AR-9` | `respond()` may be called from core 1 or an ISR: it records the completion under the critical section and signals the async context, which sends on its next turn. The POSIX transport's completion lock is a `std::mutex`, and `signal_completion()` wakes `poll_once()` from any thread and from a signal handler. |
| `emb_http:AR-14` | `examples/bench/main.cpp` implements `emb_http::bench::Platform` for lwIP and the CYW43 driver (§11). |

## 5. Performance requirements (PR)

**Verification.** emb-http defines each metric and the bench case that
measures it (its §5). Network-measured performance is recorded and assessed at
review for trends and jumps against the recorded history, under matched profile
and build type with conditions (EN-06.7). Both client and board use Wi-Fi;
radio interference can move a single run's figures. The values below are
documented expectations, not pass/fail limits, including the recorded 10%
reference-regression expectation. Acceptance evidence is a complete measurement
record with conditions and a review assessment of its trend and any unexplained
jump. The 0.2.0 reference records in `examples/bench/baselines/` begin that history. Device-internal processing
and lock timing retain their mechanised bounds, which the bench fixes for every
adapter (`emb_http:PR-2`, `emb_http:AR-3`). Functional robustness and
protocol timeouts retain their mechanised checks, including client-observed
recovery and closure checks; those are not speed expectations.

Latency percentiles: P50/P95/P99 (P99.9 for soak-length runs). Averages are not
acceptance criteria. **TTFB** and **TTLB** here are client-observed time to the first response byte
and to the complete response. The board-internal callback timing is recorded
separately.

| ID | Metric | Documented expectation / functional criterion | Test |
|---|---|---|---|
| `emb_http:PR-1` | Keep-alive `GET /ping` TTLB | p50 ≤ 8 ms, p99 ≤ 40 ms | t1 |
| `emb_http:PR-2` | TTFB, and internal processing share of it (parse + route + handler + serialise, timed per receive callback up to its first send) | p50 ≤ 6 ms; the internal share is judged against the budget emb-http fixes for every adapter (its §5) | t1 |
| `emb_http:PR-3` | Aggregate RPS, 8 keep-alive connections | ≥ 250 | t5 |
| `emb_http:PR-4` | Connection churn (connect + GET + close) | p50 ≤ 25 ms driven serially; ≥ 150 accepts/s driven by `MAX_CONNECTIONS` workers | t2 |
| `emb_http:PR-5` | Single-connection download throughput | p10 (nearest rank) of 20 transfers ≥ 400 KB/s at every response size from 16 KiB (theory: the 5,840 B ring / ~6 ms RTT ≈ 950 KB/s in flight, before the request's round trip and lwIP's 3×MSS initial window) | t3 |
| `emb_http:PR-6` | Aggregate download, `MAX_CONNECTIONS` connections | ≥ 600 KB/s excluding loss recovery (driver-bound) | t20 |
| `emb_http:PR-7` | Upload throughput (buffered body, at the `413` boundary) | ≥ 200 KB/s | t4 |
| `emb_http:PR-8` | No response-size ceiling | 256 KB download, bit-exact | t11 |
| `emb_http:PR-9` | Delay a burst adds, `MAX_CONNECTIONS` arriving together | Longest gap between received bytes on any connection ≤ 2 × the configured `LWIP_TCP_RTO_TIME`, plus one segment's delivery under a saturated cap | t20 |

## 6. Reliability and availability requirements (RR)

emb-http defines each row (its §6); the bench case supplies the counts and
deadlines. The values for this adapter are:

| ID | Values for the Pico 2 W | Test |
|---|---|---|
| `emb_http:RR-1` | 100 consecutive peer RST/aborts mid-request leak **zero** slots; all 8 slots accept immediately afterwards, and `/stats` shows `active_connections <= 1` (the requesting connection is itself active, so 1 is the idle baseline) and `disconnect_peer_reset >= 98`, the ±2 covering a shot the device classifies as a plain close | t8 |
| `emb_http:RR-2` | After a 1,000-event mixed-abuse run (RSTs, malformed frames, slowloris), a fresh client receives a `/ping` response within 1 s | t21 |
| `emb_http:RR-3` | The 9th concurrent connection receives a TCP RST (the accept callback aborts the pcb and returns `ERR_ABRT` → RST), counted in `refusals_slot_full`; the existing 8 connections are unaffected | t5 |
| `emb_http:RR-4` | Zero heap drift beyond the bounded copied-body growth `emb_http:AR-1` permits, zero slot leaks, a self-consistent counter set, and no failed lwIP allocation from its heap or its pbuf, segment and `PBUF_ROM` pools. A run's record states its duration | t7, t21 |
| `emb_http:RR-5` | Keep-alive reuse rate ≥ 99 % when the client requests it within configured limits | t6 |
| `emb_http:RR-6` | Every slot's receive window full at once, the most the pool sizing AR-10 requires (§3.2) lets arrive, so the pool cannot be starved through receive windows | t22 |

## 7. Boundary enforcement (BR)

emb-http owns `emb_http:BR-1` to `emb_http:BR-14`, with their limits, statuses and configuration
constants (its §7). The adapters add only the connection cap: the transport
refuses the connection beyond `MAX_CONNECTIONS` at the TCP layer, with a reset
and no HTTP response (`emb_http:BR-6`, `emb_http:RR-3`).

## 8. Timing and timeout requirements (TR)

emb-http owns `emb_http:TR-1` to `emb_http:TR-6`, with their values and precision (its §8). The
lwIP transport enforces them with a 100 ms periodic async-context worker
linearly scanning the slot deadlines; the requirement is the precision, not the
data structure. The POSIX transport has no worker: `poll_once()` sleeps until
the nearest deadline and scans when it wakes, so a deadline is late only by
what the application's loop spends outside `poll_once()`.

On the POSIX transport a drain close completes differently from lwIP's "every
byte acknowledged": the ring is flushed to the kernel, `shutdown(SHUT_WR)`
sends FIN, and the close completes as `server_closed` when the peer's FIN
arrives, with what the peer still sends read and discarded. A peer that does
not close within the linger is reset and counted as `timeout_drain`. A peer
that reads promptly but closes late is therefore counted as a drain timeout,
where lwIP would count a server close (`emb_http:TR-5`).

## 9. Protocol conformance (NR)

emb-http owns `emb_http:NR-1` to `emb_http:NR-10` (its §9). The adapters deliver bytes to the core
and add no protocol behaviour.

## 10. Observability requirements (OR)

emb-http owns `emb_http:OR-1` to `emb_http:OR-4` (its §10) and serves the routes that report them
through `emb_http::bench`. The adapters count what only they can see:
`refusals_slot_full` when a connection is refused, and the disconnect reasons
their transports classify (`peer_closed`, `peer_reset`, `aborted`,
`server_closed` and the timeouts).

## 11. Measurement methodology

emb-http's §11 defines the methodology: nearest-rank percentiles, warm-up,
units (a KB is 1,024 B), network-health bursts, the result format and the
A/B protocol. The driver is emb-http's `tools/bench/bench.py` at the revision
`CMakeLists.txt` pins; this repository carries no driver of its own.

- **Judging.** The bench judges as emb-http's §11 says: t5, t7, t8 and t11 give
  stricter verdicts, a required figure that a build cannot measure is recorded
  as `not measured`, never as a pass (heap growth under a sanitizer, lock hold
  in a Release build), and results carry `format_version` 2.
- **Baselines.** The committed records in `examples/bench/baselines/` have no
  `format_version` and are read as version 1, which compares alike with
  version 2. They stay unchanged. Run the driver with
  `--baseline-dir examples/bench/baselines`.
- **Conditions.** Each record identifies the build type, profile and board,
  and the adapter's own `/info` entries. This adapter's entry is `wifi_pm`, the
  CYW43 power-management mode, and the bench runs with power save off.
- **Where the figures come from.** The firmware platform supplies them from
  lwIP and the CYW43 driver; the mapping is in the
  [usage guide](usage-guide.md#the-benchmark-image).

## 12. Traceability matrix

Test IDs: `t1`–`t22` are the on-device cases of emb-http's `tools/bench/bench.py`
(see [the benchmark suite](../examples/bench/README.md)). Host-side tests are
named by their CTest target. The targets rows below cite are
`pico_http_lwip_raw_tests` (the generic lwIP transport over a loopback lwIP, a
fake platform and a raw-API client in `tests/lwip_raw/`),
`pico_http_lwip_raw_tcp_options_tests` (the same transport over a second lwIP
with TCP option hooks) and `pico_http_posix_tests` (the POSIX transport over
loopback sockets with a real peer socket in `tests/posix/`, built on Linux
hosts) and `pico_http_lwipopts_fallback_tests` (the reference lwIP
configuration against the active profile, in `tests/lwipopts/`). The
`consumer` gate cases, the `[[footprint]]` legs and the device
tests of `tests/device/` are cited by name. The device tests print the
unqualified IDs the family's device-test convention requires; each is the
emb-http ID of its row.

The POSIX tests do not cover the `EINTR` return of `poll_once()`, the IPv4-only
fallback of `PosixTransport::listen()` or its failure when `getsockname()`
fails, and they cannot observe `TCP_NODELAY` (AR-8). Those are review-only, as
is the transport's handling of a kernel that refuses `accept4()` for want of
memory.

Requirement IDs are cited in the code and tests that implement and exercise
them; review checks these citations (EN-02.1). The first five rows are this
repository's requirements. Every other row is an emb-http requirement, cited
`emb_http:<ID>` (EN-02.8), and lists only the evidence this repository holds;
emb-http's own matrix lists the core's tests. A row that says "None here" has
none, by design.

| Req | Test(s) | Pass criterion |
|---|---|---|
| AR-8 | t1; `PosixTransport` sets `TCP_NODELAY` in `accept_pending()` (review) | **Network-measured; review.** Record the latency distribution and assess modes or jumps against earlier matched runs and RF health; ~200 ms delayed-ACK behaviour is a documented expectation to investigate, not a numerical gate. The Nagle-disable implementation remains required. The peer cannot observe the option on the accepted socket, so the POSIX transport has no test; a socket that cannot take it is refused. |
| AR-10 | `lwipopts_assertions.hpp` in `lwip_raw_transport.cpp`, and the `NO_SYS` assertion in `lwip_pico_cyw43_platform.cpp`; `pico_http_lwipopts_fallback_tests` — `SelectedProfileMatchesTheLwipConfiguration` and the other cases of `tests/lwipopts/`; the `consumer` gate cases in `house.toml`; case `lwipopts-required` at producer-configure, expecting `PICO_LWIPOPTS_TARGET must name the target`; for the `lwip_raw` component of a package built without the Pico SDK, as §3.2 describes it, the host cases `lwip-raw-component`, `lwip-raw-component-without-lwip` and `http-only-with-lwip-raw-package` | Every §3.2 relation is a `static_assert`; the configure fails with a diagnostic naming the variable; a relocated consumer that sets `PICO_HTTP_LWIP_TARGET` to its own lwIP, requests `lwip_raw` and links it builds, and its program listens through `LwipRawTransport` over that lwIP and exits 0; the same request without the variable fails at the consumer's configure saying `the lwip_raw component takes lwIP from the consumer: set PICO_HTTP_LWIP_TARGET`; a consumer that requests no component builds and runs against the same package with the variable unset; no installed target puts an `lwipopts.h` on the include path unless it is named (the host test target `pico_http_host_lwip` is not installed and supplies the test tree's own to the `lwip_raw` host tests only) |
| AR-12 | the `consumer` gate cases `pico-w-refused` and `pico2-refused`, a consumer adding the library | On `pico_w` the configure fails saying `PICO_HTTP needs PICO_PLATFORM rp2350`; on `pico2`, saying `PICO_HTTP needs a board with the CYW43 radio` |
| AR-15 | `pico_http_lwip_raw_tests` — `ASmallSegmentLinkCarriesAFullRing`, `AStalledReaderDrawsNoQueueRefusals`, `ATinySegmentLinkCarriesAFullRing`, `ATinySegmentLinkResumesAStalledReader`; `pico_http_lwip_raw_tcp_options_tests` — the same cases except the two stalled-reader cases; `pico_http_posix_tests` — `SendAcceptsPartiallyAndResumesOnWritable`, `AcceptedBytesSurviveAPeerThatStopsReading`, `OnWritableFollowsASendWithoutWaitingOutTheTimeout`, `OnWritableIsNotRaisedWhileTheRingIsFull`; `tests/device/main.cpp` — `tcp-ack-resumes-complete-response` | On the host, over loopback lwIP: at a 536-byte MSS, where the ring spans more pbufs than one connection may queue, a whole ring is still delivered, and a reader that stalls and resumes receives every accepted byte, with lwIP counting no `tcp.memerr` in either. At a 100-byte MSS the same two cases hold. `pico_http_lwip_raw_tcp_options_tests` runs the cases over a second lwIP build whose data segments carry the timestamp option and 20 bytes from an option-length hook declared through `LWIP_HOOK_FILENAME`, which leaves 68 bytes of payload at that MSS; without either option term in the transport's sizing, its 100-byte-MSS ring case fails. It omits the two stalled-reader cases, because lwIP 2.2.1 splits a stalled segment without the hook's bytes (`tcp_split_unsent_seg`, `tcp_out.c:876`) and corrupts it. Only the unsanitized host tree builds it, because lwIP 2.2.1's timestamp parsing shifts a byte into an `int`'s sign bit (`tcp_in.c:1999`), which the sanitize tree stops on. Over loopback sockets: a send larger than the ring is accepted in part and resumes on `on_writable`; with the peer reading nothing, every accepted byte still arrives in order once it reads. `PosixTransport` raises `on_writable()` after a send without waiting out the poll timeout, and never while the ring has no space. The device case is the `emb_http:AR-5` row's. |
| AR-16 | `pico_http_lwip_raw_tests` — `ReceiveWindowReopensOnlyOnConsume`; `pico_http_posix_tests` — `ReceiveWindowIsHeldWhileBytesAreUnconsumed`, `PartialConsumeReopensOnlyTheConsumedBytes`, `PeerResetIsSeenWhileTheWindowIsHeld`; `tests/device/main.cpp` — `tcp-window-reopens-after-consumption` | On the host, over loopback lwIP: delivered but unconsumed bytes hold the peer's send window at zero, and `consume()` reopens it to `ADVERTISED_RX_WINDOW`. Over loopback sockets: unconsumed bytes stop delivery at exactly `ADVERTISED_RX_WINDOW` while the peer's own send blocks; `consume()` resumes delivery and the peer sends again; a partial consume reopens only what it returns; a reset is still noticed while reading is held off. The device case is the `emb_http:AR-6` row's. |
| `emb_http:AR-1` | t15, t7, t18; `pico_http_posix_tests` — `SteadyStateLeavesNoNetHeapGrowth` | `post_init_heap_growth_bytes` is 0 across t15's static- and generator-body workload and bounded by `MAX_CONNECTIONS × MAX_BUFFERED_BODY` across the soak; t18 finds copied bodies served on every slot, repeated and at a smaller size, leave no growth once the slots are idle. On the host, `PosixTransport` accepting, receiving, echoing, arming timeouts, signalling and tearing a connection down leaves net heap growth at zero, read through the same net-heap watermark. The watermark cannot see an allocation that is freed again before it is read, and a sanitiser replaces the allocator it reads, so the case skips there and the bench records heap growth as `not measured`. The core's own cases are emb-http's. |
| `emb_http:AR-2` | Review of the TX path; t17 compares the body modes | TX writes each body source once into the static ring and calls `tcp_write` from it without `TCP_WRITE_FLAG_COPY`; AR-10 asserts `LWIP_NETIF_TX_SINGLE_PBUF` 0. Review-only: no runtime copy counter exists. The RX and body-copy paths are emb-http's. |
| `emb_http:AR-3` | t5 on a Debug build; `pico_http_lwip_raw_tests` — `EveryOperationHoldsTheStackLockOnce`, `LockHoldSamplerSeparatesSlowHolds` (Debug) | **Device-internal; mechanised.** At least 99 % of the sampled lock holds are at most 500 µs under 8-connection load. A Release build compiles the sampler out, and t5 records the lock hold there as `not measured` rather than claiming a pass. On the host, over loopback lwIP with a fake platform: listen, send, send_credit, consume, close_client and close_server each take the stack lock exactly once, not nested, and release it, the destructor does the same, and a Debug build counts a hold over 500 us outside the budget. The test pins the current single-lock behaviour (maximum depth 1); `ILwipPlatform` allows nesting. |
| `emb_http:AR-4` | `pico_http_lwip_raw_tests` — `PeerCloseReleasesTheSlot`, `ASlotIsReusedWithADifferentId`, `LocalCloseSendsFinAndReportsServerClosed`, `CloseServerEndsEveryConnection`; `pico_http_posix_tests` — `StaleIdsAreInert`, `AReusedSlotStartsClean` | On the host, over loopback lwIP: after a peer close, a local close or a server close a connection's id stops resolving and `send()` on it returns 0, and a freed slot is reused with a different id. `PosixTransport` ignores every operation on a stale id, including after its slot is reused with a new generation. A slot reused by a later connection starts with an empty ring and no unconsumed bytes. The slot table's own tests are emb-http's. |
| `emb_http:AR-5` | t11, t12; `pico_http_lwip_raw_tests` — `SendFlushesToThePeerAndReportsWritable`, `SendCarriesMoreThanTheSendBufferAcrossAcks`; `tests/device/main.cpp` — `tcp-ack-resumes-complete-response`; AR-15 | 256 KB bit-exact; slow reader isolated; resume-after-ack unit tests. t12 isolation: while one reader stalls until the write timeout reclaims it, at least 10 parallel `/ping` probes run, each is answered on its first TCP connection, with no connection refused or reset and retried, and the p90 of the probes' TCP connect times and the p90 of their response times are each under 500 ms. The p90 rather than the maximum is judged so that one probe that waits out the client's 1 s SYN retry after a lost handshake packet does not decide the verdict. From before the stalled request to after the last probe and the stalled socket's close, the board's lwIP `tcp.drop` and `tcp.memerr` counters do not move. Each served probe's connect, response and whole time is recorded. Device case: withhold peer receive credit until the real TCP window fills and the response writer reports backpressure, then release credit; the peer receives the exact deterministic body of three TX rings through EOF. Evidence covers the library lwIP glue over loopback, bypassing the CYW43 Wi-Fi path. On the host, over loopback lwIP: a send is transmitted and its acknowledgement returns the ring space and reports it, and a send of the whole TX ring is delivered intact across acknowledgements. How each write is sized is AR-15's row. |
| `emb_http:AR-6` | t13; `tests/device/main.cpp` — `tcp-window-reopens-after-consumption`; AR-16 | Throttle counter > 0 under stall, zero corruption. Device case: park the first request PENDING while a known pipeline longer than TCP_WND arrives; require rx_window_throttle_events > 0 and the peer sender window to reach zero before releasing the pending request, then receive every complete numbered response in order with rx_overflow_drops = 0. Evidence covers the library lwIP glue over loopback, bypassing the CYW43 Wi-Fi path. How consumed bytes become the stack's window is AR-16's row. |
| `emb_http:AR-7` | `pico_http_posix_tests` — `DeadlinesHoldAcrossTheClockWrap`, `PollOnceWakesForTheNearestDeadline`, `ExpiredDeadlinesFireInTheCallThatAWakeUpEnds`; t14 | `poll_once()` crosses the 2³² ms wrap without firing a deadline early or late and wakes for a deadline well before its own timeout. An expired deadline fires in the call that a wake-up ends. The wrap arithmetic itself (`ms_until_next()`, `TimeReachedTest`) is tested in emb-http. |
| `emb_http:AR-9` | t19; `tests/device/main.cpp` — `irq-deferred-completion-runs-on-async-context`; `pico_http_lwip_raw_tests` — `CompletionsGoThroughThePlatform`; `pico_http_posix_tests` — `SignalFromAnotherThreadWakesPollOnce`, `SignalCompletionNeverBlocksAndCoalesces`, `CompletionLockExcludesOtherThreads`, `SignalCompletionIsSafeFromASignalHandler`, `ADeferredResponseCompletedFromAnotherThreadIsSent` | t19 mechanises positive work and dispatches covering completions, no heavy errors/timeouts and no stranded entries. Its offered-load ratio, client-observed synchronous/deferred p99, improvement and 40 ms expectation are network-measured review evidence. Device case: a 10 us repeating timer and mainline race different fillers for one real parked request. Exactly one eligible publisher succeeds, one filler runs under the SDK async-context lock and the peer receives exactly the winning body. Require 256 observed IRQ landings inside the mainline respond bracket; coverage is statistical, not proof of every interleaving. A fresh unanswered request is torn down; its completion then returns false without running its filler. A new connection must reuse that slot with a different generation; the stale id stays inert before and during its parked request, emits no bytes, and the live request completes normally. The bounded sampling interval and conservative instruction-count derivation are described below. Evidence covers the library lwIP glue over loopback, bypassing the CYW43 Wi-Fi path. On the host: the transport forwards `signal_completion()` and the completion lock to the platform, and `run_completions()` reaches the sink. `signal_completion()` from another thread wakes `poll_once()` and `on_poll()` runs on the polling thread; 200,000 signals neither block nor cost more than one `on_poll()`; the completion lock excludes two threads (ThreadSanitizer clean); the call preserves `errno` from a signal handler; a deferred `respond()` from another thread is sent over real sockets. The completion lock is a `std::mutex`, so `respond()` is not signal-handler safe, only `signal_completion()` is. |
| `emb_http:AR-11` | None here | emb-http's compiler check and test `ARequestViewCannotBecomeAStaticBody` establish it; this repository's code only passes the core's `StaticBody` through. |
| `emb_http:AR-13` | None here | emb-http's `StackUsage` CTest and `ABoundaryResponseHasAFixedHeadAndTheReasonAsBody` establish it. The core builds into the firmware image under the same `-fstack-usage`-free strict flags; the adapters add no `HTTPResponse`. |
| `emb_http:AR-14` | The `bench` footprint legs of the firmware group build `examples/bench` against `emb_http::bench`; t1–t22 on the board; the `bench.py` cases listed per ID below | The image links `emb_http::bench`, registers its routes and implements every required `Platform` figure (§11); the bench judges the same things on the board as on any adapter. emb-http's `emb_http_bench_tests` cover the routes over a fake platform. |
| `emb_http:PR-1` | t1 | **Network-measured; review.** t1 records latency percentiles (expectations p50 8 ms, p99 40 ms) and history comparisons. Review the same profile/build type, conditions and RF-health bursts for trends and jumps; no numerical miss fails the run. |
| `emb_http:PR-2` | t1; `pico_http_lwip_raw_tests` — `TimesEveryReceiveCallback`, `ASlowReceiveCallbackIsOutsideTheBudget`, `ProcessingEndsAtTheFirstSend` | **Mixed. Device-internal (mechanised):** receive callbacks through first send are judged against that budget through `receive_within_1ms` and `receive_samples`, with max recorded. **Network-measured (review):** TTFB p50 expectation 6 ms and its history comparison; whole-callback/radio-handoff timings stay recorded. Review the matched history and conditions, without a network-speed verdict. On the host, with a fake microsecond clock: every receive callback is sampled in every build type, a callback slower than 1 ms is outside the 1 ms counts, and processing ends at the callback's first send while the total runs to its return. |
| `emb_http:PR-3` | t5 | **Network-measured; review.** Record RPS at eight connections (expectation 250) and history comparison. Workload errors, `emb_http:RR-3` and Debug `emb_http:AR-3` remain mechanised. |
| `emb_http:PR-4` | t2 | **Network-measured; review.** Record serial connection p50 (expectation 25 ms) and device accepts under max-connection client load (expectation 150/s), alongside client rate/stalls and history. Accept counts use the board counter, but the measurement interval/load crosses Wi-Fi, so the rate is not device-internal. Failed exchanges or missing required stats remain mechanised failures. |
| `emb_http:PR-5` | t3 | **Network-measured; review.** At each swept size from 16 KiB, record 20 transfers and p10/median/min throughput (expectation p10 400 KB/s), plus history comparison. Review trends with conditions and RF health. Completion/truncation checks remain mechanised, with no speed gate. |
| `emb_http:PR-6` | t20 | **Network-measured; review.** Record aggregate and stall-free throughput at max connections (stall-free expectation 600 KB/s), stalls and history comparison. Complete transfers and zero failed lwIP allocations remain mechanised requirements. |
| `emb_http:PR-7` | t4 | **Network-measured; review.** Record buffered upload throughput (expectation 200 KB/s) and checksum/size observations at the accepted boundary, plus history comparison. No upload-speed verdict. |
| `emb_http:PR-8` | t11 | 256 KB download bit-exact |
| `emb_http:PR-9` | t20 | **Network-measured; review.** Record worst inter-read gap and comparison with history. The documented expectation is twice `retransmission_timeout_ms` (this adapter's `LWIP_TCP_RTO_TIME`) in seconds plus the driver's segment-delivery allowance; it and the recorded 10% reference comparison are informational, not limits. Complete transfers and allocation checks remain mechanised. |
| `emb_http:RR-1` | t8 | 0 slots leaked after 100 RSTs; immediate full-capacity accept |
| `emb_http:RR-2` | t21 | After 1,000 events rotating through a peer RST mid-request, a malformed request line (`400`), a header line over the cap (`431`) and a slowloris head, a fresh client's `/ping`, timed from connect to the full response, completes within 1 s while two slowloris heads still hold their slots, and the device reclaims those through the header timeout; every abuse request gets its expected status |
| `emb_http:RR-3` | t5; `tests/device/main.cpp` — `tcp-refuses-one-past-slot-cap`; `pico_http_lwip_raw_tests` — `RefusesAConnectionWhenEverySlotIsTaken`; `pico_http_posix_tests` — `ASlotShortageRefusesTheExtraConnection` | 9th connection receives a TCP RST; 8 existing connections are unaffected. Device case: hold the active profile MAX_CONNECTIONS live peers; one more gets ERR_RST with no HTTP bytes, refusals_slot_full increments once, and every original peer still receives its exact response. Evidence covers the library lwIP glue over loopback, bypassing the CYW43 Wi-Fi path. On the host, over loopback lwIP: with every slot taken the next connection is refused at the TCP layer and reported through `on_refused()`. The connection past the cap is accepted and closed with RST, `on_refused()` fires once, and the others are unaffected. |
| `emb_http:RR-4` | t7, t21 | t7 under mixed load and t21 under abuse, each recording its duration: no request errors (t7), no failed lwIP allocation from its heap or its pbuf, segment and `PBUF_ROM` pools (t7; the `err` of each pool in `/transport_stats`, and `alloc_failures`), heap inside `emb_http:AR-1`'s bound (both) and flat (t7), every slot free once the load stops (`active_connections` back to the measuring connection within 20 s), and `accepts` plus the connections open at the reset (reported by `/stats/reset`) equal every disconnect reason plus `active_connections`, the timeout total its kinds and `parse_errors` its classes. |
| `emb_http:RR-5` | t6 | Reuse rate ≥ 99 %, adjudicated by the run: every request after the first on a connection and within the keep-alive limit counts as one relying on reuse, so a server closing early lowers the rate rather than shortening the denominator |
| `emb_http:RR-6` | t22 | Every slot at once holds a backpressured 64 KiB download with 8 KiB of requests pipelined behind it, more than any profile's receive window; then every response is bit-exact and complete, `rx_window_throttle_events` is at least `MAX_CONNECTIONS`, `rx_overflow_drops` is 0, lwIP reported no failed allocation from its heap or its pbuf, segment and `PBUF_ROM` pools, and the device still serves. The pool's high-water mark since boot and `tcp.memerr`, which also counts writes for which `tcp_write` returned `ERR_MEM`, are recorded beside the verdict |
| `emb_http:BR-1..BR-11` | t10 (`Boundary matrix`); t5 (`emb_http:BR-6`); `pico_http_lwip_raw_tests` — `RefusesAConnectionWhenEverySlotIsTaken` (`emb_http:BR-6`); `pico_http_posix_tests` — `ASlotShortageRefusesTheExtraConnection` (`emb_http:BR-6`) | Over the wire t10 reaches `emb_http:BR-1`, `emb_http:BR-3`, `emb_http:BR-5`, `emb_http:BR-8`, `emb_http:BR-9` and `emb_http:BR-11`, each answered with the status and close semantics emb-http's boundary table states. `emb_http:BR-6` is the connection cap, which belongs to t5: the connection past the cap is accepted and closed with a reset, and no HTTP bytes follow. `emb_http:BR-2`, `emb_http:BR-4`, `emb_http:BR-7` and `emb_http:BR-10` are emb-http's parser and headers tests, which reach limits t10 cannot drive over the wire. |
| `emb_http:BR-12` | t19 | The deferral cap and its `503` are emb-http's tests; t19 exercises deferral on the board, including the stranded-deferral check. |
| `emb_http:BR-13` | None here | emb-http's `OversizedResponseHeadYields500NotSilentClose` and `OversizedResponseHeadSendsOnlyTheFixed500` establish it. |
| `emb_http:BR-14` | t17, t18 | emb-http's `set_body` tests establish the cap and the fixed `500`. On the board t17 serves buffered and static bodies and answers `413`-free sizes up to the cap, and t18 checks that copied bodies leave no heap behind. |
| `emb_http:TR-1` | t14, t9; `pico_http_lwip_raw_tests` — `TimeoutScanClosesAConnectionAtItsDeadline`, `ClearedTimeoutDoesNotFire`; `pico_http_posix_tests` — `EachTimeoutKindTearsDownWithItsReason` | Device timer correctness remains mechanised. The network-observed closures in t9/t14 are robustness checks, not performance expectations. t14 adjudicates the ± 200 ms. t9 establishes the defence rather than the precision: it drips one header byte per second, so it cannot resolve better than that, and its band is 4,500–7,500 ms. What t9 answers is that the connection is closed at all, that `disconnect_timeout_header` counts it, and that a parallel client stays served meanwhile. On the host, through `run_timeout_scan()`: the deadline fires at its time and not before, and a cleared deadline does not fire. On the POSIX transport the deadline fires at its time and not before, with the reason of its kind, on a test-owned clock. |
| `emb_http:TR-2` | `pico_http_posix_tests` — `EachTimeoutKindTearsDownWithItsReason` | On the POSIX transport the deadline fires at its time and not before, with the reason of its kind, on a test-owned clock. emb-http's band tests cover the service's deadline. |
| `emb_http:TR-3` | t14, t6; `pico_http_posix_tests` — `EachTimeoutKindTearsDownWithItsReason` | Device timer correctness and network-observed idle closure remain mechanised robustness checks. Idle close at configured value ± 200 ms. On the POSIX transport the deadline fires at its time and not before, with the reason of its kind, on a test-owned clock. |
| `emb_http:TR-4` | t12; `pico_http_posix_tests` — `EachTimeoutKindTearsDownWithItsReason` | Device deadline correctness and network-observed reclamation remain mechanised robustness checks. t12 establishes on device that the write stall fires and the parallel probe stays served within the limits of the `emb_http:AR-5` row; it checks `disconnect_timeout_write >= 1` and not when the timeout landed. On the POSIX transport the deadline fires at its time and not before, with the reason of its kind, on a test-owned clock. |
| `emb_http:TR-5` | `pico_http_lwip_raw_tests` — `LocalCloseDrainsQueuedBytesBeforeClosing`, `DrainLingerExpiryAbortsAStalledClose`; `pico_http_posix_tests` — `CloseClientDeliversQueuedBytesThenCloses`, `DrainLingerExpiryTearsDownWithTimeoutDrain`, `ArmTimeoutIgnoresDrain`, `ConnectionCloseDrainsThenClosesAsServerClosed`, `BytesSentDuringADrainAreReadAndDiscarded`, `DrainTimeoutResetsThePeer`, `DrainTimeoutWithAnEmptyRingResetsThePeer` | Host-side only: t14 measures the idle and header timeouts and does not observe the linger. On the host, over loopback lwIP: queued bytes reach the peer before the close completes, and a peer that never acknowledges is cut off when the linger expires, by an abort that sends the peer a reset and no FIN (lwIP may still reference the transmit ring). On the POSIX transport: bytes queued in the ring all reach the peer before FIN, the close completes as `server_closed` when the peer closes, and a peer that never closes is reset when the linger expires, counted as `timeout_drain`. On the POSIX transport the sink hears nothing sent during a drain, and a linger that expires with bytes still queued resets the peer. |
| `emb_http:TR-6` | t19; `pico_http_posix_tests` — `EachTimeoutKindTearsDownWithItsReason` | Deferred window bounded; expiry disconnects `timeout_handler` and makes the late `respond()` inert. On the POSIX transport the deadline fires at its time and not before, with the reason of its kind, on a test-owned clock. |
| `emb_http:NR-1..NR-10` | None here | Protocol conformance is emb-http's: its `emb_http_http_tests` and fuzz targets establish each row. The adapters deliver bytes and add no protocol behaviour. t10 exercises request framing, chunked decoding, `HEAD`, leading CRLF and `Expect` over the wire on the board. |
| `emb_http:OR-1` | t8; t13; t7; `pico_http_posix_tests` — `PeerCloseReportsPeerClosed`, `PeerResetReportsPeerReset`, `SendToAResetPeerFailsTheConnectionAsPeerReset`, `SendToAClosedPeerIsPeerResetAndRaisesNoSigpipe`, `AResetWhileBytesAreQueuedReportsPeerReset`, `CloseServerTearsEveryConnectionDownAsServerClosed` | On device t8 checks `disconnect_peer_reset` under an RST burst, t13 `rx_window_throttle_events` and `rx_overflow_drops`, and t7 `post_init_heap_growth_bytes`. `PosixTransport` reports `peer_closed`, `peer_reset` and `server_closed` for the matching causes. A write that finds the peer gone, by reset or by close, is `peer_reset` and raises no `SIGPIPE`. |
| `emb_http:OR-2` | The bench image's `/stats` (read by t1–t22); the `consumer` cases `default` and `p8-rp2350` run `consumer_smoke` | `GET /stats` and `POST /stats/reset` are emb-http's routes; the board's stats deltas and resets show the adapter's counters reach them. The consumer cases prove installed profile linkage, not endpoint schemas. |
| `emb_http:OR-3` | The bench image's `/limits`; the `consumer` cases `default` and `p8-rp2350` | JSON reports the compiled limits the boundary and timeout cases read; emb-http's `emb_http_bench_tests` establish the field set. The client can fall back when `/limits` is unavailable. |
| `emb_http:OR-4` | The bench image's `/info`; `examples/bench/main.cpp` (`LwipBenchPlatform::identity()` and `info_pairs()`); the `consumer` cases `default` and `p8-rp2350` | JSON identity matches the built version, board and profile, and the run conditions include `wifi_pm`. The bench bootstrap reads `/info`; emb-http's `emb_http_bench_tests` establish the field set. |

### Device loopback evidence

The autonomous `tests/device/` image uses `127.0.0.1`, not a joined Wi-Fi
link. Build it with `HOUSE_MATRIX_PROFILE=default` and
`HOUSE_MATRIX_LWIPOPTS=pico_http_device_lwipopts` using
`python3 dev.py build --tree firmware`. The README gives the complete command;
the family device-test procedure defines console attachment and the verdict.
The fallback configuration builds a diagnostic image whose four cases FAIL.
Each case has a bounded wait, and the image shares an 18.5 s deadline after
console attachment. It emits no throughput or latency measurements.

For emb_http:AR-9, timer attempts are eligible only after the mainline arms the duplicate
publisher for a parked request. The timer claims the arm with an exchange before
attempting publication. Immediately after the bracketed `respond()`, the mainline
masks interrupts and retires the arm with its own exchange before restoring
interrupts. Thus eligibility ends either at the timer's claim or when mainline
masks interrupts; no sleep, wait or network polling occurs in the eligible
interval. The masked exchange retry loop contributes no IRQ-observable
instructions. A trial missed by the timer still requires the exact mainline
response, but contributes no landing. Only callbacks observing the bracket set
count toward coverage.

The Release RP2350 instruction-count model uses g <= 64 interrupts-enabled
instructions outside the bracket per eligible interval and s >= 9 inside it.
In both profiles, the outer routine has at most 13 instructions through the
IRQ-mask instruction, and the inner routine has at most 12 marker/prologue/
epilogue instructions outside the operation. Counting even setup before arming
gives an upper bound of 25; rounding up to 64 leaves margin. The bounds are
checked against the linked `race_publishers` and `mainline_complete`
disassembly in both profiles. Seven argument setup
instructions and the call inside the bracket, plus the first instruction of
`respond()` before it masks interrupts, provide the lower bound of nine;
remaining enabled instructions in `respond()` are omitted. Thus q <= 64/73
and q^256 <= 2.352e-15, below 1e-9. The model assumes independent interrupt phases across
attempts. Requiring 256 observed landings provides statistical coverage, not
proof of every interleaving. The case fails if its deadline or attempt cap is
reached without enough landings; failure reports the attempt and landing counts.
