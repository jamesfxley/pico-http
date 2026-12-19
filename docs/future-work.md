# Future work

Work deliberately not done, one entry per deferral, in the form `EN-03.7`
defines.

## FW-1 — Pico W (RP2040) validation

### What is absent

Configuration fails for Pico W (RP2040), and no board run exists (AR-12). No
RP2040 footprint budget is specified.

### Why it is not built

Validation needs a Pico W on the bench. Admitting the board before its run and
budget exist would claim support that no record shows.

### What would have to be true to build it

The device suite runs on a Pico W through the repository's device path with
the measurements recorded in a run record, an RP2040 footprint budget is
specified, `PLATFORM rp2350` is dropped from this library's bootstrap, and the
specification and README hardware rows are updated.

### Version cost

Not breaking under `EN-06.1`: it admits one more board and removes no accepted
configuration.

### Affected repositories

pico-http.

## FW-2 — Handler execution on the second core

### What is absent

All lwIP, transport and handler work runs in the cyw43 async-context path on
one core, so handler CPU time adds directly to network-path latency. The
deferred-completion API that admits moving it is built and specified: a handler
returns `Disposition::PENDING` and resolves the request later through
`respond()` (`emb_http:AR-9`, `emb_http:BR-12`, `emb_http:TR-6`). The executor that would run that work on the
second core, `IHandlerExecutor`, does not exist. The service and the seam belong to emb-http; the second-core
platform work belongs here.

### Why it is not built

The API defines lifetime and ownership. The executor needs cross-core memory
ordering. One allocation decision remains. The pooled response body vector
would be written from the second core, and newlib `malloc` is not
multicore-safe without the SDK's lock wrapping. Either the pooled bodies are
reserved at init, which retires `emb_http:AR-1`'s bounded copied-body exception, or the
SDK's malloc locking is enabled and measured against `emb_http:AR-3`'s p99 lock-hold
budget.

### What would have to be true to build it

The pooled-bodies or malloc-locking decision is taken. Then lwIP, the
transport, the parser and the response writer stay on the first core; handlers
run on the second through static bounded SPSC queues with a multicore-FIFO
doorbell; queue overflow answers 503 through `emb_http:BR-12`; and with no executor
registered the service keeps the existing behaviour. Acceptance: `emb_http:AR-3`'s p99
lock hold stays within budget under 8 connections, `/ping` latency stays
within the reference record (`examples/bench/baselines/`) while a heavy
route saturates the second core, the bench suite (t1–t22) passes, a
24-hour soak passes and post-init heap growth is zero.

### Version cost

Not breaking under `EN-06.1` for the executor seam, which is additive and
inert until an executor is registered. Breaking if pooled bodies are reserved
at init, because that retires a specified guarantee (`emb_http:AR-1`).

### Affected repositories

pico-http and emb-http.

## FW-3 — Server-side TLS

### What is absent

The server speaks cleartext HTTP only. There is no TLS listener and no
certificate handling.

### Why it is not built

TLS depends on the second-core executor because handshakes are CPU-heavy
(FW-2). Building TLS first would put the most expensive operation the server
performs directly in the network path, on the core that also runs lwIP.

### What would have to be true to build it

FW-2 is built. Then TLS goes through mbedTLS (`pico_mbedtls`) and lwIP's
`altcp_tls`, server-only, behind the `ITcpTransport` seam. With a 4 KB maximum
fragment length a connection costs roughly 10–12 KB, against roughly 33 KB at
16 KB fragments, so the TLS connection count becomes its own knob over a
static `mbedtls_memory_buffer_alloc_init` pool. Crypto is ECDHE-ECDSA with a
P-256 certificate in flash, session tickets, the RP2350's SHA-256 hardware and
no dependency on wall-clock time; mutual TLS stays out of scope. The RP2350 is
the only target, since FW-1 is unbuilt. Acceptance, made normative in the
specification revision that lands it: handshake p99 measured on device with 4
concurrent TLS connections, and plain-HTTP behaviour identical to before.

### Version cost

Breaking under `EN-06.1`. The NOCOPY transmit contract does not survive TLS,
because mbedTLS encrypts into its own buffer, so `send_credit` semantics
change and the zero-copy claim in the specification stops being true as
written. The resource budgets are replaced rather than extended.

### Affected repositories

pico-http.

## FW-4 — Built

The bench reference records, run on 0.2.0, are in
`examples/bench/baselines/`.

## FW-5 — Dropped

The POSIX transport left this repository; its deferral is `posix-http:FW-5`.

## FW-6 — A CI firmware cell with the device lwIP options

### What is absent

No CI job builds firmware with `pico_http_device_lwipopts`, the whole-build
lwIP configuration of `tests/device/lwipopts.cmake`. The firmware cells of CI
set `HOUSE_MATRIX_LWIPOPTS` to `pico_http_lwipopts_fallback` only, so a break
in the device configuration is found in a device session and not by CI.

### Why it is not built

A further firmware cell adds a full firmware build to every CI run for a
configuration that only the device-test image uses.

### What would have to be true to build it

The `firmware` group of `house.toml` gains a leg whose `lwipopts` is
`pico_http_device_lwipopts`, building the firmware tree without flashing it,
and the added CI time is accepted.

### Version cost

Not breaking under `EN-06.1`: it changes CI and no installed interface.

### Affected repositories

pico-http.

## FW-7 — The installed package checks the emb-http it finds

### What is absent

The installed package does not check, when it is found, that the emb-http
package it finds has the version and the sizing profile the package was built
with. Its configuration file calls `find_dependency(emb_http CONFIG)` with no
version and no profile test, so any emb-http package that provides a
configuration is accepted. The profile changes the class layouts that the
package's archives were compiled with.

Only one later check exists. `emb_http::HttpService` compares the caller's
profile binding with its library's at construction and aborts on a mismatch;
that covers the service's own layout at run time, not the layouts of the
adapter classes in this package, and not the version.

### Why it is not built

A configure-time check needs the version and profile of the emb-http that the
package was built with recorded in it, and a decision on how far a version may
differ. No consumer gate case pairs the package with a different emb-http, so
nothing exercises a mismatch.

### What would have to be true to build it

The package configuration records the emb-http version and profile it was built
with, requests that version in `find_dependency` and fails with a message
naming both profiles when the consumer's differs. A consumer gate case for each
refusal is added.

### Version cost

Breaking under `EN-06.1` for a consumer that pairs the package with another
emb-http version or profile: it configures today and would fail to configure.

### Affected repositories

pico-http.
