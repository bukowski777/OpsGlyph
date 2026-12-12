#!/bin/sh
# Run as an unprivileged user on Linux with a matching ARM64 or amd64 ELF fixture.
set -eu
[ "$#" -eq 1 ] && [ -f "$1" ] || exit 2
[ "$(id -u)" != 0 ] || { echo 'Run the installer tests without root.' >&2; exit 2; }
installer=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)/install.sh
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
mkdir "$work/stage" "$work/bin"
cp -- "$1" "$work/first"
cp -- "$1" "$work/second"
printf 'staged test revision' >> "$work/second"
first=$(sha256sum < "$work/first" | cut -d' ' -f1)
second=$(sha256sum < "$work/second" | cut -d' ' -f1)

# An unsupported host must stop before even looking up the service account.
printf '#!/bin/sh\necho Unsupported\n' > "$work/bin/uname"
cat > "$work/bin/getent" <<'STUB'
#!/bin/sh
touch "$MARKER"
exit 1
STUB
printf '#!/bin/sh\nexit 1\n' > "$work/bin/groupadd"
chmod 0755 "$work/bin/"*
[ "$(PATH="$work/bin:$PATH" uname -s -m)" = Unsupported ]
if MARKER="$work/account-lookup" PATH="$work/bin:$PATH" OPSGLYPH_INSTALL_ROOT='' \
    sh "$installer" 0.1.0 "$work/first" "$first"; then exit 1; fi
[ ! -e "$work/account-lookup" ]

export OPSGLYPH_INSTALL_ROOT="$work/stage"
current="$work/stage/opt/opsglyph/current"
if sh "$installer" 0.1.0 "$work/first" "$second"; then exit 1; fi
printf 'This fixture is not an ELF executable.' > "$work/text"
text_hash=$(sha256sum < "$work/text" | cut -d' ' -f1)
if sh "$installer" 0.1.0 "$work/text" "$text_hash"; then exit 1; fi
# A valid digest must not let a different ELF machine pass the staging gate.
cp -- "$work/first" "$work/foreign"
case "$(uname -s -m)" in
    'Linux aarch64') foreign_machine='\076\000' ;;
    'Linux x86_64') foreign_machine='\267\000' ;;
    *) exit 2 ;;
esac
printf '%b' "$foreign_machine" | dd of="$work/foreign" bs=1 seek=18 conv=notrunc 2>/dev/null
foreign_hash=$(sha256sum < "$work/foreign" | cut -d' ' -f1)
if sh "$installer" 0.1.0 "$work/foreign" "$foreign_hash"; then exit 1; fi
[ ! -e "$current" ]
sh "$installer" 0.1.0 "$work/first" "$first"
sh "$installer" 0.1.0 "$work/first" "$first"
sh "$installer" 0.2.0 "$work/second" "$second"
cmp "$current/opsglyph-server" "$work/second"
if sh "$installer" 0.1.0 "$work/second" "$second"; then exit 1; fi
[ "$(readlink "$current")" = releases/0.2.0 ]
sh "$installer" 0.1.0 "$work/first" "$first"
cmp "$current/opsglyph-server" "$work/first"
echo 'Passed host, checksum and ELF guards, repeat install, immutable upgrade and rollback.'
