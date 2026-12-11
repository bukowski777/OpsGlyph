"""Check the v1 JSON Schema and the committed DEMO fixtures."""

import json
from pathlib import Path

from jsonschema import Draft202012Validator


def main() -> None:
    directory = Path(__file__).resolve().parent / "v1"
    schema = json.loads((directory / "snapshot.schema.json").read_bytes())
    Draft202012Validator.check_schema(schema)
    formats = Draft202012Validator.FORMAT_CHECKER
    if formats.conforms("invalid", "date-time"):
        raise RuntimeError("Install jsonschema with the format extra")
    validator = Draft202012Validator(schema, format_checker=formats)
    for path in sorted((directory / "fixtures").glob("*.json")):
        body = path.read_bytes()
        if len(body) > 12 * 1024:
            raise ValueError(f"{path.name} exceeds 12 KiB")
        snapshot = json.loads(body)
        validator.validate(snapshot)
        if snapshot["mode"] != "demo":
            raise ValueError(f"{path.name} must be a DEMO snapshot")
        for incident in snapshot["incidents"]:
            if len(incident["title"].encode("utf-8")) > 80:
                raise ValueError(f"{path.name} has an incident title longer than 80 bytes")
        print(f"{path.name}: schema valid ({len(body)} bytes)")


if __name__ == "__main__":
    main()
