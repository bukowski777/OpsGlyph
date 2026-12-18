<picture>
  <source media="(max-width: 600px)" srcset="docs/brand/opsglyph-mobile.webp">
  <img src="docs/brand/opsglyph.webp" width="100%" alt="OpsGlyph — Give your digital world a pulse. The desktop DEMO shows two fresh sources, 42 ms HTTP latency and no incidents.">
</picture>

<p align="center">
  <a href="https://github.com/bukowski777/OpsGlyph/actions/workflows/server.yml"><img src="https://github.com/bukowski777/OpsGlyph/actions/workflows/server.yml/badge.svg?branch=main" alt="Rust server checks on main"></a>
  <a href="https://github.com/bukowski777/OpsGlyph/actions/workflows/simulator.yml"><img src="https://github.com/bukowski777/OpsGlyph/actions/workflows/simulator.yml/badge.svg?branch=main" alt="Desktop simulator checks on main"></a>
  <a href="https://github.com/bukowski777/OpsGlyph/actions/workflows/firmware.yml"><img src="https://github.com/bukowski777/OpsGlyph/actions/workflows/firmware.yml/badge.svg?branch=main" alt="ESP32 firmware build on main"></a>
</p>

<p align="center">
  <a href="docs/demo.md"><strong>Watch the demo</strong></a> ·
  <a href="#try-the-simulator">Quick start</a> ·
  <a href="#install-on-hardware">Hardware</a>
</p>

**OpsGlyph puts service health on your desk.** A self-hosted Rust service checks HTTP endpoints, tracks host metrics and reads GitHub Actions results. An ESP32 touchscreen shows which project needs attention and why.

<p align="center">
  <a href="https://github.com/bukowski777/OpsGlyph/releases/latest"><img src="docs/brand/download.svg" width="238" height="44" alt="Download the latest OpsGlyph release"></a>
</p>

## Try the simulator

Run the ESP32 interface on your desktop without a board, account or API key.

```sh
git clone https://github.com/bukowski777/OpsGlyph.git
cd OpsGlyph
./scripts/dev simulator
```

You'll need CMake 3.24+, a C/C++17 toolchain and the development files for SDL2 2.0.20+ and libcurl. The first build downloads and verifies LVGL and ArduinoJson.

The **DEMO** runs offline. Watch the API time out at five seconds and recover at ten. Use the pointer or Tab and Enter to explore.

## Follow an incident

In this two-project DEMO, Harbor Web returns HTTP 503 while Sky API stays healthy. Open **Harbor Web → Infra** to see the last successful check, the last 24 attempts and the host's CPU, memory and disk usage.

<p align="center">
  <img src="docs/evidence/projects-home.png" width="390" alt="DEMO Projects screen. Harbor Web has an incident. Sky API is healthy.">
  <img src="docs/evidence/infra-attempts-host.png" width="390" alt="DEMO Infra screen. Harbor Web returned 503. Of the last 24 checks, 12 passed, 9 failed and 3 were unknown. The host is online.">
</p>

<p align="center"><sub>480 × 320 frames from the <a href="docs/demo.md#desktop-replay">desktop simulator</a> · <a href="docs/hardware.md#bench-results">Physical bench results</a></sub></p>

- **A healthy status code can hide an outage.** A [JSON response check](docs/sources.md#check-a-json-field) can require `"ready": true` even when the endpoint returns `200 OK`. Status alone is the default.
- **Two consecutive failures open an incident.** After the first failure, [Fast confirmation](docs/sources.md#fast-confirmation) schedules a retry after five seconds or the usual interval, whichever is shorter. A busy collector can delay the request. Two consecutive successes at the usual interval close the incident.
- **A lost connection is visible.** The terminal keeps the last snapshot, shows its age and marks current health **Unknown**. The [check history](docs/sources.md#recent-http-checks) dims until fresh data arrives.

## Run the service

With rustup and OpenSSL 3 installed, start the local dashboard.

```sh
./scripts/dev dashboard
```

Open [127.0.0.1:8099](http://127.0.0.1:8099) to try the editor with DEMO data. Choose **Layout** to reorder the dashboard blocks and preview the two-column system overview. For your own services, [configure LIVE sources and pair a display](docs/sources.md). Group sources into one to three projects and choose which checks each project requires.

## Install on hardware

The [latest release](https://github.com/bukowski777/OpsGlyph/releases/latest) includes the Linux ARM64 server, the Home Assistant OS ARM64 app package and `SHA256SUMS`. Build the ESP32 firmware from the matching source tag.

**Version shown on the display.** [v0.4.3](https://github.com/bukowski777/OpsGlyph/releases/tag/v0.4.3) shipped the tested RC3 build unchanged. **Device** shows `0.4.3-rc.3` on this version. If you already run RC3, no reflash is needed.

| Goal | Guide |
| --- | --- |
| Run on Home Assistant OS | [Build and install the ARM64 app](docs/home-assistant.md) |
| Run on a Linux ARM64 host | [Install with systemd, back up and restore](docs/native-linux.md) |
| Connect a 3.5-inch Waveshare touchscreen | [Check the panel, wiring and classic ESP32 pinout](docs/hardware.md) |

The bench pairs a Raspberry Pi 3B running Home Assistant OS with a classic ESP32 and a 480 × 320 display. Touch navigation and paired LIVE reception have worked on this setup. **Hardware qualification is still open.** See the [display, power and endurance notes](docs/hardware.md#bench-results) before choosing parts.

## Implementation

The [Rust service](server/src/) records incident transitions in SQLite and serves a bounded [v1 snapshot](contracts/v1/snapshot.schema.json) over HTTPS. Conditional requests save bandwidth. The [C++ model](firmware/src/model/) validates each snapshot before replacing the current one. The ESP32 and [desktop simulator](simulator/) share the [LVGL views](firmware/src/ui/).

Read the [architecture and data flow](docs/architecture.md) or the [security model](SECURITY.md) for pairing, approved destinations and trust boundaries.

## Verification

The [workflows](.github/workflows/) run when their paths change. See [Contributing](.github/CONTRIBUTING.md) to choose the checks for your change.

<details>
<summary>Build commands, tests and local network checks</summary>

```sh
./scripts/check server
./scripts/build simulator
ctest --test-dir .build/simulator --output-on-failure
simulator/tests/network_smoke.sh .build/rust-target/release/opsglyph-server \
  .build/simulator/opsglyph-simulator .build/simulator/http-client-test \
  scripts/demo-tls contracts/v1/fixtures
uv run --with 'jsonschema[format]==4.26.0' python contracts/validate.py
./scripts/build firmware
```

The simulator tests render without a display. The firmware build targets the classic 4 MB ESP32. The network smoke test uses loopback and temporary certificates to check revalidation, rejection of invalid replies and recovery after a disconnect. The combined `./scripts/check` also runs this test.

</details>

## License

OpsGlyph code and documentation use the [Apache License 2.0](LICENSE). Third-party components retain their [licenses and notices](THIRD_PARTY_NOTICES.md). Use of the OpsGlyph name and logo is covered by the [trademark policy](TRADEMARKS.md).
