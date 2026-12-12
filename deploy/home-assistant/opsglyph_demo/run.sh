#!/bin/sh
set -eu
umask 077

data_dir=/data/opsglyph
demo_tls_dir=/run/opsglyph/tls
device_tls_dir="$data_dir/tls"
runtime_file=/run/opsglyph-runtime

private_ipv4() {
    case "$1" in
        ''|*[!0-9.]*) return 1 ;;
    esac
    printf '%s\n' "$1" | awk -F. '
        NF != 4 { exit 1 }
        {
            for (i = 1; i <= 4; i++) {
                if ($i !~ /^[0-9]+$/ || $i ~ /^0[0-9]+$/ || $i < 0 || $i > 255) exit 1
            }
            if ($1 == 10) exit 0
            if ($1 == 172 && $2 >= 16 && $2 <= 31) exit 0
            if ($1 == 192 && $2 == 168) exit 0
            exit 1
        }
    '
}

if [ "$(id -u)" = 0 ]; then
    [ ! -L "$data_dir" ]
    [ -d "$data_dir" ] || mkdir -m 0700 "$data_dir"
    chown 10001:10001 "$data_dir"
    unset OPSGLYPH_LIVE_CONFIG OPSGLYPH_DEVICE_AUTH
    profile=demo
    device_access=false
    device_address=
    if [ -f /data/options.json ]; then
        profile=$(jq -er '.profile // "demo"' /data/options.json)
        device_access=$(jq -r '(.device_access // false) | tostring' /data/options.json)
        device_address=$(jq -r '.device_address // ""' /data/options.json)
    fi
    case "$profile" in
        demo)
            if [ "$device_access" = true ]; then
                echo 'LAN device access is available only in the LIVE profile.' >&2
                exit 2
            fi
            ;;
        live)
            temporary=$(mktemp /run/opsglyph-options.XXXXXX)
            trap 'rm -f -- "$temporary"' EXIT
            jq -ce --arg token_file "/config/github-actions.token" '
                (.github_repository // "") as $repository
                | (.github_branch // "") as $branch
                | (.github_workflow // "") as $workflow
                | {
                    approved_http_addresses: (.approved_http_addresses // []),
                    host: (if .host_metrics == true then
                        {id: "local", name: "Home Assistant runtime", mount: "/data"}
                    else null end),
                    github: (if $repository == "" then [] else
                        ($repository | split("/")) as $parts
                        | if ($parts | length) != 2 or $parts[0] == "" or $parts[1] == "" then
                            error("github_repository must be OWNER/REPOSITORY")
                        else [{
                            id: "github-actions",
                            name: ((if $workflow == "" then $parts[1] else $workflow end) | .[:48]),
                            owner: $parts[0],
                            repository: $parts[1],
                            branch: (if $branch == "" then "main" else $branch end),
                            workflow: (if $workflow == "" then null else $workflow end),
                            token_file: $token_file
                        }] end
                    end)
                }
            ' /data/options.json > "$temporary"
            chown 10001:10001 "$temporary"
            export OPSGLYPH_LIVE_CONFIG=/run/opsglyph-options.json
            mv -fT -- "$temporary" "$OPSGLYPH_LIVE_CONFIG"
            trap - EXIT
            ;;
        *) echo 'Choose the demo or live profile in OpsGlyph app options.' >&2; exit 2 ;;
    esac
    if [ "$device_access" = true ]; then
        if ! private_ipv4 "$device_address"; then
            echo 'device_address must be an explicit private IPv4 address.' >&2
            exit 2
        fi
        su-exec 10001:10001 mkdir -p -m 0700 "$device_tls_dir"
        su-exec 10001:10001 /usr/local/bin/device-tls "$device_tls_dir" "$device_address"
        export OPSGLYPH_DEVICE_AUTH=1
        printf 'device %s\n' "$device_address" > "$runtime_file"
    else
        printf 'loopback 127.0.0.1\n' > "$runtime_file"
    fi
    chown 10001:10001 "$runtime_file"
    exec su-exec 10001:10001 "$0"
fi
chmod 0700 "$data_dir"

IFS=' ' read -r mode device_address extra < "$runtime_file"
[ -z "$extra" ] || exit 2
if [ "$mode" = device ]; then
    private_ipv4 "$device_address" || exit 2
    tls_dir=$device_tls_dir/current
    device_bind="$device_address:8443"
    ca_base64=$(openssl base64 -A -in "$tls_dir/ca.pem")
    printf 'OpsGlyph LAN device listener: https://%s:8443 (paired access only).\n' "$device_address"
    printf 'OPSGLYPH_DEVICE_CA_PEM_BASE64=%s\n' "$ca_base64"
elif [ "$mode" = loopback ] && [ "$device_address" = 127.0.0.1 ]; then
    tls_dir=$demo_tls_dir
    rm -f -- "$tls_dir/ca.key" "$tls_dir/ca.pem" "$tls_dir/ca.srl" \
        "$tls_dir/server.csr" "$tls_dir/server.key" "$tls_dir/server.pem"
    /usr/local/bin/demo-tls "$tls_dir"
    device_bind=127.0.0.1:8443
else
    exit 2
fi

dashboard_bind=0.0.0.0:8099
if [ "${OPSGLYPH_HA_HOST_NETWORK:-0}" = 1 ]; then
    dashboard_bind=172.30.32.1:8099
fi
exec /usr/local/bin/opsglyph-server "$device_bind" "$tls_dir/server.pem" "$tls_dir/server.key" \
    ingress "$dashboard_bind" "$data_dir/dashboard.sqlite3"
