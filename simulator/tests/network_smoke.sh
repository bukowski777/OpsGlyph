#!/bin/sh
set -eu

if [ "$#" -ne 5 ]; then
    echo "Usage: $0 SERVER SIMULATOR HTTP_CLIENT_TEST TLS_HELPER FIXTURES" >&2
    exit 2
fi

server=$1
simulator=$2
http_test=$3
tls_helper=$4
fixtures=$5
port=0
temporary=$(mktemp -d "${TMPDIR:-/tmp}/opsglyph-network.XXXXXX")
server_pid=
stall_pid=
simulator_pid=

stop_pid() {
    pid=$1
    if [ -n "$pid" ]; then
        kill "$pid" >/dev/null 2>&1 || true
        wait "$pid" >/dev/null 2>&1 || true
    fi
}

cleanup() {
    stop_pid "$simulator_pid"
    stop_pid "$stall_pid"
    stop_pid "$server_pid"
    rm -rf -- "$temporary"
}
trap cleanup EXIT INT TERM

mkdir "$temporary/good" "$temporary/wrong"
"$tls_helper" "$temporary/good" >/dev/null 2>&1
"$tls_helper" "$temporary/wrong" >/dev/null 2>&1

start_server() {
    "$server" "127.0.0.1:$port" "$temporary/good/server.pem" \
        "$temporary/good/server.key" >"$temporary/server.log" 2>&1 &
    server_pid=$!
    wait_for_line "$temporary/server.log" '^OpsGlyph DEMO listening on https://localhost:'
    port=$(sed -n 's/^OpsGlyph DEMO listening on https:\/\/localhost://p' "$temporary/server.log")
}

wait_for_line() {
    file=$1
    pattern=$2
    count=0
    until grep -q "$pattern" "$file" 2>/dev/null; do
        if [ "$count" -eq 40 ]; then
            cat "$file" >&2
            return 1
        fi
        count=$((count + 1))
        sleep 0.1
    done
}

start_server
python3 -u - "$temporary/good/server.pem" "$temporary/good/server.key" >"$temporary/stall.log" 2>&1 <<'PY' &
import socket
import ssl
import sys
from time import sleep

context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
context.load_cert_chain(*sys.argv[1:])
with socket.socket() as listener:
    listener.bind(("127.0.0.1", 0))
    listener.listen(1)
    listener.settimeout(4)
    print(listener.getsockname()[1])
    for headers in (b'ETag: "unsolicited"\r\n', b'ETag: "wrong"\r\n', b'', None):
        peer, _ = listener.accept()
        with context.wrap_socket(peer, server_side=True) as tls:
            tls.recv(4096)
            if headers is None:
                sleep(2)
            else:
                tls.sendall(b'HTTP/1.1 304 Not Modified\r\n' + headers + b'Connection: close\r\n\r\n')
PY
stall_pid=$!
wait_for_line "$temporary/stall.log" '^[0-9][0-9]*$'
stall_port=$(head -n 1 "$temporary/stall.log")

"$http_test" "https://localhost:$port/api/v1/device/snapshot" \
    "$temporary/good/ca.pem" "$temporary/wrong/ca.pem" \
    "https://localhost:$stall_port/api/v1/device/snapshot"

stop_pid "$stall_pid"
stall_pid=
stop_pid "$server_pid"
server_pid=

SDL_VIDEODRIVER=dummy "$simulator" "$fixtures" \
    --endpoint "https://localhost:$port/api/v1/device/snapshot" \
    --ca "$temporary/good/ca.pem" --poll-ms 200 --run-for-ms 4800 \
    >"$temporary/simulator.log" 2>&1 &
simulator_pid=$!

wait_for_line "$temporary/simulator.log" '^network: offline'
start_server
wait_for_line "$temporary/simulator.log" '^network: not modified, age '
stop_pid "$server_pid"
server_pid=
wait_for_line "$temporary/simulator.log" '^network: offline, retaining sequence '
start_server

wait "$simulator_pid"
simulator_pid=
stop_pid "$server_pid"
server_pid=

grep -q '^network: offline' "$temporary/simulator.log"
grep -q '^network: connected snapshot sequence ' "$temporary/simulator.log"
grep -q '^network: not modified, age ' "$temporary/simulator.log"
grep -q '^network: reconnected snapshot sequence ' "$temporary/simulator.log"
grep -q '^network: offline, retaining sequence ' "$temporary/simulator.log"

echo "Simulator: bounded asynchronous polling, offline retention and reconnect passed."
