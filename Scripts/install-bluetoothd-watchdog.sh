#!/bin/sh
# Install or uninstall the bluetoothd watchdog (single LaunchDaemon).
# Usage: ./Scripts/install-bluetoothd-watchdog.sh [install|uninstall]
# Requires sudo. Installs one KeepAlive LaunchDaemon: the watchdog binary
# watches BlueToolFixupAPFSVerifyWatchdogEnabled and runs the bluetoothd
# footprint check while the kext is loaded, booting itself out after 3
# consecutive misses. Registration is idempotent: if already loaded,
# install only refreshes the installed files.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
ACTION=${1:-install}
LABEL=com.zjr-attention.BlueToolFixupAPFSVerifyFixup.bluetoothd-watchdog
PLIST=/Library/LaunchDaemons/$LABEL.plist

case "$ACTION" in
    install)
        sudo clang -Wall -Wextra -Werror -framework Foundation -framework IOKit \
            -framework CoreFoundation "$ROOT/Helper/watchdog-helper.m" \
            -o /usr/local/bin/bluetoothd-watchdog
        sudo chmod 755 /usr/local/bin/bluetoothd-watchdog
        sudo cp "$ROOT/LaunchDaemons/$LABEL.plist" "$PLIST"
        if sudo launchctl print "system/$LABEL" >/dev/null 2>&1; then
            echo "Watchdog $LABEL already registered; files refreshed, service left running"
        else
            sudo launchctl bootstrap system "$PLIST" || sudo launchctl load "$PLIST"
            echo "Registered watchdog $LABEL"
        fi
        ;;
    uninstall)
        sudo launchctl bootout system "$PLIST" 2>/dev/null || true
        sudo rm -f "$PLIST" /usr/local/bin/bluetoothd-watchdog
        echo "Uninstalled $LABEL"
        ;;
    *)
        echo "Usage: $0 [install|uninstall]" >&2
        exit 1
        ;;
esac
