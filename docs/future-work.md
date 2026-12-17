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

## FW-5 — The POSIX transport on hosts other than Linux

### What is absent

`pico_http::posix` is built only on Linux. macOS, the BSDs and Windows
configure without it.

### Why it is not built

The transport creates its sockets and pipe with `accept4()`, `pipe2()` and the
`SOCK_NONBLOCK` and `SOCK_CLOEXEC` flags, which Linux and some BSDs provide. A
host without them sets the flags afterwards with `fcntl()`, a variadic call
that the repository's lint forbids without a suppression, and nothing here
runs on those hosts to test it. Windows has no `poll(2)` or `pipe2()`.

### What would have to be true to build it

A host that provides the calls above is added to the build condition and its
host tests run in CI. A host that lacks them needs a design for setting the
flags that the lint accepts, or an approved suppression, and a test run on that
host.

### Version cost

Not breaking under `EN-06.1`: it adds a target on hosts that lack it.

### Affected repositories

pico-http.
