# Run a demo

## Desktop replay

Start the SDL/LVGL simulator with local fixtures. The system overview starts healthy, reports a synthetic incident after five seconds and recovers after ten. Open the sections with the pointer or keyboard. Restart the simulator to repeat the sequence.

```sh
./scripts/dev simulator
```

The fixture path needs no network and displays “Local replay” and “DEMO”. Run `./scripts/dev simulator --capture .build/demo` to exercise the two-project navigation with pointer and keyboard events and save the 480 × 320 frames. Open `multi-pulse.bmp` for the Projects home and `multi-infra.bmp` for Harbor Web's Infra section.

Compare `infra-attempts.bmp` with `infra-attempts-offline.bmp` to see a first successful check during an incident and the same history after a disconnect. The `infra-attempts-host.bmp` capture shows all 24 checks alongside host metrics.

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
