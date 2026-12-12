#!/usr/bin/env python3
import argparse
import getpass
import re
import struct
import time
import urllib.parse
import zlib
from dataclasses import dataclass
from pathlib import Path


MAGIC = b"OPSGCFG1"
MAX_BLOB_BYTES = 4_900
MAX_LINE_BYTES = 256
SESSION_EXPIRED_REPLY = b"OPSGlyph PROVISION ERROR 1 timeout"
IDENTITY = re.compile(
    rb"^OPSGlyph PROVISION ID 1 product=OpsGlyph chip=(ESP32[^ ]*) flash=4194304$"
)


class ProtocolError(RuntimeError):
    pass


@dataclass
class Config:
    ssid: str
    wifi_password: str
    endpoint: str
    ca_pem: str
    device_id: str
    device_token: str
    ntp_server: str


def _encoded(value, name, maximum, allow_empty=False, multiline=False):
    allowed = "\r\n" if multiline else ""
    if any((ord(char) < 32 or ord(char) == 127) and char not in allowed for char in value):
        raise ValueError(f"{name} contains invalid control characters")
    encoded = value.encode("utf-8")
    if (not encoded and not allow_empty) or len(encoded) > maximum:
        raise ValueError(f"{name} must contain at most {maximum} UTF-8 bytes")
    return encoded


def _validate_endpoint(endpoint):
    parsed = urllib.parse.urlsplit(endpoint)
    try:
        port = parsed.port
    except ValueError as error:
        raise ValueError("HTTPS endpoint has an invalid port") from error
    if (
        parsed.scheme != "https"
        or not parsed.hostname
        or parsed.username is not None
        or parsed.password is not None
        or parsed.fragment
        or port == 0
    ):
        raise ValueError("endpoint must be an HTTPS URL without credentials or fragment")


def _validate_pem(pem):
    stripped = pem.strip()
    if not (
        stripped.startswith("-----BEGIN CERTIFICATE-----\n")
        and stripped.endswith("\n-----END CERTIFICATE-----")
    ):
        raise ValueError("CA file must contain a PEM certificate")


def encode_config(config):
    _validate_endpoint(config.endpoint)
    _validate_pem(config.ca_pem)
    if any(character.isspace() or character in "/:@" for character in config.ntp_server):
        raise ValueError("NTP server must be a hostname or address")
    fields = [
        _encoded(config.ssid, "SSID", 32),
        _encoded(config.wifi_password, "Wi-Fi password", 64, allow_empty=True),
        _encoded(config.endpoint, "HTTPS endpoint", 256),
        _encoded(config.ca_pem.strip(), "CA PEM", 4_096, multiline=True),
        _encoded(config.device_id, "device ID", 64),
        _encoded(config.device_token, "device token", 256),
        _encoded(config.ntp_server, "NTP server", 64),
    ]
    body = bytearray(MAGIC)
    for field in fields:
        body.extend(struct.pack(">H", len(field)))
        body.extend(field)
    body.extend(struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF))
    if len(body) > MAX_BLOB_BYTES:
        raise ValueError("configuration exceeds the device limit")
    return bytes(body)


def _read_protocol_line(transport, deadline, *, skip_expired_session=False):
    while time.monotonic() < deadline:
        line = transport.readline(MAX_LINE_BYTES + 1)
        if not line:
            continue
        if len(line) > MAX_LINE_BYTES or not line.endswith(b"\n"):
            raise ProtocolError("device returned an oversized or incomplete protocol line")
        line = line.rstrip(b"\r\n")
        if skip_expired_session and line == SESSION_EXPIRED_REPLY:
            continue
        if line.startswith(b"OPSGlyph PROVISION "):
            return line
    raise ProtocolError("device provisioning handshake timed out")


def provision(transport, blob, timeout_s=8.0):
    if not blob or len(blob) > MAX_BLOB_BYTES:
        raise ValueError("configuration blob is outside device limits")
    deadline = time.monotonic() + timeout_s
    identity = None
    while identity is None and time.monotonic() < deadline:
        transport.write(b"OPSGlyph PROVISION HELLO 1\n")
        transport.flush()
        try:
            identity = _read_protocol_line(
                transport, min(deadline, time.monotonic() + 1.0), skip_expired_session=True
            )
        except ProtocolError as error:
            if "timed out" not in str(error):
                raise
    if identity is None:
        raise ProtocolError("device provisioning handshake timed out")
    match = IDENTITY.fullmatch(identity)
    if match is None:
        raise ProtocolError("connected serial device is not the expected OpsGlyph ESP32/4MiB board")
    print(f"Verified OpsGlyph board ({match.group(1).decode('ascii')}, 4 MiB flash).")

    deadline = time.monotonic() + timeout_s
    checksum = zlib.crc32(blob) & 0xFFFFFFFF
    command = f"OPSGlyph PROVISION WRITE 1 {len(blob)} {checksum:08x}\n".encode("ascii")
    transport.write(command)
    transport.flush()
    ready = _read_protocol_line(transport, deadline)
    if ready != f"OPSGlyph PROVISION READY 1 {len(blob)}".encode("ascii"):
        raise ProtocolError("device did not accept the bounded configuration transfer")

    transport.write(blob)
    transport.flush()
    stored = _read_protocol_line(transport, deadline)
    if stored != b"OPSGlyph PROVISION STORED 1 reboot-required":
        raise ProtocolError("device did not atomically store the configuration")
    print("Configuration stored. Close the serial session, then deliberately reboot the device.")


def _prompt_config():
    ca_path = Path(input("CA PEM path: ").strip()).expanduser()
    if not ca_path.is_file():
        raise ValueError("chosen CA PEM path is not a regular file")
    ca_pem = ca_path.read_text(encoding="ascii")
    return Config(
        ssid=input("Wi-Fi SSID: ").strip(),
        wifi_password=getpass.getpass("Wi-Fi password (hidden): "),
        endpoint=input("Device snapshot HTTPS URL: ").strip(),
        ca_pem=ca_pem,
        device_id=input("Device ID: ").strip(),
        device_token=getpass.getpass("Device token (hidden): "),
        ntp_server=input("Trusted NTP server: ").strip(),
    )


def main(argv=None):
    parser = argparse.ArgumentParser(description="Provision an identified OpsGlyph ESP32 over USB")
    parser.add_argument("--port", required=True, help="serial port connected to the ESP32")
    args = parser.parse_args(argv)
    config = _prompt_config()
    blob = encode_config(config)
    confirmation = input(
        f"Opening {args.port} can reset the board. Type PROVISION to open it: "
    )
    if confirmation != "PROVISION":
        raise SystemExit("Provisioning cancelled before opening the serial port.")

    import serial

    with serial.Serial(
        args.port,
        baudrate=115_200,
        timeout=0.25,
        write_timeout=2.0,
        exclusive=True,
    ) as transport:
        provision(transport, blob)


if __name__ == "__main__":
    main()
