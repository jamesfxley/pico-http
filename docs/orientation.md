# pico-http

pico-http is the Pico 2 W (RP2350) lwIP raw-API transport for emb-http's
HTTP/1.1 server, with a POSIX socket transport for Linux hosts.
It depends on emb-http, which holds the portable core, and on emb-util; its
firmware examples also use pico-logging. It
uses House through the pinned pico-tooling family. This guide covers local
commands, layout and constraints.

The [pinned standard](../infra/house/standard/README.md) owns engineering
and C++ policy.

## Commands

`python3 dev.py check --ci` runs offline gates; `--list` names them.
`python3 dev.py build` configures, clean-builds and tests enabled trees.
`python3 dev.py build --tree host` selects the host tree.
`python3 dev.py gate consumer` builds relocated installed consumers.
`python3 dev.py format --check` and `python3 dev.py lint` run the tool groups.
The [family routes](../infra/agents/AGENTS.md) name the pinned guides.

Firmware needs `PICO_SDK_PATH` and an application lwIP target. The benchmark
needs non-empty credentials:

```sh
BUILD_ARGS='-DPICO_LWIPOPTS_TARGET=pico_http_lwipopts_fallback
-DPICO_HTTP_WIFI_SSID=placeholder-ssid
-DPICO_HTTP_WIFI_PASSWORD=placeholder-password' python3 dev.py check --ci
```

The matrix maps `HOUSE_MATRIX_PROFILE` to `PICO_HTTP_PROFILE`, which
`CMakeLists.txt` writes to emb-http's `EMB_HTTP_PROFILE`. Both named profiles
have host tests and footprint budgets in `pico.toml`.
`HOUSE_MATRIX_SANITIZE=address` or `thread` enables the sanitiser tree.
[Device benchmarks](../examples/bench/README.md) provide separate hardware
evidence.

## Layout

- `src/tcp/lwip_raw/` holds the generic lwIP raw-API transport, which takes its
  platform services through `ILwipPlatform`; its CMake target builds with the
  Pico SDK's lwIP in firmware builds and, in a build without the SDK, with the
  lwIP targets named by `PICO_HTTP_LWIP_TARGET`; firmware never takes that
  variable. An installed package offers it as the `lwip_raw` component, which
  needs the consumer's lwIP in a package built without the SDK and uses the
  SDK's lwIP in a firmware package. Host tests build it over a loopback lwIP
  (`tests/lwip_raw/`), and their configure fails when the host lwIP is
  missing. The consumer gate proves the component from an installed package:
  `tests/consumer-lwip-raw/` builds a consumer against an lwIP target it
  creates with `tests/lwip_raw/host_lwip.cmake`, the file the host tests and
  the producer also use.
- `src/tcp/lwip_pico_cyw43/` holds the Pico cyw43 implementation of emb-http's
  transport interface and the `make_http_service()` factory.
- `src/tcp/posix/` holds `PosixTransport` for Linux hosts: the application
  calls `poll_once()` on its own thread, and the target needs no lwIP. It is
  built when the system is Linux and the build is not firmware, and the package
  exports it with the host targets; the consumer gate links it, and
  `tests/posix/` runs it over loopback sockets.
- `src/lwipopts/` asserts the application configuration that any platform
  needs, in one translation unit; the Pico glue asserts its own options in
  `src/tcp/lwip_pico_cyw43/`. `src/lwipopts_reference/` supplies an explicitly
  selected reference configuration. Neither is linked automatically.
- `examples/bench/` is the firmware image that implements emb-http's bench
  `Platform`; `tests/device/` is the on-device loopback test image.
- `docs/` holds this repository's requirements, architecture and usage.
  Deliberately deferred work is in `docs/future-work.md` (EN-03.7).

The portable core (service, parser, slot table, scheduler, `TxRing`, sizing
configuration, fakes and the bench library) comes from emb-http, fetched at a
pinned revision by `CMakeLists.txt`. `FixedString`, byte accessors and
`HeapWatermark` belong to emb-util. Only the benchmark links `HeapWatermark`.

## Conventions

### House policy

The [pinned engineering standard](../infra/house/standard/README.md) owns
common rules. The [family routes](../infra/agents/AGENTS.md) name the guides.

### Repo specifics

- Host targets take `-Werror` through `pico_http_strict`. Firmware applies it
  per owned source with `house_cxx_werror_sources`, because SDK INTERFACE
  libraries add vendor sources to linking targets. The build-log check catches
  unregistered owned sources.
- `docs/technical-specification.md` owns AR-8, AR-10, AR-12, AR-15 and
  AR-16. The other requirement IDs are emb-http's at v0.1.0 and are cited
  `emb_http:<ID>` (EN-02.8).
- The [allocation model](architecture.md#allocation) records that the
  adapters allocate nothing after start-up. Protocol tolerances and boundary
  behaviour belong to emb-http.
- The [porting guide](usage-guide.md#porting-to-another-lwip-platform)
  describes the lwIP bindings. New size overrides need `static_assert`
  bindings so the layers cannot drift (AR-10); the window binding is asserted
  in `src/lwipopts/` and in `lwip_raw_transport.cpp`.
- The [baseline guide](../examples/bench/baselines/README.md) owns run names,
  conditions and comparison rules.
- Changes land as squash commits, with the title and body taken from the pull
  request.
