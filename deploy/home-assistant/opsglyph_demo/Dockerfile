FROM docker.io/library/alpine:3.24.4@sha256:1829893486be257df5049ab3b7fc95afbd0fc09d89803cbc580bda1ba5386b29

ARG BUILD_ARCH=aarch64
ARG BUILD_VERSION=0.4.3
LABEL io.hass.type="app" io.hass.arch="$BUILD_ARCH" io.hass.version="$BUILD_VERSION"

RUN apk upgrade --no-cache \
    && apk add --no-cache curl jq openssl su-exec \
    && addgroup -S -g 10001 opsglyph \
    && adduser -S -D -H -u 10001 -G opsglyph opsglyph \
    && install -d -m 0755 /data \
    && install -d -o opsglyph -g opsglyph -m 0700 /run/opsglyph/tls

COPY opsglyph-server demo-tls device-tls opsglyph-health /usr/local/bin/
COPY run.sh /usr/local/bin/opsglyph-app
RUN chmod 0555 /usr/local/bin/opsglyph-server /usr/local/bin/demo-tls \
    /usr/local/bin/device-tls /usr/local/bin/opsglyph-health /usr/local/bin/opsglyph-app

HEALTHCHECK --start-period=10s --interval=30s --timeout=3s CMD \
    su-exec 10001:10001 /usr/local/bin/opsglyph-health
ENTRYPOINT ["/usr/local/bin/opsglyph-app"]
