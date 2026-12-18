#!/system/bin/sh
# OneOS iOS 27 Guest Preflight (POSIX /system/bin/sh)
#
# Runs before any One UI framework process is stopped (in oneos-container mode)
# or before launching a safe unrooted session (in android-userspace mode).
# Exits 0 on pass, 2 on safety refusal (never modifies host state).

set -u

EXEC_MODE="${ONEOS_IOS27_EXEC_MODE:-oneos-container}"
STAGE="${ONEOS_STAGE:-/data/local/tmp/oneos}"
IOS27_ROOT="${ONEOS_IOS27_ROOT:-$STAGE/ios27}"
MIN_BATT="${ONEOS_IOS27_MIN_BATTERY:-30}"
MAX_TEMP_TENTHS="${ONEOS_IOS27_MAX_TEMP_TENTHS:-460}"

refuse() {
    printf 'IOS27 PREFLIGHT REFUSED: %s\n' "$*" >&2
    exit 2
}

# 1. Execution mode check
case "$EXEC_MODE" in
    oneos-container|android-userspace) ;;
    *) refuse "unknown ONEOS_IOS27_EXEC_MODE=$EXEC_MODE" ;;
esac

# 2. OneOS sacred safety invariants: never allow turning off the way back.
[ "${ONEOS_RETURN_KEYS:-1}" = "1" ] || refuse "ONEOS_RETURN_KEYS must stay 1 (VolUp+VolDown return)"
[ "${ONEOS_RETURN_MAX:-600}" != "0" ] || refuse "ONEOS_RETURN_MAX cannot be 0"
case "${ONEOS_RETURN_MODE:-inplace}" in
    inplace|reboot) ;;
    *) refuse "invalid ONEOS_RETURN_MODE=${ONEOS_RETURN_MODE:-}" ;;
esac
if env | grep -q '^ONEOS_TUNNEL_'; then
    refuse "ONEOS_TUNNEL_* keys are forbidden"
fi

# 3. Hard host-data isolation guard: iOS 27 stage must never point at One UI user/system trees.
case "$IOS27_ROOT" in
    ""|"/"|"/data"|"/data/system"|"/data/system/"*|"/data/user"|"/data/user/0"|"/data/media"|"/data/media/"*|"/apex"|"/apex/"*|"/system"|"/system/"*)
        refuse "unsafe ONEOS_IOS27_ROOT=$IOS27_ROOT (must stay inside isolated stage)"
        ;;
esac
case "$IOS27_ROOT" in
    *".."*) refuse "path traversal not allowed in ONEOS_IOS27_ROOT" ;;
esac

# In oneos-container mode, stage must be under /data/local/tmp/oneos or explicit test root.
if [ "$EXEC_MODE" = "oneos-container" ]; then
    [ "$(id -u 2>/dev/null || echo 1)" = "0" ] || refuse "oneos-container mode requires root (use ONEOS_IOS27_EXEC_MODE=android-userspace for safe non-root testing)"
fi

# 4. Battery & thermal guard (skippable only when sysfs absent, e.g. host CI)
BATT_CAP_FILE="${ONEOS_IOS27_BATT_CAP_FILE:-/sys/class/power_supply/battery/capacity}"
BATT_TEMP_FILE="${ONEOS_IOS27_BATT_TEMP_FILE:-/sys/class/power_supply/battery/temp}"
if [ -r "$BATT_CAP_FILE" ]; then
    cap=$(tr -dc '0-9' < "$BATT_CAP_FILE" 2>/dev/null || true)
    if [ -n "$cap" ] && [ "$cap" -lt "$MIN_BATT" ]; then
        refuse "battery ${cap}% is below safety floor ${MIN_BATT}%"
    fi
fi
if [ -r "$BATT_TEMP_FILE" ]; then
    temp=$(tr -dc '0-9-' < "$BATT_TEMP_FILE" 2>/dev/null || true)
    if [ -n "$temp" ] && [ "$temp" -gt "$MAX_TEMP_TENTHS" ]; then
        refuse "battery temperature ${temp} (0.1C) exceeds limit ${MAX_TEMP_TENTHS}"
    fi
fi

# 5. Required runtime stage directories & binaries
[ -d "$IOS27_ROOT" ] || refuse "missing iOS 27 runtime root: $IOS27_ROOT"
DARLING_DIR="${ONEOS_IOS27_DARLING_DIR:-$IOS27_ROOT/darling}"
DARLING_BIN="${ONEOS_IOS27_DARLING_BIN:-$DARLING_DIR/bin}"
DEVICE_DIR="${ONEOS_IOS27_DEVICE_DIR:-$IOS27_ROOT/ios27-device-ui}"
RUNTIME_DIR="${ONEOS_IOS27_RUNTIME_DIR:-$IOS27_ROOT/ios27-runtime}"

[ -x "$DARLING_BIN/darlingserver" ] || refuse "missing executable: $DARLING_BIN/darlingserver"
if [ ! -x "$DARLING_BIN/mldr" ] && [ ! -x "$DARLING_DIR/libexec/darling/usr/libexec/darling/mldr" ]; then
    refuse "missing executable: mldr (checked $DARLING_BIN and libexec/darling)"
fi
if [ ! -x "$DARLING_BIN/mtlvk" ] && [ ! -x "$DARLING_BIN/android-mtlvk" ]; then
    refuse "missing executable: mtlvk / android-mtlvk under $DARLING_BIN"
fi
[ -d "$DEVICE_DIR/data" ] || refuse "missing iOS 27 device data directory: $DEVICE_DIR/data"
[ -d "$RUNTIME_DIR/System/Library/Caches/com.apple.dyld" ] || refuse "missing iOS 27 dyld shared cache under $RUNTIME_DIR"

# 6. Optional SHA-256 manifest verification when manifest.sha256 is present
MANIFEST="$IOS27_ROOT/manifest.sha256"
if [ -f "$MANIFEST" ]; then
    while IFS= read -r line; do
        case "$line" in ""|"#"*) continue ;; esac
        set -- $line
        want="$1"
        rel="$2"
        [ -n "$want" ] && [ -n "$rel" ] || refuse "malformed manifest line"
        case "$rel" in /*|*".."*) refuse "unsafe manifest path: $rel" ;; esac
        target="$IOS27_ROOT/$rel"
        [ -f "$target" ] || refuse "manifest file missing: $rel"
        got=$(sha256sum "$target" 2>/dev/null | awk '{print $1}')
        [ "$got" = "$want" ] || refuse "checksum mismatch for $rel (expected $want, got ${got:-none})"
    done < "$MANIFEST"
fi

printf 'IOS27 PREFLIGHT OK: mode=%s root=%s\n' "$EXEC_MODE" "$IOS27_ROOT"
exit 0
