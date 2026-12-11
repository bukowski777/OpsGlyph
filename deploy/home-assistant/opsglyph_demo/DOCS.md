# OpsGlyph

Start the ARM64 app manually. Use **Open Web UI** as a Home Assistant administrator and select **Configure** to choose and order the dashboard blocks. Saving writes the layout to the app's private SQLite database. Use Supervisor 2026.12.0 or later.

The default DEMO fixture sequence starts healthy, opens an incident after five seconds and recovers after ten seconds. Restart the app to replay it. To collect authorized sources, use the app's **Configuration** tab to select `live`, add the exact IP and port of each approved HTTP destination and restart. In the web UI, **Sources** adds and tests an endpoint. **host_metrics** enables measurements visible to the app container.

The app generates local test certificates at startup and keeps its HTTPS device listener on loopback by default. Home Assistant uses administrator-only Ingress for the web UI. The Supervisor's stopped-app backup includes the SQLite layout, sources, pairing records and persistent device certificate material.

For an authorized terminal on the same private network, select `live`, enable **device_access**, and set **device_address** to the Pi's explicit private IPv4 address. Restart the app, pair the terminal from **Devices**, and provision the displayed device credentials plus the public CA printed as `OPSGLYPH_DEVICE_CA_PEM_BASE64` in the app log. Port 8443 then listens only on that address and requires pairing; disabling **device_access** returns it to loopback. The app atomically selects a complete validated TLS generation under `/data/opsglyph/tls/current`. Never copy `ca.key` or `server.key` from app data.
