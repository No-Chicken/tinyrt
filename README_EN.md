<a id="top"></a>

<p align="right"><a href="README.md">中文</a> | <b>English</b></p>

<h1 align="center">TinyRT</h1>

<p align="center">A WebAssembly app runtime for MCUs. Install apps on small devices the way you do on a phone.</p>

<p align="center">
  <img src="https://img.shields.io/badge/version-0.4.9-blue" alt="core 0.4.9">
  <img src="https://img.shields.io/badge/License-GPL3.0%20%2B%20App%20Exception-green" alt="GPL-3.0 + Application Exception">
  <img src="https://img.shields.io/badge/Wasm-WAMR%20AOT-654ff0" alt="WAMR AOT">
  <img src="https://img.shields.io/badge/API%20Level-13-purple" alt="API Level 13">
  <a href="https://github.com/No-Chicken/tinyrt/stargazers"><img src="https://img.shields.io/github/stars/No-Chicken/tinyrt.svg" alt="GitHub Stars"></a>
</p>

<p align="center">
  <a href="#why">Why</a> ·
  <a href="#arch">Architecture</a> ·
  <a href="#levels">API Levels</a> ·
  <a href="#port">Porting</a> ·
  <a href="#docs">Docs</a> ·
  <a href="#contributing">Contributing</a> ·
  <a href="#license">License</a>
</p>

TinyRT lets embedded devices install and run third-party apps separately from the firmware. Apps are written in C, compiled to WebAssembly plus device AOT, and packed as a single `.trpkg`. The device validates the package, installs it atomically and runs it in a bounded sandbox, without rebuilding the firmware.

TinyRT currently runs on the [Magie pendant](https://github.com/No-Chicken/Magie) (ESP32-S31). To write apps, go straight to the [TinyRT SDK](https://github.com/No-Chicken/tinyrt-sdk).

<a id="why"></a>

## Why TinyRT

- **Apps without reflashing**: apps install, update and uninstall independently of the firmware, and keep their save data across updates.
- **Sandbox and permissions**: an app can only use the permissions in its manifest. Every callback has time and memory limits, and a crashing app cannot take the system down.
- **Atomic installs**: power loss or an interrupted transfer never leaves half a package. A damaged package is quarantined on its own and the other apps stay available.
- **AOT speed**: a pinned WAMR toolchain produces native device code, fast enough for 30 FPS full-screen games.
- **One package everywhere**: a single ABI and package format, so the same `.trpkg` installs over USB, Bluetooth or the phone app on any compatible device.
- **Backward compatible**: capabilities grow by API Level, and older apps keep working on newer firmware.

<a id="arch"></a>

## Architecture

```mermaid
flowchart TB
    A["App .trpkg<br/>Wasm + AOT + resources"] -->|USB / BLE / phone app| B
    subgraph B["TinyRT core (this repo)"]
        direction LR
        P["Validate<br/>package"] --> S["Store<br/>store"] --> M["Sessions<br/>manager"] --> W["Run Wasm<br/>WAMR"]
    end
    B --> C["Host port<br/>display, input, audio, network, storage"]
    C --> D["Hardware<br/>ESP32-S31 and others"]
```

This repository holds only the portable parts: the runtime, contracts and core tests. Board adapters (display, BLE, NVS) live in the product repository, for example Magie's `esp32/components/tinyrt_port`.

<a id="levels"></a>

## API Levels

| API Level | Adds |
|---|---|
| 1–4 | Drawing, touch, keys, clock, save data, audio, haptics, microphone, IMU, sprites and framebuffers |
| 5 | Localized app names, text wrapping and measurement, 8 KiB saves |
| 6–7 | HTTPS requests, per-session Wi-Fi credentials |
| 8–9 | External text input, HTTP/WebSocket/TCP/UDP |
| 10 | Opus voice codec |
| 11 | App-bundled fonts at any size |
| 12 | Edge gesture ownership, app-initiated exit |
| 13 | Nearby device link (ESP-NOW), no router needed |

The first firmware for each Level is in the SDK [compatibility matrix](https://github.com/No-Chicken/tinyrt-sdk/blob/main/specs/compat-matrix.md). Details are in the [CHANGELOG](CHANGELOG.md).

<a id="port"></a>

## Porting to your device

1. Fetch the pinned WAMR revision from [dependencies.lock.json](dependencies.lock.json) and apply the patches in [patches/](patches/).
2. Add the C sources of `runtime/` and `protocol/` to your firmware build. The ESP-IDF platform layer is in [ports/esp-idf](ports/esp-idf/README.md).
3. Implement the host callbacks: display, input, clock, transactional storage, plus whatever audio or network capabilities you want to expose.
4. Pack an example app with the SDK, then install and run it on the device.

The behavior a host must provide is described in [Host integration](docs/host-integration.md).

## Build and test

In a Windows x64 MSVC developer terminal:

```sh
python scripts/fetch_wamr.py
cmake -S . -B build -G Ninja
cmake --build build && ctest --test-dir build --output-on-failure
```

Dependencies, the desktop runner and the microphone replay tools are in [Build and test](docs/build.md).

<a id="docs"></a>

## Docs

| Topic | Where |
|---|---|
| Build, tests, desktop runner | [docs/build.md](docs/build.md) |
| Host integration, repository boundaries, protection policies | [docs/host-integration.md](docs/host-integration.md) |
| App interface (authoritative headers) | [contracts/guest-v1.h](contracts/guest-v1.h) · [contracts/guest-gfx-v1.h](contracts/guest-gfx-v1.h) |
| Package format and BLE negotiation | [specs/package.md](specs/package.md) |
| App store format | [specs/store.md](specs/store.md) |
| Versioning rules | [specs/versioning.md](specs/versioning.md) |
| Graphics and scheduling | [specs/graphics-scheduling-v1.md](specs/graphics-scheduling-v1.md) · [specs/graphics-raster-v1.md](specs/graphics-raster-v1.md) |
| Phone app management | [specs/mobile-management.md](specs/mobile-management.md) |
| Host protection semantics | [specs/host-protection.md](specs/host-protection.md) |

<a id="contributing"></a>

## Contributing

To keep the open-source community unified and the ecosystem healthy, please follow the license. Please also avoid ad-hoc changes to the ABI, package format or protocols: forks that change them break the shared `.trpkg` packages everyone else uses. If you want to port to new hardware or need a new capability, propose it and we will add it to the official release together.

For feature requests and bug reports, write a detailed description (symptoms, steps to reproduce, versions, logs) before opening an issue or PR.

<a id="license"></a>

## License

TinyRT is licensed under [GPL-3.0](LICENSE) with [additional terms and the TinyRT Application Exception](ADDITIONAL-TERMS.md). WAMR is fetched separately and keeps its upstream Apache-2.0 license.

- **Firmware or products that incorporate TinyRT must release their complete source under GPL-3.0 when distributed**, keep the original attributions and state that they are based on TinyRT.
- Apps (`.trpkg`) that run only through the public interface are not bound by the GPL; authors choose their own license.
- Modified versions must be marked as modified, must not claim to be official or independently developed, and must not use the TinyRT or Magie names to suggest endorsement.
- By submitting a PR you agree to license your contribution under the same terms.

<p align="right"><a href="#top">Back to top ↑</a></p>
