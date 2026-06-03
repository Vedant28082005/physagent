#!/usr/bin/env bash
# PhysAgent firmware — flash helper (macOS / Linux)
#
# Sources $IDF_PATH/export.sh (must be set in your env or passed via $1), then
# runs `idf.py -p <port> flash` (and optionally `monitor`).
#
# Usage:
#   ./flash.sh                         # flash on first detected port, no monitor
#   ./flash.sh /dev/ttyUSB0            # flash on a specific port
#   ./flash.sh /dev/ttyUSB0 monitor    # flash, then open serial monitor
#   ./flash.sh build                   # just build, no flash
set -euo pipefail

if [ -z "${IDF_PATH:-}" ]; then
    # Try the common install location
    if [ -d "$HOME/esp/esp-idf" ]; then
        export IDF_PATH="$HOME/esp/esp-idf"
    else
        echo "Set IDF_PATH first or install ESP-IDF to ~/esp/esp-idf" >&2
        exit 1
    fi
fi

# shellcheck disable=SC1091
source "$IDF_PATH/export.sh"

cd "$(dirname "$0")"

ACTION="${1:-flash}"

case "$ACTION" in
    build)   idf.py build ;;
    monitor) idf.py monitor ;;
    *)
        # Treat first arg as port, second as optional "monitor"
        PORT="${1:-}"
        if [ -n "$PORT" ]; then
            if [ "${2:-}" = "monitor" ]; then
                idf.py -p "$PORT" flash monitor
            else
                idf.py -p "$PORT" flash
            fi
        else
            # No port specified — let idf.py auto-detect
            if [ "${2:-}" = "monitor" ]; then
                idf.py flash monitor
            else
                idf.py flash
            fi
        fi
        ;;
esac
