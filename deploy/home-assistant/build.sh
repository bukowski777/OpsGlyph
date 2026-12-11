#!/bin/sh
set -eu

if [ "$#" -gt 1 ] || { [ "$#" -eq 1 ] && [ "$1" != --check ]; }; then
    echo "Usage: $0 [--check]" >&2
    exit 2
fi

root=$(CDPATH='' cd -- "$(dirname -- "$0")/../.." && pwd)
templates="$root/deploy/home-assistant"
output="$root/.build/home-assistant"
context=$(docker context show)
endpoint=$(docker context inspect "$context" --format '{{.Endpoints.docker.Host}}')
case "$endpoint" in
    unix://*) ;;
    *)
        echo "Use a local Docker context for the OpsGlyph Home Assistant build." >&2
        exit 2
        ;;
esac

docker_local() {
    docker --context "$context" "$@"
}

mkdir -p "$output"
stage=$(mktemp -d "$output/package.XXXXXX")
cleanup() {
    if [ -s "$stage/container" ]; then
        docker_local rm --force "$(cat "$stage/container")" >/dev/null 2>&1 || true
    fi
    for path in "$stage"/network* "$stage"/volume*; do
        [ -s "$path" ] || continue
        resource=$(basename "$path" | sed 's/[0-9].*$//')
        docker_local "$resource" rm "$(cat "$path")" >/dev/null 2>&1 || true
    done
    rm -rf -- "$stage"
}
trap cleanup EXIT

source_dir="$stage/source"
app="$stage/opsglyph_demo"
mkdir -p "$source_dir/server" "$source_dir/contracts/v1" "$app"
cp "$root/Cargo.toml" "$root/Cargo.lock" "$source_dir/"
cp "$root/server/Cargo.toml" "$source_dir/server/"
cp -R "$root/server/src" "$source_dir/server/"
cp -R "$root/contracts/v1/fixtures" "$source_dir/contracts/v1/"

docker_local buildx build --builder "$context" --platform linux/arm64 \
    --file "$templates/Dockerfile.build" --output "type=local,dest=$app" "$source_dir"

if ! file -b "$app/opsglyph-server" | grep -Eq '^ELF 64-bit .*([Aa][Rr][Mm] aarch64|[Aa]arch64)'; then
    echo "The package requires an ELF arm64 server." >&2
    exit 1
fi

for item in config.yaml Dockerfile run.sh DOCS.md; do
    cp "$templates/opsglyph_demo/$item" "$app/"
done
cp "$root/scripts/demo-tls" "$app/demo-tls"
cp "$templates/opsglyph_demo/device-tls" "$templates/opsglyph_demo/opsglyph-health" "$app/"

if [ "${1:-}" = --check ]; then
    "$templates/check.sh" "$context" "$stage" "$app"
fi

archive=opsglyph-demo-arm64.tar.gz
python3 - "$app" "$stage/$archive" <<'PY'
import gzip
from pathlib import Path
import sys
import tarfile


def portable(member: tarfile.TarInfo) -> tarfile.TarInfo:
    member.uid = member.gid = member.mtime = 0
    member.uname = member.gname = ""
    return member


app, archive = map(Path, sys.argv[1:])
with archive.open("wb") as output, gzip.GzipFile(fileobj=output, filename="", mode="wb", mtime=0) as compressed:
    with tarfile.open(fileobj=compressed, mode="w", format=tarfile.USTAR_FORMAT) as package:
        package.add(app, arcname="opsglyph_demo", filter=portable)
PY
(cd "$stage" && shasum -a 256 "$archive") > "$stage/$archive.sha256"
mv -f -- "$stage/$archive" "$output/$archive"
mv -f -- "$stage/$archive.sha256" "$output/$archive.sha256"
printf 'Home Assistant app: %s\n' "$output/$archive"
