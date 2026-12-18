# Security

OpsGlyph is a single-tenant monitor for a trusted host and explicitly configured sources. Treat access to the local administrator, the device flash and the host backups as privileged.

| Boundary | Implemented controls |
|---|---|
| Terminal to server | HTTPS with a trusted CA and hostname verification. Paired mode requires a device ID and token. The server stores token hashes and checks revocation before returning a cached response. |
| Administrator to server | The standalone editor binds to loopback. Home Assistant uses the trusted Supervisor peer and administrator group through Ingress. Mutations check the intent token issued with the page. |
| Server to monitored sources | HTTP collection uses a configured destination and an approved socket with bounded timeouts. Redirects are disabled. Optional JSON checks compare at most 8 KiB in memory. The response body stays out of logs, storage and snapshots. SQLite and the admin API include the configured field and expected value. Keep secrets out of both. The GitHub collector reads its token from a restricted file. |
| Device storage | USB provisioning installs Wi-Fi credentials and trust material. Physical access to unencrypted flash can expose those values. |
| Build and runtime | The project pins dependencies and workflow actions. The Home Assistant application runs its server as an unprivileged user. |

Device HTTPS defaults to loopback. In the Home Assistant LIVE profile, an administrator can enable paired access on one private IPv4 address. The [installation guide](docs/home-assistant.md) covers certificate rotation, access and shutdown. The [source guide](docs/sources.md) covers device revocation.

## Report a vulnerability

[Submit a private security advisory](https://github.com/bukowski777/OpsGlyph/security/advisories/new) on GitHub. Include the affected version, impact and steps to reproduce with redacted diagnostic evidence. Keep credentials, private keys and customer data out of reports. Please avoid public issues or pull requests for security reports.
