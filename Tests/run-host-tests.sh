#!/bin/sh
set -eu
CXX="${CXX:-clang++}"
FLAGS="-std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer"
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
TMPDIR_BASE=$(mktemp -d)
trap 'rm -rf "$TMPDIR_BASE"' EXIT HUP INT TERM
for test in test_pages test_kc_symbol test_abi test_runtime test_watchdog; do
    "$CXX" $FLAGS "$ROOT/Tests/$test.cpp" -o "$TMPDIR_BASE/$test"
    "$TMPDIR_BASE/$test"
done
python3 "$ROOT/Tests/test_kext_metadata.py" "$ROOT/Resources/Info.plist" "$ROOT/Sources/kern_start.cpp" \
    "$ROOT/Sources/kmod_info.cpp" "$ROOT/BlueToolFixupAPFSVerifyFixup.xcodeproj/project.pbxproj"
