#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
"$ROOT/Scripts/prepare-deps.sh"
cd "$ROOT"
CONFIGURATION=${CONFIGURATION:-Release}
BUILD_PRODUCTS=${BUILD_PRODUCTS:-"$ROOT/Build/Products/$CONFIGURATION"}
LOG=${BUILD_LOG:-"$HOME/Desktop/BlueToolFixupAPFSVerifyFixup-build.log"}
mkdir -p "$(dirname "$LOG")"
PRODUCT="$BUILD_PRODUCTS/BlueToolFixupAPFSVerifyFixup.kext"

if ! "$ROOT/Tests/run-host-tests.sh" >"$LOG" 2>&1; then
  echo "HOST TESTS FAILED; last 100 log lines:"
  tail -100 "$LOG"
  echo "Full log: $LOG"
  exit 1
fi

if xcodebuild \
  -project BlueToolFixupAPFSVerifyFixup.xcodeproj \
  -target BlueToolFixupAPFSVerifyFixup \
  -configuration "$CONFIGURATION" \
  -sdk macosx \
  -arch x86_64 \
  CONFIGURATION_BUILD_DIR="$BUILD_PRODUCTS" \
  CODE_SIGNING_ALLOWED=NO \
  build >>"$LOG" 2>&1 && \
  /usr/bin/codesign --force --deep --sign - "$PRODUCT" >>"$LOG" 2>&1 && \
  /usr/bin/codesign --verify --deep --strict "$PRODUCT" >>"$LOG" 2>&1; then
  echo "BUILD SUCCEEDED (ad-hoc signed)"
  echo "Log: $LOG"
  echo "Product: $PRODUCT"
else
  echo "BUILD OR SIGNING FAILED; last 100 log lines:"
  tail -100 "$LOG"
  echo "Full log: $LOG"
  exit 1
fi
