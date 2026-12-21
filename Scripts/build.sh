#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
"$ROOT/Scripts/prepare-deps.sh"
cd "$ROOT"

# Build both configurations by default, mirroring other Black Apple projects
# (e.g. Lilu / WhateverGreen publish a Release and a Debug kext per release).
# CONFIGURATIONS overrides the list; the legacy singular CONFIGURATION still
# selects exactly one configuration when set.
if [ -n "${CONFIGURATION:-}" ]; then
    CONFIGURATIONS="$CONFIGURATION"
fi
CONFIGURATIONS=${CONFIGURATIONS:-"Release Debug"}

# BUILD_PRODUCTS is a parent directory when several configurations are built,
# and the exact product directory when a single configuration is requested.
if [ -n "${BUILD_PRODUCTS:-}" ] && [ "$(printf '%s' "$CONFIGURATIONS" | wc -w | tr -d ' ')" -gt 1 ]; then
    PRODUCTS_PARENT="$BUILD_PRODUCTS"
elif [ -n "${BUILD_PRODUCTS:-}" ]; then
    PRODUCTS_PARENT=""
else
    PRODUCTS_PARENT="$ROOT/Build/Products"
fi

LOG=${BUILD_LOG:-"$HOME/Desktop/BlueToolFixupAPFSVerifyFixup-build.log"}
mkdir -p "$(dirname "$LOG")"

if ! "$ROOT/Tests/run-host-tests.sh" >"$LOG" 2>&1; then
    echo "HOST TESTS FAILED; last 100 log lines:"
    tail -100 "$LOG"
    echo "Full log: $LOG"
    exit 1
fi

for configuration in $CONFIGURATIONS; do
    if [ -n "$PRODUCTS_PARENT" ]; then
        product_dir="$PRODUCTS_PARENT/$configuration"
    else
        product_dir="$BUILD_PRODUCTS"
    fi
    product="$product_dir/BlueToolFixupAPFSVerifyFixup.kext"
    if [ "${BUILD_VERBOSE:-}" = "1" ]; then
        echo "Building $configuration: $product"
    fi
    if xcodebuild \
        -project BlueToolFixupAPFSVerifyFixup.xcodeproj \
        -target BlueToolFixupAPFSVerifyFixup \
        -configuration "$configuration" \
        -sdk macosx \
        -arch x86_64 \
        CONFIGURATION_BUILD_DIR="$product_dir" \
        CODE_SIGNING_ALLOWED=NO \
        build >>"$LOG" 2>&1 && \
        /usr/bin/codesign --force --deep --sign - "$product" >>"$LOG" 2>&1 && \
        /usr/bin/codesign --verify --deep --strict "$product" >>"$LOG" 2>&1; then
        if [ "${BUILD_VERBOSE:-}" = "1" ]; then
            echo "BUILD SUCCEEDED ($configuration, ad-hoc signed)"
            echo "Product: $product"
        fi
    else
        echo "BUILD OR SIGNING FAILED ($configuration); last 100 log lines:"
        tail -100 "$LOG"
        echo "Full log: $LOG"
        exit 1
    fi
done

if [ "${BUILD_VERBOSE:-}" = "1" ]; then
    echo "All builds succeeded (ad-hoc signed)"
    echo "Log: $LOG"
else
    echo "BUILD SUCCEEDED"
fi
