from pathlib import Path

Import("env")

project = Path(env.subst("$PROJECT_DIR"))
build = project / env.subst("$BUILD_DIR")
fixtures = project.parent / "contracts" / "v1" / "fixtures"
header = build / "opsglyph_demo_fixtures.hpp"

# Native objcopy embedding gives files outside PROJECT_DIR absolute-path symbols.
# Generate stable names with their exact bytes and no terminator.
lines = ["#pragma once", "", "namespace opsglyph::demo_fixtures {"]
for name in ("healthy", "incident", "recovered"):
    data = (fixtures / f"{name}.json").read_bytes()
    lines.append(f"inline constexpr unsigned char {name}[] = {{")
    for offset in range(0, len(data), 16):
        lines.append("    " + ", ".join(map(str, data[offset:offset + 16])) + ",")
    lines.append("};")
lines += ["} // namespace opsglyph::demo_fixtures", ""]
content = "\n".join(lines).encode("ascii")
if not header.exists() or header.read_bytes() != content:
    build.mkdir(parents=True, exist_ok=True)
    header.write_bytes(content)
env.Append(CPPPATH=[str(build)])
