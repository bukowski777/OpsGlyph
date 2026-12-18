# Home Assistant OS app

Use Supervisor 2026.12.0 or later and a Home Assistant administrator account. The app requires the trusted Supervisor peer and the `system-admin` group forwarded by Ingress. [Supervisor identity headers](https://github.com/home-assistant/supervisor/blob/2026.12.0/supervisor/api/ingress.py#L364-L384)

## Prepare the package

Use Python 3, `shasum`, and a local Docker Engine with Buildx and Linux ARM64 support.

```sh
./scripts/build home-assistant
./scripts/check home-assistant
```

The build produces `.build/home-assistant/opsglyph-demo-arm64.tar.gz` and its `.sha256` checksum. The archive contains the `opsglyph_demo` app directory, a precompiled Linux ARM64 executable and the runtime Dockerfile. The first Supervisor install downloads the Alpine base and system packages. Rust compilation runs on the build host.

## Install or upgrade

1. Verify and extract the package. Run these commands from `.build/home-assistant`.

   ```sh
   shasum -a 256 -c opsglyph-demo-arm64.tar.gz.sha256
   tar -xzf opsglyph-demo-arm64.tar.gz
   ```

2. With authorized access to the existing Home Assistant local apps folder, copy the `opsglyph_demo` directory into `local_apps` via Samba or `/local_apps` through the Terminal & SSH app. [Home Assistant local app guide](https://contributors.home-assistant.io/apps/first-app/)
3. In **Settings → Apps → Install app**, use the menu to check for updates. Find **OpsGlyph** under **Local apps**, install it and start it manually. For an existing installation, retain the previous app directory and a Supervisor app backup before updating the same slug. In DEMO, the log announces `OpsGlyph DEMO listening on https://localhost:8443` inside the container. [App startup settings](https://contributors.home-assistant.io/apps/reference/configuration/#information-and-behavior)
4. Open **Open Web UI**, select **Layout**, choose and order the blocks, then select **Save changes**. Reload the page and restart the app to verify that the saved dashboard returns. The layout lives in `/data/opsglyph/dashboard.sqlite3`.
5. On the Pi 3B, record Home Assistant's RAM and CPU before starting the app and during a representative period with both services active. Watch for Home Assistant restarts or errors. Use the observed headroom to decide whether to enable automatic startup.
6. To end the trial, use **Stop** in the app controls. Make an app backup before using **Uninstall** if you need to preserve the saved layout.

The standard loopback endpoint rotates its private seven-day DEMO certificate when the app starts. The HTTPS health check validates that certificate. Plan a controlled restart before expiry for continuous loopback use. The launcher and health check require a valid runtime mode and address. If startup fails, check the app options and restart through Supervisor. Home Assistant's Ingress mediates access to the web editor and remains restricted to an authenticated `system-admin` forwarded by the trusted Supervisor peer.

Select **Configuration → profile → live**, supply the approved sockets and restart OpsGlyph to add or test the corresponding endpoints from **Sources**. Version 0.4.1 adds optional GitHub Actions collection for Delivery. See [LIVE source configuration](sources.md#home-assistant).

The [0.4.3 app](https://github.com/bukowski777/OpsGlyph/releases/tag/v0.4.3) reports `0.4.3`. Its matching terminal displays `0.4.3-rc.3` in **Device** because the release kept the tested RC3 build unchanged.

The grouped LIVE snapshot carries source details since version 0.4.2. Assign checks and workflows to their projects in the dashboard. Choose a row in **Projects** to open its Overview. Infra, Delivery and Events keep the selected project. Use the project name to switch projects, **&lt; Projects** to return home, or **System overview** on the home screen for the saved aggregate.

## Authorize one LAN terminal

The listener is not exposed by default. On an authorized private network, set `profile: live`, `device_access: true`, and `device_address` to the Pi's exact RFC 1918 IPv4 address, then restart the app. The process binds port 8443 only to that address; it does not publish a wildcard port. Pair one terminal in **Devices** and provision its ID/token together with the public CA emitted once per start in the bounded `OPSGLYPH_DEVICE_CA_PEM_BASE64=...` log line. The validated TLS generation is selected through the atomic `/data/opsglyph/tls/current` pointer; private keys remain mode `0600`, generation directories are mode `0700`, and the selected generation survives app recreation and backup.

Changing `device_address` issues a new SAN-IP server certificate under the persistent app CA. A wrong address, an untrusted CA, an anonymous request or invalid pairing credentials must fail. Disable `device_access` and restart to close LAN port 8443. Keep the Pi on its normal power supply. The ESP32 supplies its own Wi-Fi connection.

Wait for the ESP32's `COMMANDS` line after its RGB startup before running USB provisioning. After the device confirms the configuration and reboots, `NETWORK state=updated` confirms that it received a snapshot over authenticated HTTPS. A subsequent `NETWORK state=not-modified` confirms a successful conditional poll.
