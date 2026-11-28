#!/usr/bin/env bash
# Build helper for this branch.
#
#   ./build.sh                 build UI + firmware (default env: esp32s2)
#   ./build.sh test            run native unit tests (decoder + configuration)
#   ./build.sh ota [host]      clean build, back up device config to backups/, upload over HTTP,
#                              then wait for the device to come back and show its version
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
        base="http://$host"
        auth=()
        [ -n "${AMS_USER:-}" ] && auth=(-u "$AMS_USER:${AMS_PASS:-}")

        echo "==> Checking device at $base"
        old_version=$(curl -s -m 5 "${auth[@]}" "$base/sysinfo.json" | sed -n 's/.*"version":"\([^"]*\)".*/\1/p')
        [ -n "$old_version" ] || { echo "Device at $host not reachable" >&2; exit 1; }
        echo "    running $old_version"

        if [ -n "$(git status --porcelain --untracked-files=no)" ]; then
            echo "WARNING: uncommitted changes; the version string will not match a commit" >&2
        fi

        echo "==> Clean build ($ENV)"
        "$PIO" run -e "$ENV" -t clean >/dev/null
        build_fw

        mkdir -p backups
        backup="backups/${host}-$(date +%Y%m%d-%H%M%S)-${old_version}.cfg"
        echo "==> Backing up configuration to $backup (includes secrets)"
        curl --fail -s -m 20 "${auth[@]}" -o "$backup" \
            "$base/configfile.cfg?ic=true&iw=true&im=true&ie=true&it=true&ig=true&in=true&is=true&ih=true"
        chmod 600 "$backup"
        head -1 "$backup" | grep -q '^amsconfig' || { echo "Backup looks invalid, aborting" >&2; exit 1; }

        echo "==> Uploading firmware to $base/firmware"
        # The device may drop the connection as it reboots, so judge success
        # by the version it reports afterwards rather than by curl's exit code.
        if ! curl --fail --show-error -m 300 "${auth[@]}" \
            -F "file=@.pio/build/$ENV/firmware.bin;filename=firmware.bin" \
            "$base/firmware" -o /dev/null; then
            echo "    upload request ended with an error; checking the device anyway"
        fi

        echo "==> Waiting for device to reboot"
        sleep 10
        for _ in $(seq 1 30); do
            new_version=$(curl -s -m 3 "${auth[@]}" "$base/sysinfo.json" | sed -n 's/.*"version":"\([^"]*\)".*/\1/p')
            if [ -n "$new_version" ]; then
                echo "==> Device is back, running $new_version (was $old_version)"
                expected=$(git rev-parse --short=8 HEAD)
                if [ "$new_version" != "$expected" ]; then
                    echo "WARNING: expected $expected; the upload may not have been applied" >&2
                    exit 1
                fi
                exit 0
            fi
            sleep 3
        done
        echo "Device did not come back within ~100 s; check it, or flash over USB with ./build.sh usb" >&2
        exit 1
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
        sed -n '2,18p' "$0"
        exit 1
        ;;
esac
