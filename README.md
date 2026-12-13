# pico-http

[![CI](https://github.com/jamesfxley/pico-http/actions/workflows/ci.yml/badge.svg)](https://github.com/jamesfxley/pico-http/actions/workflows/ci.yml)

pico-http serves HTTP from a Raspberry Pi Pico 2 W over lwIP and from a Linux
host over POSIX sockets. It is the transport adapter of
[emb-http](https://github.com/jamesfxley/emb-http), the portable HTTP/1.1
server core, which moved there from this repository. The adapters implement
`ITcpTransport`; `HttpService`, the parser and the sizing profiles are
emb-http's.

All adapter symbols live in `namespace pico_http` with headers under the
`pico_http/` prefix. The core's symbols live in `namespace emb_http` with
headers under `emb_http/`.

## Quick start

```cmake
include(FetchContent)
FetchContent_Declare(pico_http
    GIT_REPOSITORY https://github.com/jamesfxley/pico-http.git
    GIT_TAG v0.2.0)  # pin the release you build against
set(PICO_HTTP_BUILD_FIRMWARE ON CACHE BOOL "")
set(PICO_LWIPOPTS_TARGET app_lwipopts)  # the INTERFACE target carrying your lwipopts.h
FetchContent_MakeAvailable(pico_http)

target_link_libraries(app PRIVATE pico_http::lwip_pico_cyw43 emb_http::core)
```

Your application provides lwIP’s `lwipopts.h`. `PICO_LWIPOPTS_TARGET` must
name the INTERFACE target carrying it; configuration fails without that
target. There is no default because the SDK compiles lwIP into each linking
target, and differing configurations would produce incompatible copies.
`pico_http::lwipopts_fallback` is a reference configuration to copy or select
explicitly.

<!-- example: readme_quick_start -->
```cpp
#include <emb_http/emb_http.hpp>
#include <pico_http/tcp/lwip_pico_cyw43/default_service.hpp>

auto server = pico_http::make_http_service();  // firmware builds
const bool routed = server->add_route(
    "GET", "/status",
    [](const emb_http::HTTPRequestView&, emb_http::HTTPResponse& res) {
        res.set_body("ok");
        return emb_http::Disposition::COMPLETE;
    });
if (!routed) { /* the method or pattern is too long */ }
if (!server->start(80)) { /* port bind failed */ }
```

Routes, body modes, keep-alive, timeouts, limits, statistics and the host
test double are emb-http's; its [usage
guide](https://github.com/jamesfxley/emb-http/blob/v0.1.0/docs/usage-guide.md)
covers them. This repository's [usage guide](docs/usage-guide.md) covers the
firmware setup, the Linux host transport, a port to another lwIP platform and
the benchmark image.

## Layout

| Target | Contents |
|---|---|
| `pico_http::lwip_raw` | `LwipRawTransport`, the generic lwIP raw-API transport. Its sources name no Pico SDK header and take the lwIP lock, clocks, periodic scan and completion path from `ILwipPlatform`. It builds in firmware builds against the SDK's lwIP, and in a build without the SDK that names its lwIP in `PICO_HTTP_LWIP_TARGET`; host tests build it over a loopback lwIP |
| `pico_http::posix` | `PosixTransport`, a transport over non-blocking POSIX sockets for Linux hosts. The application calls `poll_once()` on its own thread and every callback runs inside it; `poll(2)` supplies readiness and a self-pipe wakes it for deferred completions. It needs no lwIP and no Pico SDK, is never built for firmware or on a host that is not Linux, and installs with the host package |
| `pico_http::lwip_pico_cyw43` | `LwipPicoCyw43Platform` (cyw43_arch, async context, critical section), `LwipPicoCyw43Transport` and `make_http_service()` from `pico_http/tcp/lwip_pico_cyw43/default_service.hpp` (firmware builds only) |
| `pico_http::lwipopts_assertions` | What the generic lwIP transport requires of the application's `lwipopts.h`; the Pico glue asserts `NO_SYS == 1` itself. Assertions only; it defines no lwIP option |
| `pico_http::lwipopts_fallback` | A reference configuration meeting them, to copy or to name in `PICO_LWIPOPTS_TARGET`. Outside the automatic link graph |

The core targets are emb-http's: `emb_http::core` (the umbrella),
`emb_http::config`, `emb_http::util`, `emb_http::tcp`, `emb_http::http`,
`emb_http::bench` and `emb_http::testing`. The adapter targets link the ones
they need, so a consumer names `emb_http::core` itself for the umbrella header.
A package from this repository finds emb-http through `find_package(emb_http)`.

Product dependency pins live in CMakeLists.txt: emb-http and emb-util for the
library, and pico-logging for the firmware examples only.
The `infra` submodule supplies the pinned family and House build support.
Source overrides are explicit; sibling checkouts are not discovered.

## Serving from a Linux host

On a Linux host, link `pico_http::posix` and `emb_http::http`, give the
service a `PosixTransport` and call `poll_once()` in a loop on your own thread.
No thread is started for you. The transport listens on the IPv6 wildcard
address, which also accepts IPv4. The [usage guide](docs/usage-guide.md#serving-from-a-linux-host)
has the loop, its threading rules and how its receive window and drain close
differ from the lwIP transport. An installed host package exports the target:

```cmake
find_package(pico_http CONFIG REQUIRED)
target_link_libraries(app PRIVATE pico_http::posix emb_http::http)
```

## Building without the Pico SDK

`pico_http::lwip_raw` needs lwIP and nothing from the Pico SDK. A firmware
build always uses the SDK's lwIP. A build without the SDK takes its lwIP from
`PICO_HTTP_LWIP_TARGET`, the target or targets that supply lwIP's core
sources, the port's `arch/` headers (`cc.h`, `sys_arch.h`) and `lwipopts.h`.
When `lwipopts.h` comes from another target, name that target in
`PICO_LWIPOPTS_TARGET`. The variable is empty by default, which builds no
`lwip_raw` outside the host tests; setting it in a firmware build fails the
configure.

```cmake
add_library(app_lwip STATIC ${LWIP_SOURCES})  # lwIP core, port headers, lwipopts.h
set(PICO_HTTP_LWIP_TARGET app_lwip)
set(PICO_LWIPOPTS_TARGET "")  # app_lwip carries lwipopts.h
FetchContent_MakeAvailable(pico_http)
target_link_libraries(app PRIVATE pico_http::lwip_raw)
```

An installed package from such a build offers `lwip_raw` as a component, and
only that component needs the consumer's lwIP. The consumer sets
`PICO_HTTP_LWIP_TARGET` to its own lwIP targets, which must exist, before
requesting the component; §3.2 of the
[technical specification](docs/technical-specification.md) states what its
lwIP configuration must match:

```cmake
set(PICO_HTTP_LWIP_TARGET app_lwip)
find_package(pico_http CONFIG REQUIRED COMPONENTS lwip_raw)
target_link_libraries(app PRIVATE pico_http::lwip_raw)
```

A consumer that does not request the component, such as one using only
`pico_http::posix`, needs no lwIP and leaves the variable unset. Requesting the
component without the variable, with a name that is not a target, or from a
package built without `lwip_raw`, leaves `pico_http_lwip_raw_FOUND` false. With
`REQUIRED` the `find_package` error gives the reason, and with `COMPONENTS`
alone a warning gives it; with `OPTIONAL_COMPONENTS` nothing is printed, so
test the variable. A firmware
package exports `lwip_raw` against the SDK's lwIP: the same
`find_package(pico_http CONFIG REQUIRED COMPONENTS lwip_raw)` succeeds, and a
firmware consumer needs no `PICO_HTTP_LWIP_TARGET`.

The host tests build lwIP from `PICO_HTTP_HOST_LWIP_DIR` (default
`/opt/pico-sdk/lib/lwip`, lwIP 2.2.1, the copy in the toolchain image) with a
test-local `lwipopts.h`, and run `LwipRawTransport` over lwIP's loopback
interface with a fake `ILwipPlatform`. With the tests on in a build without the
SDK, the configure fails when that directory lacks `src/core/tcp.c` or the unix
port's `arch/cc.h`: set the variable to an lwIP source tree or turn the tests
off. A build that names `PICO_HTTP_LWIP_TARGET` runs no `lwip_raw` tests,
because they need the test tree's lwIP configuration; the configure prints a
status line saying so. A name in `PICO_HTTP_LWIP_TARGET` that is not a target
fails the configure at the end of the top-level `CMakeLists.txt`. The device
suite covers the Pico glue and the CYW43 path.

## Building and tests

Initialise the pinned dependencies with `git submodule update --init
--recursive`. The family supplies build helpers, gates and the devcontainer.
`CMakeLists.txt` declares product revisions.

```sh
python3 dev.py check --ci
python3 dev.py build --tree host
python3 dev.py gate consumer
```

[docs/orientation.md](docs/orientation.md) explains the firmware inputs and
profile matrix. [The family build guide](infra/docs/build.md) covers shared
commands. Device benchmarks are separate from build and static-footprint checks.

Host tests are configured only when pico-http is the top-level project and
not cross-compiling. They cover the two transports; the core's tests run in
emb-http.

`tests/device/` checks TCP backpressure, receive-window reopening, connection
capacity and deferred completion over lwIP loopback. It bypasses CYW43 Wi-Fi
and needs no network join.
Select its lwIP configuration for the whole firmware build:

```sh
HOUSE_MATRIX_PROFILE=default \
HOUSE_MATRIX_LWIPOPTS=pico_http_device_lwipopts \
HOUSE_MATRIX_SSID=placeholder-ssid \
HOUSE_MATRIX_PASSWORD=placeholder-password \
python3 dev.py build --tree firmware
```

The placeholder credentials satisfy the separately built benchmark's configure
contract. Run `build-firmware/tests/device/pico_http_device_tests.uf2` using the
[device-test procedure](infra/guides/device.md#device-tests). The fallback CI
configuration builds the image but makes its cases report FAIL for missing
loopback options. The `pico_http::device_lwipopts` export is internal link
support; it is not an installed public module target.

## Sizing profiles

Every static allocation is sized from a compile-time profile. Two are shipped;
the `TCP_WND` and `PBUF_POOL_SIZE` columns are the reference lwipopts' values:

| Profile | Buffered body | TX ring | `TCP_WND` | `PBUF_POOL_SIZE` |
|---|---|---|---|---|
| `default` | 2 KiB | 4×MSS | 2×MSS | 24 |
| `p8-rp2350` | 8 KiB | 4×MSS | 4×MSS | 40 |

Select one whole-build at configure time:

```sh
cmake -B build-firmware -DPICO_HTTP_PROFILE=p8-rp2350 ...
```

`PICO_HTTP_PROFILE` decides the layout of both packages: configuring writes
its value to emb-http's `EMB_HTTP_PROFILE`, so one setting selects the
profile of the core and of the adapters, and no build mixes the two. The
profile selection propagates through `emb_http::config` to consumers,
transport sizes and lwIP options. Compile-time assertions check the bindings.
emb-http's [custom-profile
guide](https://github.com/jamesfxley/emb-http/blob/v0.1.0/docs/usage-guide.md#a-custom-profile)
covers replacement profiles, and the header caps are set there with
`EMB_HTTP_MAX_HEADER_NAME` and `EMB_HTTP_MAX_HEADER_VALUE`.

## On-device records

The benchmark image serves emb-http's shared benchmark routes over this
repository's lwIP transport, and emb-http's `tools/bench/bench.py` drives it.
The [benchmark suite](examples/bench/README.md) says how to run it, and the
[baseline guide](examples/bench/baselines/README.md) explains which results
decide a verdict and which are recorded for review.

Pico W (RP2040), second-core handler execution and server-side TLS are outside
the supported surface. Their constraints are in [future work](docs/future-work.md).

## Documentation

- [Documentation index](docs/README.md): what each document is for
- [Orientation](docs/orientation.md): commands, conventions and traps, before
  a first change
- [Contributing](CONTRIBUTING.md): how a change is proposed, and what the gates
  ask of it
- [Technical specification](docs/technical-specification.md): normative for
  the adapters; its requirement IDs, the performance targets it sets for the
  core's requirements and the traceability matrix
- [Architecture](docs/architecture.md): how the adapters work: the lwIP
  transport, its Pico glue and the POSIX transport
- [Usage guide](docs/usage-guide.md): firmware setup, the Linux host
  transport, a port to another lwIP platform, the benchmark image
- [Benchmark suite](examples/bench/README.md): the benchmark image, how to
  run emb-http's driver against it and what its cases check
- [Standing deviations](docs/deviations.md): scope-wide rule suppressions and
  their review dates
- [Releases](https://github.com/jamesfxley/pico-http/releases): what changed per
  release, and what to change in your code when an API broke

## Releases

Public API compatibility and release notes follow [EN-06.1 and
EN-06.3](infra/house/standard/engineering/06-release-and-versioning.md).
[Releases](https://github.com/jamesfxley/pico-http/releases) include migration
steps.

## AI-assisted development

This project is developed with AI assistance. People direct design, review and
acceptance; agents write and refactor code against the engineering standard.
Changes pass the repository gates before merging.

The terms in [LICENSE](LICENSE) apply, including its disclaimer of warranties.
