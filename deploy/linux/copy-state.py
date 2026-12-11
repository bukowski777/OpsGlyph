#!/usr/bin/env python3
"""Copy an OpsGlyph SQLite database to a new file without overwriting data."""

import argparse
from contextlib import closing
import os
from pathlib import Path
import sqlite3
import tempfile


def copy_state(source: Path, destination: Path) -> None:
    if not source.is_file():
        raise ValueError("The source database does not exist.")
    with tempfile.NamedTemporaryFile(dir=destination.parent, prefix=".opsglyph-copy-", delete=False) as staging:
        temporary = Path(staging.name)
    try:
        with (
            closing(sqlite3.connect(source.resolve().as_uri() + "?mode=ro", uri=True, timeout=2)) as original,
            closing(sqlite3.connect(temporary)) as replica,
        ):
            original.backup(replica)
            if replica.execute("PRAGMA integrity_check").fetchall() != [("ok",)]:
                raise ValueError("The destination copy failed SQLite integrity verification.")
        os.link(temporary, destination)
    finally:
        temporary.unlink()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("new_database", type=Path)
    arguments = parser.parse_args()
    copy_state(arguments.source, arguments.new_database)
    print("SQLite copy created and verified.")
