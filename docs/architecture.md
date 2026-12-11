# Architecture

```mermaid
flowchart LR
    Sources["HTTP · host · GitHub Actions"] --> Server["Rust service"]
    Editor["Local or Home Assistant admin"] --> Server
    Server --> Store[("SQLite")]
    Server --> API["HTTPS snapshot v1"]
    API --> Model["Shared C++ model"]
    Fixtures["DEMO fixtures"] --> Model
    Model --> View["LVGL views"]
    View --> Panel["ESP32 / Waveshare LCD"]
    View --> Desktop["SDL2 simulator"]
```

## Runtime boundaries

- The Rust process owns credentials, configuration, collection, thresholds and incidents. Tokio and Axum serve snapshots, SQLite stores layout, sources, pairing hashes and incident transitions, and Reqwest polls one explicitly approved destination per HTTP source.
- The device owns presentation and link state. One task owns LVGL. The SDL2 harness uses a bounded network worker to deliver validated snapshots to the shared model and overview.
- The snapshot is a versioned projection. Cap the wire document at 12 KiB, with up to 8 rows, 5 incidents and 24 history points per row. Preserve aggregate counts separately and signal truncation. Publish immutable bytes with a generation-aware ETag. Separate wall-clock source timestamps from monotonic elapsed time.
- The saved Home layout is an optional ordered list in the device snapshot. Its revision participates in the ETag. A layout-only change preserves the age of the same snapshot generation and sequence on the terminal.
- Home Assistant uses the trusted Supervisor peer and administrator identity for the editor. Its device listener defaults to loopback. An administrator can enable paired HTTPS on a single private IPv4 address in LIVE. The standalone service can enable scoped pairing tokens and bind an explicitly approved private address with an issued server certificate.
- Keep health, freshness, link status and CI execution status independent. The shared Pulse uses per-source health and freshness already present in v1, and matches an incident to its source by v1 target ID. It prefers confirmed incidents and retains the source ID if its name was omitted by projection. The renderer conservatively downgrades a missing or expired snapshot and labels last-known details. A successful response may establish the link without making observations current.
- The default v1 representation serves a single aggregate with first HTTP, host and CI details, bounded incident and source lists, and separate counts. Paired clients can request `X-OpsGlyph-View: projects` on the same route. In LIVE with a project map, the response adds its revision, an observation sequence and up to three project rows. The server groups from the complete source catalogue and keeps the response within 12 KiB. Existing readers receive the same aggregate snapshot bytes and ETag.
- Pulse opens the project list when available. Focus shows the selected project's required coverage and signal source and time. **System** switches to the saved aggregate Home order. A fresh critical or warning source takes priority independently of required coverage. Healthy requires verified coverage for every required source.

## Design choices

HTTP polling keeps the terminal independent of a broker. ETags let it confirm connectivity without downloading the same body. Receipt of a 304 preserves the age of the observation. Each project reports how long its health and its required-source coverage remain valid, so the client can expire either while offline.

A full RGB565 framebuffer at 480 × 320 would use 300 KiB. The classic ESP32 uses a single 480 × 32 partial draw buffer (30 KiB) and flushes dirty regions over SPI. The HTTPS poller runs outside the LVGL task. This leaves more internal RAM for parsing and TLS. The [bench results](hardware.md#bench-results) record the limits observed under load.
