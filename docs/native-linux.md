# Native Linux ARM64 service

This target uses Raspberry Pi OS Lite 64-bit and systemd. The Home Assistant OS appliance uses the separate [Home Assistant app](home-assistant.md).

## Stage and start a release

Use the Linux AArch64 server executable and its recorded SHA-256. For a native build on an ARM64 Pi, start from the intended stable release and use the pinned Rust toolchain. The installer accepts a numeric `MAJOR.MINOR.PATCH` and reserves that version for one binary. Release candidates can share the same package version as the eventual stable release.

```sh
./scripts/build server
binary=.build/rust-target/release/opsglyph-server
version=$(awk -F '"' '/^version = "/ {print $2; exit}' server/Cargo.toml)
sha=$(sha256sum "$binary" | awk '{print $1}')
sudo sh deploy/linux/install.sh "$version" "$binary" "$sha"
```

For a distributed binary, use the SHA-256 supplied with the release. Native installation requires root on Linux AArch64. The installer verifies the hash and ELF architecture of the input and of the file selected for activation, including when reusing an existing release. A mismatch leaves the previous selection in place. The installer creates the dedicated account, selects the release under `/opt/opsglyph/current`, preserves an existing unit and keeps application data under `/var/lib/opsglyph`.

Install the certificate and matching private key at `/etc/opsglyph/tls/server.pem` and `/etc/opsglyph/tls/server.key`. Give the `opsglyph` account read access and restrict access to the private key. Use a localhost SAN for the default loopback listener. Pass an issued certificate with the matching SAN for an approved device address. Put optional `OPSGLYPH_LIVE_CONFIG` and `OPSGLYPH_DEVICE_AUTH` settings in `/etc/opsglyph/opsglyph.env`.

```sh
sudo systemctl start opsglyph
systemctl is-active opsglyph
curl --cacert /path/to/issuing-ca.pem https://localhost:8443/readyz
```

The dashboard opens at `http://127.0.0.1:8099` on the host. The service runs as `opsglyph` and keeps its writable directory separate from its executable and configuration. [Systemd execution settings](https://www.freedesktop.org/software/systemd/man/latest/systemd.exec.html)

## Rehearse installation without root

On a native Linux x86-64 or AArch64 test host with GNU coreutils and `flock`, run the following as an unprivileged user in a clean checkout. Use a disposable build of the matching architecture. The installer test uses a temporary staging root, checks the ELF machine and digest, rejects an incompatible binary and exercises repeat installation, upgrade and rollback. The smoke test uses a temporary certificate and loopback HTTPS.

```sh
./scripts/build server
binary="$PWD/.build/rust-target/release/opsglyph-server"
sh deploy/linux/tests/install.sh "$binary"
python3 server/tests/https_smoke.py "$binary"
```

On Linux x86-64, a staging root selects the amd64 machine check. System installation still requires an ARM64 host. A staged rehearsal does not exercise systemd or establish host support.

## Back up and restore settings

Use Python's SQLite backup API while reads and writes continue. The destination must be a new file in an approved backup location.

```sh
sudo -u opsglyph python3 deploy/linux/copy-state.py \
  /var/lib/opsglyph/state.sqlite3 /var/lib/opsglyph/state-backup.sqlite3
sudo -u opsglyph python3 deploy/linux/copy-state.py \
  /var/lib/opsglyph/state-backup.sqlite3 /var/lib/opsglyph/state-restored.sqlite3
```

Set `OPSGLYPH_DATABASE=/var/lib/opsglyph/state-restored.sqlite3` in the environment file and restart the service when restoring the application. Keep the prior database for rollback. To select a previous executable, run the installer with that release and its SHA-256, then restart. Keep bootstrap configuration and secret files in their own protected backups.
