import contextlib
import io
import unittest

from firmware.tools.provision import Config, ProtocolError, encode_config, provision


VALID_CA = """-----BEGIN CERTIFICATE-----
ZGVtby1jYQ==
-----END CERTIFICATE-----
"""


class MockTransport:
    def __init__(
        self,
        identity="OPSGlyph PROVISION ID 1 product=OpsGlyph chip=ESP32 flash=4194304",
        store=True,
    ):
        self.identity = identity
        self.store = store
        self.responses = []
        self.writes = []

    def write(self, data):
        self.writes.append(data)
        if data == b"OPSGlyph PROVISION HELLO 1\n":
            self.responses.append((self.identity + "\n").encode())
        elif data.startswith(b"OPSGlyph PROVISION WRITE 1 "):
            length = data.split()[4]
            self.responses.append(b"OPSGlyph PROVISION READY 1 " + length + b"\n")
        else:
            self.responses.append(
                b"OPSGlyph PROVISION STORED 1 reboot-required\n"
                if self.store
                else b"OPSGlyph PROVISION ERROR 1 invalid-or-write-failed\n"
            )
        return len(data)

    def flush(self):
        return None

    def readline(self, _size=-1):
        return self.responses.pop(0) if self.responses else b""


def valid_config():
    return Config(
        ssid="Test WiFi",
        wifi_password="secret-wifi",
        endpoint="https://opsglyph.local:8443/api/v1/device/snapshot",
        ca_pem=VALID_CA,
        device_id="terminal-1",
        device_token="secret-device-token",
        ntp_server="time.local",
    )


class ProvisionTests(unittest.TestCase):
    def test_encodes_one_bounded_blob_and_completes_handshake(self):
        blob = encode_config(valid_config())
        self.assertLessEqual(len(blob), 4900)
        self.assertEqual(blob[:8], b"OPSGCFG1")
        transport = MockTransport()
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            provision(transport, blob)
        self.assertEqual(len(transport.writes), 3)
        self.assertEqual(transport.writes[-1], blob)
        self.assertNotIn("secret", output.getvalue())

    def test_waits_for_board_identity_after_previous_session_expires(self):
        blob = encode_config(valid_config())
        transport = MockTransport(
            "OPSGlyph PROVISION ID 1 product=OpsGlyph chip=ESP32-D0WD-V3 flash=4194304"
        )
        transport.responses.append(b"OPSGlyph PROVISION ERROR 1 timeout\r\n")
        with contextlib.redirect_stdout(io.StringIO()):
            provision(transport, blob)
        self.assertEqual(len(transport.writes), 3)
        self.assertEqual(transport.writes[-1], blob)

    def test_rejects_wrong_board_before_sending_blob(self):
        transport = MockTransport(
            "OPSGlyph PROVISION ID 1 product=Other chip=ESP32 flash=4194304"
        )
        transport.responses.append(b"OPSGlyph PROVISION ERROR 1 timeout\r\n")
        with self.assertRaises(ProtocolError):
            provision(transport, encode_config(valid_config()))
        self.assertEqual(transport.writes, [b"OPSGlyph PROVISION HELLO 1\n"])

    def test_rejects_insecure_url_bad_pem_and_oversized_values(self):
        config = valid_config()
        config.endpoint = "http://opsglyph.local/snapshot"
        with self.assertRaises(ValueError):
            encode_config(config)
        config = valid_config()
        config.ca_pem = "not a certificate"
        with self.assertRaises(ValueError):
            encode_config(config)

    def test_requires_atomic_store_acknowledgement(self):
        transport = MockTransport(store=False)
        with contextlib.redirect_stdout(io.StringIO()):
            with self.assertRaises(ProtocolError):
                provision(transport, encode_config(valid_config()))
        config = valid_config()
        config.ssid = "x" * 33
        with self.assertRaises(ValueError):
            encode_config(config)

    def test_rejects_control_bytes_in_text_fields_before_usb_transfer(self):
        for field in ("ssid", "wifi_password", "endpoint", "device_id", "device_token", "ntp_server"):
            for byte in ("\r", "\n", "\x7f"):
                with self.subTest(field=field, byte=repr(byte)):
                    config = valid_config()
                    setattr(config, field, getattr(config, field) + byte)
                    with self.assertRaises(ValueError):
                        encode_config(config)


if __name__ == "__main__":
    unittest.main()
