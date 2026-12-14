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
- The [optional JSON check](sources.md#check-a-json-field) runs on the server after a status match. A fresh response can leave health unknown. The manual result, aggregate `targets[].metrics` and project `details.http` can carry a `reason` of `content_mismatch` or `content_unavailable`. The client shows the reason only for current data. Existing v1 clients can ignore that field.
- [Fast confirmation](sources.md#fast-confirmation) reuses the current HTTP worker and failure streak. Only an accepted first failure outside an incident can shorten the next wait. The four collection slots, configured freshness window, provider backoff and manual tests remain independent of this option.
- The device owns presentation and link state. One task owns LVGL. The SDL2 harness uses a bounded network worker to deliver validated snapshots to the shared model and overview.
- The snapshot is a versioned projection. Cap the wire document at 12 KiB, with up to 8 rows, 5 incidents and 24 history points per row. Preserve aggregate counts separately and signal truncation. Publish immutable bytes with a generation-aware ETag. Separate wall-clock source timestamps from monotonic elapsed time.
- LIVE readers reuse the aggregate until the earliest source expiry. The first read after expiry recomputes freshness off the async runtime. A freshness change updates the ETag and preserves the observation sequence and generation time. The project editor reads its source catalogue and project revision under the same database lock as source changes.
- The saved Home layout is an optional ordered list in the device snapshot. Its revision participates in the ETag. A layout-only change preserves the age of the same snapshot generation and sequence on the terminal.
- Home Assistant uses the trusted Supervisor peer and administrator identity for the editor. Its device listener defaults to loopback. An administrator can enable paired HTTPS on a single private IPv4 address in LIVE. The standalone service can enable scoped pairing tokens and bind an explicitly approved private address with an issued server certificate.
- Keep health, freshness, link status and CI execution status independent. The shared Pulse uses per-source health and freshness already present in v1, and matches an incident to its source by v1 target ID. It prefers confirmed incidents and retains the source ID if its name was omitted by projection. The renderer conservatively downgrades a missing or expired snapshot and labels last-known details. A successful response may establish the link without making observations current.
- The browser dashboard identifies DEMO or LIVE after the first valid snapshot. If polling fails, it keeps the last reading and timestamp and marks health and coverage unknown. A matching 304 can restore the link. The dashboard labels expired readings and earlier incident reports and avoids reporting an all-clear from incomplete coverage.
- The default v1 representation serves a single aggregate with first HTTP, host and CI details, bounded incident and source lists, and separate counts. Paired clients can request `X-OpsGlyph-View: projects` on the same route. In LIVE with a project map, the response adds its revision, an observation sequence and up to three project rows. The server groups from the complete source catalogue and keeps the response within 12 KiB. Existing readers receive the same aggregate snapshot bytes and ETag.
- The grouped response can include bounded details for each project. The server selects one HTTP, host and delivery reading and one incident from the full assignment list. Detail freshness, coverage and current incidents expire independently on the project clock. Missing assignments stay explicit. Optional GitHub delivery does not determine service health.
- The optional `details.http.attempts` object belongs to that HTTP source. Its `outcomes` string contains 1–24 scheduled results in chronological order (`S` success, `F` failure, `U` unknown). The server records them before applying incident thresholds, including attempts that leave the last observation unchanged. The terminal adds `age_s` at the project observation to the elapsed project age from `X-OpsGlyph-Project-Age` and its monotonic clock. The offset saturates at one day. Unknown project age stays unknown. The series lives in server memory and never extends observation validity.
- On the terminal, **Projects** orders current incidents first. Selecting a project opens its Overview. Infra shows its assigned HTTP and host checks, Delivery shows its workflow, and Events shows its incident evidence. Switching projects preserves the section. The terminal tracks the project ID across reordered snapshots and returns home if that ID disappears. **System overview** opens the saved aggregate, including shared sources. Snapshots that omit the optional project view open that aggregate directly. A present, empty project view displays **No projects yet**. Cached or expired observations retain their recorded times and lose their current-health status.

## Design choices

HTTP polling keeps the terminal independent of a broker. Clients reuse an ETag only after consuming the decoded snapshot. A 304 must match the requested ETag and preserves the age of the observation. Each project reports how long its health and its required-source coverage remain valid, so the client can expire either while offline.

A full RGB565 framebuffer at 480 × 320 would use 300 KiB. The classic ESP32 uses a single 480 × 20 partial draw buffer (18.75 KiB) and flushes dirty regions over SPI. The HTTPS poller runs outside the LVGL task. It releases the TLS session before decoding the bounded response and passes the poll event by reference to limit worker stack usage. The [bench results](hardware.md#bench-results) record the limits observed under load.
