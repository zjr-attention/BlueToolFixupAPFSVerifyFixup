#!/bin/bash
# BlueToolFixupAPFSVerifyFixup: one-shot macOS 14/15/26 runtime/APFS verification exercise.
# Run only after installing the test KEXT through a recoverable OpenCore EFI.
set -u
set -o pipefail

OUT=${APFSVERIFY_LOG:-"$HOME/Desktop/BlueToolFixupAPFSVerifyFixup-runtime-$(date '+%Y%m%d-%H%M%S').log"}
STRESS=${1:-}
PRESSURE_PID=""

mkdir -p "$(dirname "$OUT")"
exec > >(tee "$OUT") 2>&1

cleanup() {
    if [ -n "$PRESSURE_PID" ] && kill -0 "$PRESSURE_PID" 2>/dev/null; then
        echo "Stopping memory_pressure (pid=$PRESSURE_PID)"
        kill -TERM "$PRESSURE_PID" 2>/dev/null || true
        for _ in 1 2 3 4 5; do
            kill -0 "$PRESSURE_PID" 2>/dev/null || break
            sleep 0.2
        done
        if kill -0 "$PRESSURE_PID" 2>/dev/null; then
            kill -KILL "$PRESSURE_PID" 2>/dev/null || true
        fi
        wait "$PRESSURE_PID" 2>/dev/null || true
    fi
}
trap cleanup EXIT
trap 'cleanup; exit 129' HUP
trap 'cleanup; exit 130' INT
trap 'cleanup; exit 143' TERM

snapshot() {
    registry=$(/usr/sbin/ioreg -l -w0 2>/dev/null)
    for key in \
        BlueToolFixupAPFSVerifyCodeSignHook BlueToolFixupAPFSVerifyAPFSHook \
        BlueToolFixupAPFSVerifyBluetoothDPages BlueToolFixupAPFSVerifyBlueToolPages BlueToolFixupAPFSVerifyPageOverflows \
        BlueToolFixupAPFSVerifyPageRecordUnrecorded \
        BlueToolFixupAPFSVerifyCalls BlueToolFixupAPFSVerifyCopyPreparations BlueToolFixupAPFSVerifyRestoredOverlaps \
        BlueToolFixupAPFSVerifyCopySuccesses BlueToolFixupAPFSVerifyCopyFailures \
        BlueToolFixupAPFSVerifyBluetoothDOverlaps BlueToolFixupAPFSVerifyBlueToolOverlaps \
        BlueToolFixupAPFSVerifyBluetoothDCopySuccesses BlueToolFixupAPFSVerifyBlueToolCopySuccesses \
        BlueToolFixupAPFSVerifyOriginalFallbacks \
        BlueToolFixupAPFSVerifyAllocationFailures BlueToolFixupAPFSVerifyIdentityMismatches \
        BlueToolFixupAPFSVerifyCodeSignRevalidations BlueToolFixupAPFSVerifyCodeSignRestorations \
        BlueToolFixupAPFSVerifyCodeSignRestoreFailures; do
        value=$(printf '%s\n' "$registry" | /usr/bin/grep -F "\"$key\"" | /usr/bin/sed -E 's/.*= ([0-9]+).*/\1/' | /usr/bin/head -1)
        [ -n "$value" ] || value=0
        printf '%s=%s\n' "$key" "$value"
    done
}

value_from_snapshot() {
    /usr/bin/awk -F= -v key="$1" '$1 == key { print $2; found=1 } END { if (!found) print 0 }' "$2"
}

root_dev=$(/bin/df -P / | /usr/bin/awk 'NR == 2 { print $1 }')
root_sealed=0
root_status=$(/usr/bin/csrutil authenticated-root status 2>/dev/null || true)
root_mount=$(/sbin/mount | /usr/bin/awk '$3 == "/" { print }')
case "$root_status $root_mount" in
    *enabled*"apfs, sealed,"*"read-only"*)
        root_sealed=1
        ;;
esac
bluetoolfixup_loaded=0
loaded_extensions=$(/usr/bin/kmutil showloaded 2>/dev/null || true)
case "$loaded_extensions" in
    *'as.acidanthera.BlueToolFixup'*)
        bluetoolfixup_loaded=1
        ;;
esac

check_target_signature() {
    target=$1
    target_dev=$(/bin/df -P "$target" 2>/dev/null | /usr/bin/awk 'NR == 2 { print $1 }')
    if /usr/bin/codesign --verify --strict --verbose=2 "$target"; then
        echo "SIGNATURE_OK: $target"
        return 0
    fi
    if [ "$root_sealed" -eq 1 ] && [ "$bluetoolfixup_loaded" -eq 1 ] &&
       [ -n "$target_dev" ] && [ "$target_dev" = "$root_dev" ] &&
       /usr/bin/codesign -d -vvv "$target" >/dev/null 2>&1; then
        echo "EXPECTED_IN_MEMORY_PATCH: $target is on the sealed read-only root,"
        echo "BlueToolFixup is loaded, and its signature metadata is readable."
        echo "The mismatch is consistent with BlueToolFixup's live page-cache patches."
        return 0
    fi
    echo "FAIL: codesign verification failed for $target without a verified"
    echo "      sealed-root/BlueToolFixup in-memory explanation."
    return 1
}

fail=0
inconclusive=0

printf '\n===== BlueToolFixupAPFSVerifyFixup runtime validation =====\n'
printf 'Timestamp: %s\n' "$(date)"
printf 'Host: %s\n' "$(/usr/bin/sw_vers -productVersion) ($( /usr/bin/sw_vers -buildVersion ))"
printf 'Kernel: %s\n' "$(/usr/bin/uname -a)"
printf 'Architecture: %s\n' "$(/usr/bin/uname -m)"

PRODUCT_VERSION=$(/usr/bin/sw_vers -productVersion)
PRODUCT_MAJOR=${PRODUCT_VERSION%%.*}
ARCH=$(/usr/bin/uname -m)

if [ "$ARCH" != "x86_64" ]; then
    echo "FAIL: this plug-in is x86_64-only (detected: $ARCH)."
    exit 2
fi
case "$PRODUCT_MAJOR" in
    14|15|26) ;;
    *)
        echo "FAIL: macOS $PRODUCT_VERSION is outside Sonoma/Sequoia/Tahoe (14.x/15.x/26.x)."
        exit 2
        ;;
esac

printf '\n===== Loaded kernel extensions =====\n'
/usr/bin/kmutil showloaded 2>&1 | /usr/bin/grep -Ei 'BlueToolFixupAPFSVerifyFixup|BlueToolFixup|Lilu|com.apple.filesystems.apfs' || true

printf '\n===== Initial IORegistry counters =====\n'
snapshot | tee /tmp/apfsverify-before.$$.txt

before_code=$(value_from_snapshot BlueToolFixupAPFSVerifyCodeSignHook /tmp/apfsverify-before.$$.txt)
before_apfs=$(value_from_snapshot BlueToolFixupAPFSVerifyAPFSHook /tmp/apfsverify-before.$$.txt)
if [ "$before_code" != "1" ] || [ "$before_apfs" != "1" ]; then
    echo "FAIL: both hooks must report 1 before stress (CodeSign=$before_code APFS=$before_apfs)."
    fail=1
fi

printf '\n===== Target executable signatures =====\n'
for target in /usr/sbin/bluetoothd /usr/sbin/BlueTool; do
    if [ ! -f "$target" ]; then
        echo "FAIL: missing target $target"
        fail=1
        continue
    fi
    /usr/bin/stat -f 'file=%N size=%z inode=%i' "$target"
    check_target_signature "$target" || fail=1
done

if [ "$fail" -ne 0 ]; then
    echo "FAIL: preflight checks failed; no pressure test was run."
    exit 3
fi

printf '\n===== Workload and APFS page-in exercise =====\n'
if [ "$STRESS" != "--stress-warn" ]; then
    echo "INCOMPLETE: pass --stress-warn to run the bounded 20-second real memory-pressure phase."
    echo "No stress was applied. Save open work before running the stress phase."
    inconclusive=1
else
    if [ ! -x /usr/bin/memory_pressure ]; then
        echo "FAIL: /usr/bin/memory_pressure is unavailable on this system."
        exit 5
    fi
    echo "Starting bounded WARN-level memory pressure for up to 20 seconds."
    echo "This is real allocation pressure, not simulated pressure. Stop with Ctrl-C if the Mac becomes sluggish."
    /usr/bin/memory_pressure -l warn >"/tmp/apfsverify-memory-pressure.$$.log" 2>&1 &
    PRESSURE_PID=$!
    sleep 3
    for iteration in 1 2 3 4; do
        echo "Read iteration $iteration"
        for target in /usr/sbin/bluetoothd /usr/sbin/BlueTool; do
            if [ -f "$target" ]; then
                /bin/dd if="$target" of=/dev/null bs=1m 2>&1 | /usr/bin/tail -2
            fi
        done
        sleep 2
    done
    sleep 5
    cleanup
    PRESSURE_PID=""
    cat "/tmp/apfsverify-memory-pressure.$$.log" 2>/dev/null || true
fi

printf '\n===== Post-exercise executable signatures =====\n'
for target in /usr/sbin/bluetoothd /usr/sbin/BlueTool; do
    if [ ! -f "$target" ]; then
        echo "FAIL: target disappeared during exercise: $target"
        fail=1
        continue
    fi
    check_target_signature "$target" || fail=1
done

printf '\n===== Final IORegistry counters =====\n'
snapshot | tee /tmp/apfsverify-after.$$.txt

after_code=$(value_from_snapshot BlueToolFixupAPFSVerifyCodeSignHook /tmp/apfsverify-after.$$.txt)
after_apfs=$(value_from_snapshot BlueToolFixupAPFSVerifyAPFSHook /tmp/apfsverify-after.$$.txt)
if [ "$after_code" != "1" ] || [ "$after_apfs" != "1" ]; then
    echo "FAIL: a hook status changed during the exercise (CodeSign=$after_code APFS=$after_apfs)."
    fail=1
fi

before_calls=$(value_from_snapshot BlueToolFixupAPFSVerifyCalls /tmp/apfsverify-before.$$.txt)
after_calls=$(value_from_snapshot BlueToolFixupAPFSVerifyCalls /tmp/apfsverify-after.$$.txt)
before_preps=$(value_from_snapshot BlueToolFixupAPFSVerifyCopyPreparations /tmp/apfsverify-before.$$.txt)
after_preps=$(value_from_snapshot BlueToolFixupAPFSVerifyCopyPreparations /tmp/apfsverify-after.$$.txt)
before_overlaps=$(value_from_snapshot BlueToolFixupAPFSVerifyRestoredOverlaps /tmp/apfsverify-before.$$.txt)
after_overlaps=$(value_from_snapshot BlueToolFixupAPFSVerifyRestoredOverlaps /tmp/apfsverify-after.$$.txt)
before_success=$(value_from_snapshot BlueToolFixupAPFSVerifyCopySuccesses /tmp/apfsverify-before.$$.txt)
after_success=$(value_from_snapshot BlueToolFixupAPFSVerifyCopySuccesses /tmp/apfsverify-after.$$.txt)
before_failures=$(value_from_snapshot BlueToolFixupAPFSVerifyCopyFailures /tmp/apfsverify-before.$$.txt)
after_failures=$(value_from_snapshot BlueToolFixupAPFSVerifyCopyFailures /tmp/apfsverify-after.$$.txt)
before_btd_success=$(value_from_snapshot BlueToolFixupAPFSVerifyBluetoothDCopySuccesses /tmp/apfsverify-before.$$.txt)
after_btd_success=$(value_from_snapshot BlueToolFixupAPFSVerifyBluetoothDCopySuccesses /tmp/apfsverify-after.$$.txt)
before_tool_success=$(value_from_snapshot BlueToolFixupAPFSVerifyBlueToolCopySuccesses /tmp/apfsverify-before.$$.txt)
after_tool_success=$(value_from_snapshot BlueToolFixupAPFSVerifyBlueToolCopySuccesses /tmp/apfsverify-after.$$.txt)

printf '\n===== Delta summary =====\n'
printf 'APFS verify calls: %s -> %s\n' "$before_calls" "$after_calls"
printf 'Private-copy preparations: %s -> %s\n' "$before_preps" "$after_preps"
printf 'Restored page overlaps: %s -> %s\n' "$before_overlaps" "$after_overlaps"
printf 'APFS accepted private copies: %s -> %s\n' "$before_success" "$after_success"
printf 'APFS rejected private copies: %s -> %s\n' "$before_failures" "$after_failures"
printf 'bluetoothd private-copy successes: %s -> %s\n' "$before_btd_success" "$after_btd_success"
printf 'BlueTool private-copy successes: %s -> %s\n' "$before_tool_success" "$after_tool_success"

printf '\n===== Kernel verification log =====\n'
/usr/bin/log show --last 30m --style compact --info --debug \
    --predicate 'process == "kernel" AND (eventMessage CONTAINS[c] "BlueToolFixupAPFSVerify" OR eventMessage CONTAINS[c] "APFSVFY" OR eventMessage CONTAINS[c] "Verification failed" OR eventMessage CONTAINS[c] "Data hash mismatch" OR eventMessage CONTAINS[c] "apfs_pagein")' \
    2>/dev/null | /usr/bin/tail -120 || true

if [ "$STRESS" = "--stress-warn" ]; then
    if [ "$after_preps" -gt "$before_preps" ] && [ "$after_overlaps" -gt "$before_overlaps" ] &&
       [ "$after_success" -gt "$before_success" ] &&
       [ "$after_btd_success" -gt "$before_btd_success" ] &&
       [ "$after_tool_success" -gt "$before_tool_success" ]; then
        echo "PASS: APFS accepted restored private buffers for both bluetoothd and BlueTool."
    else
        echo "INCONCLUSIVE: no complete restored-overlap -> APFS-success event was observed."
        echo "The hooks may be active, but the workload did not prove successful rescue for both target executables."
        inconclusive=1
    fi
fi

if [ "$after_failures" -gt "$before_failures" ]; then
    echo "FAIL: APFS returned an error for at least one prepared private verification buffer."
    fail=1
fi
for key in BlueToolFixupAPFSVerifyPageOverflows BlueToolFixupAPFSVerifyAllocationFailures BlueToolFixupAPFSVerifyCodeSignRestoreFailures; do
    old=$(value_from_snapshot "$key" /tmp/apfsverify-before.$$.txt)
    new=$(value_from_snapshot "$key" /tmp/apfsverify-after.$$.txt)
    if [ "$new" -gt "$old" ]; then
        echo "FAIL: $key increased during the test ($old -> $new)."
        fail=1
    fi
done

# PageRecordUnrecorded tracks the live overflow gauge between identity re-binds
# and may legitimately reset when the tracked file identity changes.
old_unrecorded=$(value_from_snapshot BlueToolFixupAPFSVerifyPageRecordUnrecorded /tmp/apfsverify-before.$$.txt)
new_unrecorded=$(value_from_snapshot BlueToolFixupAPFSVerifyPageRecordUnrecorded /tmp/apfsverify-after.$$.txt)
if [ "$new_unrecorded" -lt "$old_unrecorded" ]; then
    echo "NOTE: PageRecordUnrecorded reset after an identity re-bind ($old_unrecorded -> $new_unrecorded)."
fi

printf '\nLog saved to: %s\n' "$OUT"
if [ "$fail" -ne 0 ]; then
    exit 1
fi
if [ "$inconclusive" -ne 0 ]; then
    exit 4
fi
exit 0
