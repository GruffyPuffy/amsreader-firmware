#!/usr/bin/env bash
# Build helper for this branch.
#
#   ./build.sh                 build UI + firmware (default env: esp32s2)
#   ./build.sh test            run native unit tests (decoder + configuration)
#   ./build.sh ota [host]      build, then upload firmware.bin over HTTP to the device
#   ./build.sh usb             build, then flash over USB/serial
#   ./build.sh monitor         open serial monitor (115200)
#   ./build.sh clean           remove PlatformIO build output
#
# Environment overrides:
#   ENV=esp8266 ./build.sh     choose another PlatformIO env
#   AMS_HOST=192.168.1.138     default OTA target
#   AMS_USER / AMS_PASS        web UI credentials, if security is enabled
#   SKIP_UI=1                  skip the Svelte build (reuse existing ui/dist)
set -euo pipefail

cd "$(dirname "$0")"

ENV="${ENV:-esp32s2}"
AMS_HOST="${AMS_HOST:-192.168.1.138}"
PIO="${PIO:-$(command -v pio || echo "$HOME/.platformio/penv/bin/pio")}"

[ -x "$PIO" ] || { echo "PlatformIO not found (set PIO=/path/to/pio)" >&2; exit 1; }

build_ui() {
    [ "${SKIP_UI:-0}" = "1" ] && return
    echo "==> Building Svelte UI"
    (
        cd ui
        if [ ! -d node_modules ] || [ package-lock.json -nt node_modules/.package-lock.json ]; then
            npm ci
        fi
        npm run build
    )
}

build_fw() {
    build_ui
    echo "==> Building firmware ($ENV)"
    "$PIO" run -e "$ENV"
    echo "==> Firmware: .pio/build/$ENV/firmware.bin"
}

case "${1:-build}" in
    build)
        build_fw
        ;;
    test)
        "$PIO" test -e native -e native_config
        ;;
    ota)
        host="${2:-$AMS_HOST}"
        build_fw
        auth=()
        [ -n "${AMS_USER:-}" ] && auth=(-u "$AMS_USER:${AMS_PASS:-}")
        echo "==> Uploading to http://$host/firmware"
        curl --fail --show-error "${auth[@]}" \
            -F "file=@.pio/build/$ENV/firmware.bin;filename=firmware.bin" \
            "http://$host/firmware" -o /dev/null
        echo "==> Uploaded; device will reboot"
        ;;
    usb)
        build_ui
        "$PIO" run -e "$ENV" -t upload
        ;;
    monitor)
        "$PIO" device monitor -b 115200
        ;;
    clean)
        "$PIO" run -e "$ENV" -t clean
        ;;
    *)
        sed -n '2,17p' "$0"
        exit 1
        ;;
esac
