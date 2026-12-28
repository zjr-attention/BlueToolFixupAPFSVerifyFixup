#!/bin/sh
# Host tests for Helper/watchdog-helper.m: build it and smoke-run it with
# the kext property absent (should self-bootout after 3 misses).
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT HUP INT TERM
clang -Wall -Wextra -Werror -framework Foundation -framework IOKit \
    -framework CoreFoundation "$ROOT/Helper/watchdog-helper.m" -o "$TMP/bluetoothd-watchdog"
echo "PASS helper-compiles"
WATCHDOG_INTERVAL_SECONDS=1 WATCHDOG_BOOTOUT_AFTER_MISSES=1 \
    "$TMP/bluetoothd-watchdog" &
BPID=$!
sleep 3
if kill -0 "$BPID" 2>/dev/null; then
    echo "FAIL helper-did-not-exit: still running after 3 misses" >&2
    kill "$BPID"
    exit 1
fi
wait "$BPID" 2>/dev/null || true
echo "PASS helper-self-bootout"
