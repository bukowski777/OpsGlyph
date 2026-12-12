# Run a demo

<p align="center">
  <img src="evidence/replay.webp" width="480" alt="Desktop DEMO replay. Both sources start healthy. The Web API times out at five seconds and recovers at ten seconds.">
</p>

<p align="center"><sub>Three frames from the desktop simulator. The replay runs once.</sub></p>

## Desktop replay

Start from the [simulator prerequisites](../README.md#try-the-simulator). On Ubuntu 24.04, the simulator uses `build-essential`, `cmake`, `libsdl2-dev` and `libcurl4-openssl-dev`. From the repository root, run the local fixtures.

```sh
./scripts/dev simulator
```

The system overview starts healthy, reports a synthetic incident after five seconds and recovers after ten. Open the sections with the pointer or Tab and Enter. Restart the simulator to repeat the sequence. Once built, the replay needs no network and displays **Local replay** and **DEMO**.

For the two-project example in the README, run the headless capture. It exercises pointer and keyboard navigation and writes 480 × 320 frames to `.build/demo`.

```sh
./scripts/dev simulator --capture .build/demo
```

| What to inspect | Frame |
| --- | --- |
| Healthy, incident and recovery in the replay above | `healthy.bmp`, `incident.bmp`, `recovered.bmp` |
| Harbor Web above Sky API in Projects | `multi-pulse.bmp` |
| HTTP 503 with 24 checks and host metrics | `infra-attempts-host.bmp` |
| First successful response while the incident remains open | `infra-attempts.bmp` |
| Same history dimmed after a disconnect | `infra-attempts-offline.bmp` |

## Navigate a project

On a terminal receiving project data, tap a row in **Projects** to enter **Overview**. **Infra**, **Delivery** and **Events** stay on that project. Tap the project name to switch projects in the same section, or **&lt; Projects** to return home. **System overview** opens the saved aggregate layout.

The gear opens **Device** even when the server is unreachable. Check link status, snapshot age when available, terminal version, uptime and free memory. **Quiet** halves the selected backlight level while keeping alerts visible. **Back** returns to the same view. The simulator previews the settings and reports free LVGL memory. See [device controls](hardware.md#device-controls) for the ESP32.

## Replay on the ESP32 bench

After completing the wiring and flash checks in the [hardware bring-up guide](hardware.md#ordered-checks), open the 115200 baud serial monitor on the unprovisioned board. Send `d` for healthy, `d` for incident, `d` for recovery, and `d` again to loop. The firmware embeds the same three v1 fixtures as the simulator and shows “Local replay” and “DEMO”. Each step waits for the next command, so you can inspect all four tabs by touch. Send `l` to return to the normal snapshot view or `m` to record memory and refresh metrics. The next `d` starts healthy. This replay runs offline and requires no configuration. An active network poller refuses it.

## Show a controlled HTTP incident

Use an isolated local endpoint for the LIVE segment. Create the response file and start the endpoint in a terminal:

```sh
mkdir -p .build/showcase
printf 'ready\n' > .build/showcase/health.txt
python3 -m http.server 8080 --bind 127.0.0.1 --directory .build/showcase
```

Save the bootstrap as `.build/showcase/sources.json`:

```json
{
  "approved_http_addresses": ["127.0.0.1:8080"],
  "host": {"id": "local-host", "name": "Demo machine", "mount": "/"}
}
```

Start `./scripts/dev live .build/showcase/sources.json 8099`. Open the dashboard and use **Sources** to add `http://127.0.0.1:8080/health.txt` at approved address `127.0.0.1:8080`, expected status 200 and a three-second interval for this exercise. Use **Test** to show the measured request and **Configure** to arrange Home. The [source guide](sources.md) describes the same flow.

Point `./scripts/dev simulator --endpoint HTTPS_SNAPSHOT_URL --ca CA_FILE` at the loopback device URL and CA printed by the server.

Rename the response file to make the check fail. After two failed checks, inspect the open incident and its source.

```sh
mv .build/showcase/health.txt .build/showcase/health.paused
```

Restore the file. Two successful checks close the incident and the history retains its recovery time.

```sh
mv .build/showcase/health.paused .build/showcase/health.txt
```
