# Contributing to OpsGlyph

The [desktop simulator](../README.md#try-the-simulator) runs the same views as the ESP32. You can reproduce a display issue, change a fixture or improve the docs without a board or credentials.

## Report a problem

Include the revision, the affected screen or service, the steps to reproduce it and what you expected to see. A DEMO frame is particularly useful for display issues. For a hardware report, include the board and panel revisions and distinguish observations on the panel from simulator output.

Keep tokens, private URLs, real snapshots and device backups out of public issues and pull requests. Report suspected vulnerabilities [privately](../SECURITY.md).

## Check a change

| If you changed | Start with |
| --- | --- |
| Rust service or dashboard | `./scripts/check server` |
| C++ model, LVGL views or simulator | `./scripts/build simulator` then `ctest --test-dir .build/simulator --output-on-failure` |
| Snapshot schema or DEMO fixtures | `uv run --with 'jsonschema[format]==4.26.0' python contracts/validate.py` and the affected producers and consumers |
| ESP32 firmware | `./scripts/build firmware` to compile without flashing |
| Documentation | Check the links, commands and rendered page on a narrow screen |

For protocol changes, see the [loopback test](../README.md#verification) and [snapshot contract](../contracts/v1/snapshot.schema.json). For a display change, [capture the DEMO frames](../docs/demo.md#desktop-replay) before and after. Keep the mode, source and age visible wherever they apply.

## Open a pull request

Explain the user-visible change, how you tested it and what remains unverified. Separate desktop results from measurements on a physical board. Include reproduction steps for fixes and update the relevant guide if setup or behavior changes.
