#!/bin/sh
set -eu

if [ "$#" -ne 3 ]; then
    echo "Usage: $0 VERSION SERVER_BINARY SHA256" >&2
    exit 2
fi

version=$1
binary=$2
expected=$3
stage=${OPSGLYPH_INSTALL_ROOT:-}
machine='183 0'
# Allow the amd64 rehearsal only in a staging directory. System installs stay ARM64.
if [ -n "$stage" ] && [ "$(uname -s -m)" = 'Linux x86_64' ]; then
    machine='62 0'
fi
case "$version" in ''|*[!0-9.]*) exit 2 ;; esac
printf '%s\n' "$version" | awk -F. 'NF == 3 && $1 ~ /^[0-9]+$/ && $2 ~ /^[0-9]+$/ && $3 ~ /^[0-9]+$/ { valid=1 } END { exit !valid }'
verify_binary() {
    actual=$(sha256sum < "$1")
    if [ "${actual%% *}" != "$expected" ]; then
        echo 'Server SHA-256 differs from the release checksum.' >&2
        exit 2
    fi
    header=$(od -An -tu1 -N6 -- "$1" | awk '{$1=$1;print}')
    architecture=$(od -An -tu1 -j18 -N2 -- "$1" | awk '{$1=$1;print}')
    if [ "$header" != '127 69 76 70 2 1' ] || [ "$architecture" != "$machine" ]; then
        echo 'Expected a little-endian 64-bit Linux ELF for the target architecture.' >&2
        exit 2
    fi
}
verify_binary "$binary"

case "$stage" in
    '')
        if [ "$(uname -s -m)" != 'Linux aarch64' ] || [ "$(id -u)" != 0 ]; then
            echo 'Native installation requires Linux aarch64 and root.' >&2
            exit 2
        fi
        getent group opsglyph >/dev/null || groupadd --system opsglyph
        id opsglyph >/dev/null 2>&1 || useradd --system --gid opsglyph --no-create-home --shell /usr/sbin/nologin opsglyph
        [ "$(id -u opsglyph)" -ne 0 ]
        install -d -o root -g opsglyph -m 0750 /etc/opsglyph /etc/opsglyph/tls
        ;;
    /) exit 2 ;;
    /*)
        stage=$(CDPATH='' cd -- "$stage" && pwd -P)
        [ "$stage" != / ]
        ;;
    *) exit 2 ;;
esac

root="$stage/opt/opsglyph"
release="$root/releases/$version"
unit="$stage/etc/systemd/system/opsglyph.service"
source_dir=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
if [ -L "$root" ] || [ -L "$root/releases" ] || [ -L "$release" ]; then
    echo 'Release directories must be real directories.' >&2
    exit 2
fi
install -d -m 0755 "$release" "$(dirname -- "$unit")"
exec 9>>"$root/.install.lock"
flock -x 9
pending=$(mktemp -d "$root/.activate.XXXXXX")
trap 'rm -rf -- "$pending"' EXIT

if [ -e "$release/opsglyph-server" ] || [ -L "$release/opsglyph-server" ]; then
    [ ! -L "$release/opsglyph-server" ]
    verify_binary "$release/opsglyph-server"
else
    install -m 0555 -- "$binary" "$pending/opsglyph-server"
    verify_binary "$pending/opsglyph-server"
    mv -T -- "$pending/opsglyph-server" "$release/opsglyph-server"
fi
if [ ! -e "$unit" ] && [ ! -L "$unit" ]; then
    install -m 0644 -- "$source_dir/opsglyph.service" "$unit"
fi
if [ -e "$root/current" ]; then
    [ -L "$root/current" ]
fi
ln -s -- "releases/$version" "$pending/current"
mv -Tf -- "$pending/current" "$root/current"
if [ -z "$stage" ]; then
    systemctl daemon-reload
fi
printf 'OpsGlyph %s selected at %s\n' "$version" "$root/current"
