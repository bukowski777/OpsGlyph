# Releasing OpsGlyph

OpsGlyph releases describe a tested source revision and exact artifacts. A green
build on another revision is not release evidence.

## Version and qualification

Keep the Rust package version, Home Assistant app version, container label, tag,
and release title aligned. Use SemVer tags with a `v` prefix. Set
`terminal_version` in [`overview.hpp`](firmware/src/ui/overview.hpp) to the
exact build version before building both terminal targets. When promoting a
candidate unchanged, keep its terminal label and document it in the release
notes and installation guide. Changing the label requires a new build and
qualification.

1. Publish each `v0.4.3-rc.N` as a prerelease after backup, deployment, flash, and the
   initial authenticated smoke checks succeed on the named bench combination.
2. Keep the candidate revision and artifacts unchanged during the 24-hour run.
   Record 20 bounded reconnects, health, memory, and recovery evidence outside
   the public release assets.
3. If every gate passes, tag the same revision as `v0.4.3` and publish a stable
   release. If a fix changes source or artifacts, publish a new release candidate.

## Required assets

- Home Assistant ARM64 app archive.
- Linux ARM64 server executable.
- License and third-party notice bundle generated for that executable and app.
- One `SHA256SUMS` manifest using release-asset basenames for every uploaded
  runtime, notice, inventory, SBOM, and provenance file.
- Firmware source is always available from the release tag. Attach an ESP32
  binary only with its SHA-256, flash layout and offsets, exact board scope, and
  a verified LGPL relink bundle for the same bytes.

GitHub automatically provides source archives for the release tag. Do not attach
backups, private configuration, credentials, device identifiers, user logs, real
hardware photographs, or files copied from an installed system.

Generate the target-specific Rust notices from the same locked revision used to
build the executable:

```sh
scripts/generate-rust-notices \
  --target aarch64-unknown-linux-musl \
  --output .build/release-0.4.3/licenses/rust-aarch64-musl
```

The output directory must not already exist. For a repeat generation, choose a
new versioned output path and compare it with the prior evidence; the command
never deletes or overwrites an existing directory. It also fails if a
third-party package in the resolved target graph has no
declared license or no packaged license text. Record an Alpine package database
or SBOM from the final Home Assistant image separately; the Cargo inventory does
not cover operating-system packages.

Alongside the Cargo notices, copy the standard-library copyright document from
the pinned Rust builder. Check the version inside the target's self-contained
`libc.a` and include the matching musl notice, LLVM libunwind license, and
applicable GCC runtime terms. Record the builder identity and target archive
hashes with these materials.

## Release notes

State the supported hardware and operating mode, measured gates, remaining open
gates, upgrade steps, rollback steps, and artifact hashes. Identify synthetic
fixtures and simulator captures as DEMO. Do not describe a release candidate as
stable or claim hardware support from desktop simulation alone.

Before making a repository public, remove private media from every published
Git ref and review existing Actions logs. Keep private vulnerability reporting,
secret scanning, push protection and Dependabot security alerts and updates
enabled. Protect `main` with the GitHub Actions checks `Verify Rust server`,
`Verify desktop simulator` and `Build ESP32 firmware`.
