#!/usr/bin/env python3
"""Black-box HTTPS smoke test for the OpsGlyph DEMO server."""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import http.client
import json
import math
import os
from pathlib import Path
import re
import selectors
import signal
import ssl
import subprocess
import sys
import tempfile
import time
from typing import Any


LISTENING = re.compile(
    r"OpsGlyph DEMO listening on https://localhost:(?P<port>[1-9][0-9]{0,4})"
)
SNAPSHOT = "/api/v1/device/snapshot"
REQUEST_TIMEOUT_SECONDS = 3.0
STARTUP_TIMEOUT_SECONDS = 10.0
SHUTDOWN_TIMEOUT_SECONDS = 7.0
P95_BUDGET_SECONDS = 0.100


class SmokeFailure(AssertionError):
    """A user-facing black-box assertion failure."""


def require(condition: bool, message: str) -> None:
    if not condition:
        raise SmokeFailure(message)


def parse_arguments() -> Path:
    parser = argparse.ArgumentParser(
        description="Exercise an OpsGlyph server binary over loopback HTTPS."
    )
    parser.add_argument("binary", type=Path, help="absolute path to opsglyph-server")
    arguments = parser.parse_args()
    binary = arguments.binary
    if not binary.is_absolute():
        parser.error("binary must be an absolute path")
    if not binary.is_file():
        parser.error(f"binary does not exist: {binary}")
    if not os.access(binary, os.X_OK):
        parser.error(f"binary is not executable: {binary}")
    return binary


def run_tls_helper(directory: Path) -> tuple[Path, Path, Path]:
    repository = Path(__file__).resolve().parents[2]
    helper = repository / "scripts" / "demo-tls"
    require(helper.is_file(), f"TLS helper is missing: {helper}")
    require(os.access(helper, os.X_OK), f"TLS helper is not executable: {helper}")
    completed = subprocess.run(
        [str(helper), str(directory)],
        check=False,
        capture_output=True,
        text=True,
        timeout=15,
    )
    require(
        completed.returncode == 0,
        "demo-tls failed:\n" + completed.stdout + completed.stderr,
    )
    ca = directory / "ca.pem"
    certificate = directory / "server.pem"
    key = directory / "server.key"
    for generated in (ca, certificate, key):
        require(generated.is_file(), f"demo-tls did not create {generated.name}")
    return ca, certificate, key


def assert_wildcard_bind_is_rejected(binary: Path, directory: Path) -> None:
    missing_certificate = directory / "must-not-be-read.pem"
    missing_key = directory / "must-not-be-read.key"
    completed = subprocess.run(
        [
            str(binary),
            "0.0.0.0:0",
            str(missing_certificate),
            str(missing_key),
        ],
        check=False,
        capture_output=True,
        text=True,
        timeout=5,
    )
    output = completed.stdout + completed.stderr
    require(completed.returncode != 0, "wildcard bind was unexpectedly accepted")
    require(
        "DEMO listener must use 127.0.0.1" in output,
        "wildcard bind did not fail with the explicit loopback-only refusal:\n" + output,
    )
    require(
        "No such file" not in output and "not found" not in output.lower(),
        "TLS files were consulted before the wildcard bind was refused:\n" + output,
    )
    print("PASS wildcard bind refused before TLS loading")


def start_server(binary: Path, certificate: Path, key: Path) -> subprocess.Popen[str]:
    return subprocess.Popen(
        [str(binary), "127.0.0.1:0", str(certificate), str(key)],
        stdin=subprocess.DEVNULL,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        bufsize=1,
    )


def wait_for_listening(process: subprocess.Popen[str]) -> int:
    require(process.stdout is not None, "server output pipe is unavailable")
    selector = selectors.DefaultSelector()
    selector.register(process.stdout, selectors.EVENT_READ)
    deadline = time.monotonic() + STARTUP_TIMEOUT_SECONDS
    output: list[str] = []
    try:
        while time.monotonic() < deadline:
            if process.poll() is not None:
                output.extend(process.stdout.readlines())
                raise SmokeFailure(
                    f"server exited with {process.returncode} before listening:\n"
                    + "".join(output)
                )
            events = selector.select(max(0.0, deadline - time.monotonic()))
            if not events:
                continue
            line = process.stdout.readline()
            if not line:
                continue
            output.append(line)
            match = LISTENING.fullmatch(line.rstrip("\n"))
            if match is not None:
                port = int(match.group("port"))
                require(port <= 65535, f"server announced an invalid port: {port}")
                return port
    finally:
        selector.close()
    raise SmokeFailure(
        f"server did not print the exact listening line within "
        f"{STARTUP_TIMEOUT_SECONDS:.0f}s:\n" + "".join(output)
    )


def trusted_context(ca: Path) -> ssl.SSLContext:
    context = ssl.create_default_context(cafile=str(ca))
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    return context


def connection(host: str, port: int, context: ssl.SSLContext) -> http.client.HTTPSConnection:
    return http.client.HTTPSConnection(
        host,
        port,
        context=context,
        timeout=REQUEST_TIMEOUT_SECONDS,
    )


def request(
    client: http.client.HTTPSConnection,
    path: str,
    headers: dict[str, str] | None = None,
) -> tuple[int, dict[str, str], bytes]:
    client.request("GET", path, headers=headers or {})
    response = client.getresponse()
    body = response.read()
    return response.status, {key.lower(): value for key, value in response.getheaders()}, body


def decode_json(body: bytes, label: str) -> dict[str, Any]:
    try:
        document = json.loads(body)
    except (UnicodeDecodeError, json.JSONDecodeError) as error:
        raise SmokeFailure(f"{label} returned invalid JSON: {error}") from error
    require(isinstance(document, dict), f"{label} JSON is not an object")
    return document


def assert_health_and_readiness(port: int, context: ssl.SSLContext) -> None:
    client = connection("localhost", port, context)
    try:
        for path, expected in (("/healthz", "ok"), ("/readyz", "ready")):
            status, headers, body = request(client, path)
            require(status == 200, f"{path} returned HTTP {status}")
            require(
                headers.get("content-type", "").startswith("application/json"),
                f"{path} did not return JSON",
            )
            document = decode_json(body, path)
            require(document.get("status") == expected, f"{path} returned {document!r}")
    finally:
        client.close()
    print("PASS health and readiness over loopback TLS")


def assert_snapshot_cache(port: int, context: ssl.SSLContext) -> None:
    client = connection("localhost", port, context)
    try:
        status, headers, body = request(client, SNAPSHOT)
        require(status == 200, f"initial snapshot returned HTTP {status}")
        etag = headers.get("etag")
        require(etag is not None, "initial snapshot omitted ETag")
        require(
            headers.get("cache-control") == "private, no-cache",
            "initial snapshot has an unexpected Cache-Control header",
        )
        document = decode_json(body, "initial snapshot")
        require(document.get("mode") == "demo", "snapshot is not visibly DEMO data")
        targets = document.get("targets")
        require(isinstance(targets, list) and len(targets) == 2, "fixture must contain 2 targets")

        validator = f'"unrelated", W/{etag}'
        cached_status, cached_headers, cached_body = request(
            client, SNAPSHOT, {"If-None-Match": validator}
        )
        require(cached_status == 304, f"matching If-None-Match returned HTTP {cached_status}")
        require(cached_headers.get("etag") == etag, "304 response changed or omitted ETag")
        require(
            cached_headers.get("cache-control") == "private, no-cache",
            "304 response omitted Cache-Control",
        )
        require(cached_body == b"", "304 response unexpectedly included a body")
    finally:
        client.close()
    print("PASS snapshot 200 and weak-list cache revalidation 304")


def expect_certificate_failure(
    host: str,
    port: int,
    context: ssl.SSLContext,
    label: str,
    expected_message: str | None = None,
) -> None:
    client = connection(host, port, context)
    try:
        try:
            request(client, "/healthz")
        except ssl.SSLCertVerificationError as error:
            if expected_message is not None:
                verification = getattr(error, "verify_message", str(error)).lower()
                require(
                    expected_message.lower() in verification,
                    f"{label} failed for an unexpected certificate reason: {verification}",
                )
        else:
            raise SmokeFailure(f"{label} unexpectedly completed a trusted TLS handshake")
    finally:
        client.close()


def assert_tls_identity_failures(port: int, ca: Path) -> None:
    expect_certificate_failure(
        "localhost",
        port,
        ssl.create_default_context(),
        "unknown CA",
    )
    expect_certificate_failure(
        "127.0.0.1",
        port,
        trusted_context(ca),
        "IP SAN mismatch",
        "mismatch",
    )
    print("PASS unknown CA and incorrect IP SAN rejected")


def percentile_95(samples: list[float]) -> float:
    require(len(samples) >= 60, "p95 requires at least 60 samples")
    ordered = sorted(samples)
    return ordered[math.ceil(0.95 * len(ordered)) - 1]


def benchmark_warm_snapshots(port: int, context: ssl.SSLContext) -> None:
    def measure(index: int) -> list[float]:
        client = connection("localhost", port, context)
        samples: list[float] = []
        try:
            status, _, _ = request(client, "/healthz")
            require(status == 200, f"benchmark client {index} warm-up returned HTTP {status}")
            warmed = client.sock
            require(warmed is not None, f"benchmark client {index} did not keep its socket")
            for _ in range(20):
                started = time.perf_counter()
                status, _, body = request(client, SNAPSHOT)
                samples.append(time.perf_counter() - started)
                require(status == 200, f"benchmark snapshot returned HTTP {status}")
                document = decode_json(body, "benchmark snapshot")
                require(
                    isinstance(document.get("targets"), list)
                    and len(document["targets"]) == 2,
                    "benchmark snapshot did not contain the 2-target fixture",
                )
                require(
                    client.sock is warmed,
                    f"benchmark client {index} did not reuse its warmed connection",
                )
        finally:
            client.close()
        return samples

    with ThreadPoolExecutor(max_workers=3) as pool:
        samples = [elapsed for samples in pool.map(measure, range(1, 4)) for elapsed in samples]
    p95 = percentile_95(samples)
    require(
        p95 <= P95_BUDGET_SECONDS,
        f"warmed snapshot p95 {p95 * 1000:.2f}ms exceeds the 100ms smoke budget",
    )
    print(
        f"PASS warmed loopback snapshot p95={p95 * 1000:.2f}ms "
        f"n={len(samples)} clients=3 (local smoke, not a hardware benchmark)"
    )


def assert_graceful_sigterm(process: subprocess.Popen[str]) -> None:
    process.send_signal(signal.SIGTERM)
    try:
        return_code = process.wait(timeout=SHUTDOWN_TIMEOUT_SECONDS)
    except subprocess.TimeoutExpired as error:
        raise SmokeFailure(
            f"server did not stop within {SHUTDOWN_TIMEOUT_SECONDS:.0f}s after SIGTERM"
        ) from error
    require(return_code == 0, f"server exited with {return_code} after SIGTERM")
    print("PASS clean SIGTERM shutdown")


def stop_process(process: subprocess.Popen[str] | None) -> None:
    if process is None:
        return
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=SHUTDOWN_TIMEOUT_SECONDS)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=2)
    if process.stdout is not None:
        process.stdout.close()


def main() -> int:
    binary = parse_arguments()
    process: subprocess.Popen[str] | None = None
    try:
        with tempfile.TemporaryDirectory(prefix="opsglyph-https-smoke-") as temporary:
            directory = Path(temporary)
            assert_wildcard_bind_is_rejected(binary, directory)
            ca, certificate, key = run_tls_helper(directory)
            process = start_server(binary, certificate, key)
            port = wait_for_listening(process)
            context = trusted_context(ca)
            assert_health_and_readiness(port, context)
            assert_snapshot_cache(port, context)
            assert_tls_identity_failures(port, ca)
            benchmark_warm_snapshots(port, context)
            assert_graceful_sigterm(process)
        return 0
    except (SmokeFailure, OSError, subprocess.SubprocessError) as error:
        print(f"FAIL {error}", file=sys.stderr)
        return 1
    finally:
        stop_process(process)


if __name__ == "__main__":
    raise SystemExit(main())
