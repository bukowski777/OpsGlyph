<div align="center">

<p><img src="server/src/dashboard/logo.png" width="128" height="128" alt="OpsGlyph logo"/></p>

<h1>OpsGlyph</h1>

<p><strong>Give your digital world a pulse.</strong></p>

<p>A local-first desk companion for your digital projects.</p>

<table>
<tr>
<td><img src="docs/evidence/esp32-bench-incident.jpg" width="360" alt="The physical Waveshare display driven by an ESP32 shows the Web API timeout in DEMO mode."/></td>
<td><img src="docs/evidence/pulse-incident.png" width="360" alt="The SDL2 simulator shows the same DEMO timeout and two fresh sources."/></td>
</tr>
<tr><td>ESP32 · Waveshare touch display</td><td>Desktop · SDL2 simulator</td></tr>
</table>

<p><sub>One C++/LVGL view renders the same synthetic incident on both targets. <a href="docs/hardware.md#bench-results">Bench test and measurements</a></sub></p>

</div>

OpsGlyph shows whether a service needs attention on a small desk display. A Rust service collects HTTP checks, host metrics and GitHub Actions results. An ESP32 shows the latest observations, their age and their source. When the connection drops, the last snapshot stays on screen and current health becomes unknown.

## Try the simulator

Use CMake 3.24 or newer, a C/C++17 toolchain and the SDL2 and libcurl development packages. The first build downloads checksummed LVGL and ArduinoJson sources. No hardware or account is required.

```sh
./scripts/dev simulator
```

The **DEMO** replay starts healthy, opens a synthetic incident after five seconds and recovers after ten. Use the pointer or Tab and Enter to explore Pulse, Infra, Delivery and Events. For a live exercise with a local HTTP endpoint, follow the [demo guide](docs/demo.md).

## Run the service

With rustup and OpenSSL 3 installed, start the dashboard and open [the local editor](http://127.0.0.1:8099).

```sh
./scripts/dev dashboard
```

Configure one to three projects, select which sources each project requires and arrange the display blocks. DEMO uses local fixtures. To monitor your own services, configure [LIVE sources and pairing](docs/sources.md).

## Implementation

- **[Rust service](server/src/)** collects observations, records incident transitions in SQLite and serves a bounded [v1 snapshot](contracts/v1/snapshot.schema.json) over HTTPS. Conditional requests save bandwidth.
- **[C++ terminal model](firmware/src/model/)** validates each incoming snapshot before replacing the current one. The [LVGL views](firmware/src/ui/) run on both the physical display and the [desktop simulator](simulator/).
- **[Architecture](docs/architecture.md)** describes the thread boundaries, display memory budget, data freshness and device protocol. The [security model](SECURITY.md) explains how devices pair and which destinations the service can monitor.

## Install on hardware

The bench setup pairs a classic ESP32 and a Waveshare 3.5-inch LCD with a Raspberry Pi 3B running Home Assistant OS. Local replay, touch navigation and paired LIVE reception have been exercised on this combination. See the [wiring, measurements and known limits](docs/hardware.md) before connecting a panel.

Choose the [Home Assistant app](docs/home-assistant.md) or the [native Linux ARM64 service](docs/native-linux.md) for the backend. The native guide includes backup and restore.

## Verification

```sh
./scripts/check server
./scripts/build simulator
ctest --test-dir .build/simulator --output-on-failure
uv run --with 'jsonschema[format]==4.26.0' python contracts/validate.py
./scripts/build firmware
```

The [GitHub workflows](.github/workflows/) run the server, simulator and firmware checks for the paths they cover. The simulator tests the shared model and renders the 480 × 320 views without a display. The firmware build produces a binary for the classic 4 MB ESP32.
