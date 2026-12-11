#!/bin/sh
set -eu

context=$1
stage=$2
app=$3

docker_local() {
    docker --context "$context" "$@"
}

docker_local buildx build --builder "$context" --platform linux/arm64 --no-cache \
    --load --iidfile "$stage/image" "$app"
image=$(cat "$stage/image")
[ "$(docker_local image inspect --format '{{.Os}}/{{.Architecture}}' "$image")" = 'linux/arm64' ]
version=$(awk '$1 == "version:" {gsub(/["\047]/, "", $2); print $2; exit}' "$app/config.yaml")
image_version=$(docker_local image inspect --format '{{index .Config.Labels "io.hass.version"}}' "$image")
if [ -z "$version" ] || [ "$version" != "$image_version" ]; then
    echo 'The Home Assistant image version must match config.yaml.' >&2
    exit 1
fi

# A mismatched legacy CA and key must be recoverable without publishing a partial set.
docker_local run --rm --network none --cap-drop ALL --security-opt no-new-privileges \
    --entrypoint sh "$image" -ec '
        directory=/tmp/device-tls
        mkdir -m 0700 "$directory"
        openssl req -new -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -noenc \
            -days 2 -subj /CN=first -keyout /tmp/first.key -out "$directory/ca.pem" >/dev/null 2>&1
        openssl req -new -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -noenc \
            -days 2 -subj /CN=second -keyout "$directory/ca.key" -out /tmp/second.pem >/dev/null 2>&1
        /usr/local/bin/device-tls "$directory" 192.168.77.3
        first=$(sha256sum "$directory/current/ca.pem")
        certificate=$(sha256sum "$directory/current/server.pem")
        mkdir "$directory/generation-interrupted"
        printf incomplete > "$directory/generation-interrupted/ca.pem"
        /usr/local/bin/device-tls "$directory" 192.168.77.3
        [ "$(sha256sum "$directory/current/ca.pem")" = "$first" ]
        [ "$(sha256sum "$directory/current/server.pem")" = "$certificate" ]
        [ ! -e "$directory/generation-interrupted" ]
        openssl verify -verify_ip 192.168.77.3 -purpose sslserver \
            -CAfile "$directory/current/ca.pem" "$directory/current/server.pem" >/dev/null
    '
echo 'Recovered an inconsistent legacy CA/key and reused the validated atomic generation.'

name="opsglyph-check-$(basename "$stage")"
network=$(docker_local network create --internal --subnet 172.30.32.0/24 "$name")
printf '%s\n' "$network" > "$stage/network"
volume=$(docker_local volume create "$name")
printf '%s\n' "$volume" > "$stage/volume"
app_config=$(docker_local volume create "$name-config")
printf '%s\n' "$app_config" > "$stage/volume1"

start_app() {
    container=$(docker_local run --detach --cidfile "$stage/container" \
        --network "$network" --ip 172.30.32.3 \
        --mount "type=volume,source=$volume,target=/data" \
        --mount "type=volume,source=$app_config,target=/config,readonly" \
        --cap-drop ALL --cap-add CHOWN --cap-add SETUID --cap-add SETGID \
        --security-opt no-new-privileges --health-interval 1s --health-start-period 0s "$image")
}

probe() {
    peer=$1
    shift
    docker_local run --rm -i --network "$network" --ip "$peer" \
        --user 10001:10001 --cap-drop ALL --security-opt no-new-privileges \
        --entrypoint sh "$image" -es "$@"
}

wait_ready() {
    started=$(date +%s)
    while [ "$(docker_local inspect --format '{{.State.Health.Status}}' "$container")" != healthy ]; do
        if [ "$(( $(date +%s) - started ))" -ge 10 ]; then
            docker_local logs "$container" >&2
            echo 'The loopback health check missed the 10-second readiness budget.' >&2
            return 1
        fi
        sleep 0.2
    done
    printf 'Ready in %s s (budget: 10 s).\n' "$(( $(date +%s) - started ))"
}

ca_fingerprint() {
    docker_local exec --user 10001:10001 "$container" sha256sum /run/opsglyph/tls/ca.pem
}

check_snapshot() {
    profile=$1
    expected_layout=$2
    docker_local exec --user 10001:10001 "$container" curl --noproxy '*' --resolve localhost:8443:127.0.0.1 \
        --fail --silent --show-error --max-time 2 --cacert /run/opsglyph/tls/ca.pem \
        https://localhost:8443/api/v1/device/snapshot > "$stage/snapshot.json"
    python3 - "$stage/snapshot.json" "$profile" "$expected_layout" <<'PY'
import json
from pathlib import Path
import sys

body = Path(sys.argv[1]).read_bytes()
snapshot = json.loads(body)
if (
    len(body) > 12 * 1024
    or snapshot["mode"] != sys.argv[2]
    or snapshot["schema_version"] != 1
    or snapshot["layout"] != json.loads(sys.argv[3])
):
    raise SystemExit("Unexpected loopback snapshot")
print(f"Verified the {sys.argv[2].upper()} snapshot and terminal layout over ARM64 loopback HTTPS.")
PY
}

start_app
wait_ready
docker_local exec "$container" sh -ec 'grep -q "^Uid:[[:space:]]*10001[[:space:]]" "/proc/$(pidof opsglyph-server)/status"'
check_snapshot demo '["health","sources","latency","incidents"]'

# The first request warms TLS. The next 60 must reuse that connection.
docker_local exec --user 10001:10001 -i "$container" sh -es > "$stage/latency.raw" <<'SH'
set --
count=0
while [ "$count" -lt 61 ]; do
    set -- "$@" --output /dev/null https://localhost:8443/api/v1/device/snapshot
    count=$(( count + 1 ))
done
exec curl --noproxy '*' --resolve localhost:8443:127.0.0.1 \
    --fail --silent --show-error --max-time 2 --cacert /run/opsglyph/tls/ca.pem \
    --write-out '%{time_total} %{num_connects}\n' "$@"
SH
awk 'NR > 1 { if ($2 != 0) exit 1; print $1 } END { if (NR != 61) exit 1 }' \
    "$stage/latency.raw" > "$stage/warm-times"
LC_ALL=C sort -n "$stage/warm-times" | awk 'NR == 57 {
    printf "Container loopback HTTPS p95: %.2f ms (60 warm requests).\n", $1 * 1000
    if ($1 > 0.1) exit 1
}'
docker_local stats --no-stream --format 'Container memory sample: {{.MemUsage}}' "$container"

probe 172.30.32.4 <<'SH'
code=$(curl --silent --show-error --max-time 2 --output /dev/null --write-out '%{http_code}' \
    --header 'X-Remote-User-Id: trial-admin' --header 'X-Remote-User-Groups: system-admin' \
    http://172.30.32.3:8099/)
[ "$code" = 403 ]
SH

probe 172.30.32.2 <<'SH'
dashboard=http://172.30.32.3:8099
request() {
    curl --silent --show-error --max-time 2 --header 'X-Remote-User-Id: trial-admin' "$@"
}
admin_request() {
    request --header 'X-Remote-User-Groups: system-admin' "$@"
}
[ "$(request --output /dev/null --write-out '%{http_code}' --header 'X-Remote-User-Groups: system-users' "$dashboard/")" = 403 ]
html=$(admin_request --fail "$dashboard/")
intent=$(printf '%s\n' "$html" | sed -n 's/.*name="opsglyph-intent" content="\([a-f0-9]*\)".*/\1/p')
[ "${#intent}" = 32 ]
saved=$(admin_request --fail --request PUT --header 'Content-Type: application/json' \
    --header "X-OpsGlyph-Intent: $intent" --data '{"revision":0,"blocks":["incidents","sources"]}' \
    "$dashboard/api/v1/dashboard/layout")
[ "$saved" = '{"revision":1,"blocks":["incidents","sources"]}' ]
SH
echo 'Ingress rejected a direct peer and a non-admin, then saved the admin layout.'
check_snapshot demo '["incidents","sources"]'

before=$(ca_fingerprint)
docker_local stop --time 8 "$container" >/dev/null
[ "$(docker_local inspect --format '{{.State.ExitCode}}' "$container")" = 0 ]
docker_local rm "$container" >/dev/null
rm -- "$stage/container"
start_app
wait_ready
[ "$(ca_fingerprint)" != "$before" ]

probe 172.30.32.2 <<'SH'
saved=$(curl --fail --silent --show-error --max-time 2 \
    --header 'X-Remote-User-Id: trial-admin' --header 'X-Remote-User-Groups: system-admin' \
    http://172.30.32.3:8099/api/v1/dashboard/layout)
[ "$saved" = '{"revision":1,"blocks":["incidents","sources"]}' ]
SH

docker_local stop --time 8 "$container" >/dev/null
[ "$(docker_local inspect --format '{{.State.ExitCode}}' "$container")" = 0 ]
echo 'Container recreation preserved the SQLite layout, rotated the test CA and shut down cleanly.'

docker_local rm "$container" >/dev/null
rm -- "$stage/container"
docker_local run --rm --network none --mount "type=volume,source=$volume,target=/data" \
    --entrypoint sh "$image" -ec '
        umask 077
        printf "%s\n" "$1" > /data/options.json
    ' options '{"profile":"live","host_metrics":true,"approved_http_addresses":["172.30.32.2:8080"]}'
start_app
wait_ready
check_snapshot live '["incidents","sources"]'

probe 172.30.32.2 <<'SH'
dashboard=http://172.30.32.3:8099
admin_request() {
    curl --fail --silent --show-error --max-time 3 \
        --header 'X-Remote-User-Id: trial-admin' \
        --header 'X-Remote-User-Groups: system-admin' "$@"
}
cat > /tmp/health-response <<'RESPONSE'
#!/bin/sh
blank=$(printf '\r')
while IFS= read -r line && [ "$line" != "$blank" ]; do
    :
done
printf 'HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n'
RESPONSE
chmod 0555 /tmp/health-response
busybox nc -lk -p 8080 -e /tmp/health-response &
responder=$!
trap 'kill "$responder" 2>/dev/null || true' EXIT
html=$(admin_request "$dashboard/")
intent=$(printf '%s\n' "$html" | sed -n 's/.*name="opsglyph-intent" content="\([a-f0-9]*\)".*/\1/p')
[ "${#intent}" = 32 ]
created=$(admin_request --request POST --header 'Content-Type: application/json' \
    --header "X-OpsGlyph-Intent: $intent" \
    --data '{"id":"trial-http","name":"Trial HTTP","url":"http://172.30.32.2:8080/","approved_address":"172.30.32.2:8080","interval_s":15}' \
    "$dashboard/api/v1/admin/sources")
printf '%s\n' "$created" | jq -e '.id == "trial-http"' >/dev/null
result=$(admin_request --request POST --header "X-OpsGlyph-Intent: $intent" \
    "$dashboard/api/v1/admin/sources/trial-http/test")
printf '%s\n' "$result" | jq -e '.outcome == "healthy"' >/dev/null
SH

docker_local stop --time 8 "$container" >/dev/null
[ "$(docker_local inspect --format '{{.State.ExitCode}}' "$container")" = 0 ]
echo 'Supervisor options selected LIVE and the authorized HTTP endpoint passed a real check on the isolated network.'

docker_local rm "$container" >/dev/null
rm -- "$stage/container"
docker_local run --rm --network none --mount "type=volume,source=$volume,target=/data" \
    --mount "type=volume,source=$app_config,target=/config" \
    --entrypoint sh "$image" -ec '
        umask 077
        printf "%s\n" "$1" > /data/options.json
        printf "opsglyph-check-placeholder\n" > /config/github-actions.token
        chown 10001:10001 /config/github-actions.token
    ' options '{"profile":"live","host_metrics":false,"device_access":true,"device_address":"172.30.32.3","approved_http_addresses":[],"github_repository":"example/service","github_branch":"","github_workflow":"deploy.yml"}'
start_app
wait_ready
docker_local exec --user 10001:10001 "$container" jq -e '
    .github | length == 1 and (.[0] | .owner == "example" and .repository == "service"
        and .branch == "main" and .workflow == "deploy.yml"
        and .token_file == "/config/github-actions.token")
' /run/opsglyph-options.json >/dev/null
echo 'GitHub Actions accepted a blank branch as main and loaded the private token file on the isolated network.'
docker_local exec --user 10001:10001 "$container" sh -ec '
    [ "$(stat -c %a /data/opsglyph/tls)" = 700 ]
    [ "$(stat -Lc %a /data/opsglyph/tls/current)" = 700 ]
    for file in ca.pem ca.key server.pem server.key address; do
        [ "$(stat -c %a /data/opsglyph/tls/current/$file)" = 600 ]
    done
    openssl verify -verify_ip 172.30.32.3 -purpose sslserver \
        -CAfile /data/opsglyph/tls/current/ca.pem /data/opsglyph/tls/current/server.pem
'
docker_local cp "$container:/data/opsglyph/tls/current/ca.pem" "$stage/device-ca.pem"
chmod 0644 "$stage/device-ca.pem"

docker_local run --rm -i --network "$network" --ip 172.30.32.2 \
    --user 10001:10001 --cap-drop ALL --security-opt no-new-privileges \
    --mount "type=bind,source=$stage/device-ca.pem,target=/tmp/device-ca.pem,readonly" \
    --entrypoint sh "$image" -es > "$stage/device-latency.raw" <<'SH'
set -eu
dashboard=http://172.30.32.3:8099
admin() {
    curl --fail --silent --show-error --max-time 3 \
        --header 'X-Remote-User-Id: trial-admin' \
        --header 'X-Remote-User-Groups: system-admin' "$@"
}
html=$(admin "$dashboard/")
intent=$(printf '%s\n' "$html" | sed -n 's/.*name="opsglyph-intent" content="\([a-f0-9]*\)".*/\1/p')
credentials=$(admin --request POST --header 'Content-Type: application/json' \
    --header "X-OpsGlyph-Intent: $intent" --data '{"name":"LAN check"}' \
    "$dashboard/api/v1/admin/devices")
id=$(printf '%s\n' "$credentials" | jq -er .id)
token=$(printf '%s\n' "$credentials" | jq -er .token)
device=https://172.30.32.3:8443/api/v1/device/snapshot
[ "$(curl --cacert /tmp/device-ca.pem --silent --output /dev/null --write-out '%{http_code}' "$device")" = 401 ]
[ "$(curl --cacert /tmp/device-ca.pem --silent --output /dev/null --write-out '%{http_code}' \
    --header 'Authorization: Bearer rogue' --header "X-OpsGlyph-Device: $id" "$device")" = 401 ]
if curl --silent --max-time 2 --output /dev/null "$device"; then
    echo 'The system trust store unexpectedly accepted the private device CA.' >&2
    exit 1
fi
if curl --cacert /tmp/device-ca.pem --resolve 172.30.32.4:8443:172.30.32.3 \
    --silent --max-time 2 --output /dev/null https://172.30.32.4:8443/readyz; then
    echo 'The certificate unexpectedly matched the wrong private address.' >&2
    exit 1
fi
set --
count=0
while [ "$count" -lt 61 ]; do
    set -- "$@" --output /dev/null "$device"
    count=$((count + 1))
done
exec curl --cacert /tmp/device-ca.pem --fail --silent --show-error --max-time 2 \
    --header "Authorization: Bearer $token" --header "X-OpsGlyph-Device: $id" \
    --write-out '%{time_total} %{num_connects}\n' "$@"
SH
awk 'NR > 1 { if ($2 != 0) exit 1; print $1 } END { if (NR != 61) exit 1 }' \
    "$stage/device-latency.raw" > "$stage/device-warm-times"
LC_ALL=C sort -n "$stage/device-warm-times" | awk 'NR == 57 {
    printf "Paired LAN-style HTTPS p95: %.2f ms (60 warm requests; budget: 100 ms).\n", $1 * 1000
    if ($1 > 0.1) exit 1
}'

device_ca=$(docker_local exec --user 10001:10001 "$container" sha256sum /data/opsglyph/tls/current/ca.pem)
device_cert=$(docker_local exec --user 10001:10001 "$container" sha256sum /data/opsglyph/tls/current/server.pem)
docker_local stop --time 8 "$container" >/dev/null
docker_local rm "$container" >/dev/null
rm -- "$stage/container"
start_app
wait_ready
[ "$(docker_local exec --user 10001:10001 "$container" sha256sum /data/opsglyph/tls/current/ca.pem)" = "$device_ca" ]
[ "$(docker_local exec --user 10001:10001 "$container" sha256sum /data/opsglyph/tls/current/server.pem)" = "$device_cert" ]
docker_local stop --time 8 "$container" >/dev/null
[ "$(docker_local inspect --format '{{.State.ExitCode}}' "$container")" = 0 ]
echo 'LIVE bound the authenticated device API to one private address; CA and SAN-IP certificate survived recreation.'

docker_local rm "$container" >/dev/null
rm -- "$stage/container"
docker_local network rm "$network" >/dev/null
: > "$stage/network"
docker_local run --rm --network none --mount "type=volume,source=$volume,target=/data" \
    --entrypoint sh "$image" -ec '
        umask 077
        printf "%s\n" "$1" > /data/options.json
    ' options '{"profile":"live","host_metrics":false,"device_access":true,"device_address":"192.168.77.3","approved_http_addresses":[]}'
host_ingress=$(docker_local network create --internal --subnet 172.30.32.0/24 \
    --gateway 172.30.32.254 "$name-host-ingress")
printf '%s\n' "$host_ingress" > "$stage/network1"
host_device=$(docker_local network create --internal --subnet 192.168.77.0/24 \
    --gateway 192.168.77.254 "$name-host-device")
printf '%s\n' "$host_device" > "$stage/network2"
container=$(docker_local create --cidfile "$stage/container" \
    --network "$host_ingress" --ip 172.30.32.1 \
    --mount "type=volume,source=$volume,target=/data" \
    --env OPSGLYPH_HA_HOST_NETWORK=1 \
    --cap-drop ALL --cap-add CHOWN --cap-add SETUID --cap-add SETGID \
    --security-opt no-new-privileges --health-interval 1s --health-start-period 0s "$image")
docker_local network connect --ip 192.168.77.3 "$host_device" "$container"
docker_local start "$container" >/dev/null
wait_ready

docker_local run --rm -i --network "$host_ingress" --ip 172.30.32.2 \
    --user 10001:10001 --cap-drop ALL --security-opt no-new-privileges \
    --entrypoint sh "$image" -es > "$stage/host-credentials.json" <<'SH'
set -eu
dashboard=http://172.30.32.1:8099
if curl --silent --max-time 1 --output /dev/null https://172.30.32.1:8443/readyz; then
    echo 'Device HTTPS unexpectedly listened on the Ingress address.' >&2
    exit 1
fi
admin() {
    curl --fail --silent --show-error --max-time 3 \
        --header 'X-Remote-User-Id: trial-admin' \
        --header 'X-Remote-User-Groups: system-admin' "$@"
}
html=$(admin "$dashboard/")
intent=$(printf '%s\n' "$html" | sed -n 's/.*name="opsglyph-intent" content="\([a-f0-9]*\)".*/\1/p')
admin --request POST --header 'Content-Type: application/json' \
    --header "X-OpsGlyph-Intent: $intent" --data '{"name":"Host-network check"}' \
    "$dashboard/api/v1/admin/devices"
SH
docker_local cp "$container:/data/opsglyph/tls/current/ca.pem" "$stage/host-device-ca.pem"
chmod 0644 "$stage/host-device-ca.pem" "$stage/host-credentials.json"
docker_local run --rm -i --network "$host_device" --ip 192.168.77.2 \
    --user 10001:10001 --cap-drop ALL --security-opt no-new-privileges \
    --mount "type=bind,source=$stage/host-device-ca.pem,target=/tmp/ca.pem,readonly" \
    --mount "type=bind,source=$stage/host-credentials.json,target=/tmp/credentials.json,readonly" \
    --entrypoint sh "$image" -es <<'SH'
set -eu
if curl --silent --max-time 1 --output /dev/null http://192.168.77.3:8099/; then
    echo 'Ingress unexpectedly listened on the device address.' >&2
    exit 1
fi
id=$(jq -er .id /tmp/credentials.json)
token=$(jq -er .token /tmp/credentials.json)
device=https://192.168.77.3:8443/api/v1/device/snapshot
[ "$(curl --cacert /tmp/ca.pem --silent --output /dev/null --write-out '%{http_code}' \
    --header "Authorization: Bearer $token" --header "X-OpsGlyph-Device: $id" "$device")" = 200 ]
SH
docker_local exec --user 10001:10001 "$container" openssl verify -verify_ip 192.168.77.3 \
    -purpose sslserver -CAfile /data/opsglyph/tls/current/ca.pem \
    /data/opsglyph/tls/current/server.pem >/dev/null
if docker_local exec --user 10001:10001 "$container" openssl verify -verify_ip 192.168.77.4 \
    -purpose sslserver -CAfile /data/opsglyph/tls/current/ca.pem \
    /data/opsglyph/tls/current/server.pem >/dev/null 2>&1; then
    echo 'The host-network certificate unexpectedly matched the wrong device address.' >&2
    exit 1
fi
docker_local stop --time 8 "$container" >/dev/null
[ "$(docker_local inspect --format '{{.State.ExitCode}}' "$container")" = 0 ]
echo 'Dual-interface fixture isolated Ingress on 172.30.32.1:8099 and paired HTTPS on the configured private device address.'
