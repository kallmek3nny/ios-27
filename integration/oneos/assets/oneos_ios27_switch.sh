#!/system/bin/sh
# OneOS iOS 27 Guest Session Supervisor (POSIX /system/bin/sh)
#
# Invoked by OneOS's oneos_switch.sh at [5/6] when ONEOS_GUEST_RUNTIME=ios27
# (after One UI's zygote/system_server are paused and OneOS's VolUp+VolDown
# return watcher is armed), OR invoked safely on unrooted Android with
# ONEOS_IOS27_EXEC_MODE=android-userspace (zero root, zero One UI pause).

set -u

STAGE="${ONEOS_STAGE:-/data/local/tmp/oneos}"
IOS27_ROOT="${ONEOS_IOS27_ROOT:-$STAGE/ios27}"
EXEC_MODE="${ONEOS_IOS27_EXEC_MODE:-oneos-container}"
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)

LOG_DIR="${ONEOS_IOS27_LOG_DIR:-$IOS27_ROOT/logs}"
PID_DIR="${ONEOS_IOS27_PID_DIR:-$IOS27_ROOT/run}"
DARLING_BIN="${ONEOS_IOS27_DARLING_BIN:-$IOS27_ROOT/darling/bin}"
DARLING_LIB="${ONEOS_IOS27_DARLING_LIB:-$IOS27_ROOT/darling/lib}"
DARLING_TMP="${ONEOS_IOS27_TMP_DIR:-$IOS27_ROOT/darling/tmp}"
DEVICE_DIR="${ONEOS_IOS27_DEVICE_DIR:-$IOS27_ROOT/ios27-device-ui}"
RETURN_REQ="${ONEOS_GUEST_RETURN_REQ:-$STAGE/return_requested}"
SESSION_MAX="${ONEOS_RETURN_MAX:-600}"
FPS_HZ="${ONEOS_IOS27_FPS:-60}"

mkdir -p "$LOG_DIR" "$PID_DIR" "$DARLING_TMP/mtlvk-cache"

# Run preflight first; refuse cleanly before starting any daemon.
/system/bin/sh "$SCRIPT_DIR/oneos_ios27_preflight.sh" || exit 2

status_note() {
    printf '[%s] %s\n' "$(date '+%H:%M:%S' 2>/dev/null || echo 00:00:00)" "$*" >> "$LOG_DIR/boot-status.log"
    printf 'oneos-ios27: %s\n' "$*"
}

cleanup_and_return() {
    status_note "Stopping iOS 27 guest session..."
    /system/bin/sh "$SCRIPT_DIR/oneos_ios27_return.sh"
    if [ "$EXEC_MODE" = "oneos-container" ] && [ -x "$STAGE/return_to_oneui.sh" ]; then
        status_note "Handing control back to OneOS return_to_oneui.sh"
        exec /system/bin/sh "$STAGE/return_to_oneui.sh"
    fi
}

trap 'cleanup_and_return; exit 0' INT TERM

if [ "${ONEOS_PREPARE_ONLY:-0}" = "1" ]; then
    status_note "ONEOS_PREPARE_ONLY=1: dry-run verified for mode=$EXEC_MODE (no daemons launched)"
    exit 0
fi

# 1. Start Android Vulkan Metal backend (mtlvk / android-mtlvk)
MTLVK_BIN="$DARLING_BIN/mtlvk"
[ -x "$MTLVK_BIN" ] || MTLVK_BIN="$DARLING_BIN/android-mtlvk"
MTLVK_SOCK="$DARLING_TMP/mtlvk-oneos.sock"
rm -f "$MTLVK_SOCK"
HOME="$IOS27_ROOT/darling/home" \
TMPDIR="$DARLING_TMP" \
XDG_CACHE_HOME="$DARLING_TMP/mtlvk-cache" \
MTLVK_IDLE_EXIT=0 \
MTLVK_VRAM_TARGETS=1 \
LD_LIBRARY_PATH="$DARLING_LIB" \
    "$MTLVK_BIN" "$MTLVK_SOCK" >"$LOG_DIR/mtlvk.log" 2>&1 &
echo $! > "$PID_DIR/mtlvk.pid"
status_note "Started $(basename "$MTLVK_BIN") (pid=$!)"

# Wait up to 10s for mtlvk socket
w=0
while [ ! -S "$MTLVK_SOCK" ] && [ "$w" -lt 50 ]; do
    sleep 0.2
    w=$((w + 1))
done
[ -S "$MTLVK_SOCK" ] || { status_note "ERROR: mtlvk socket did not appear"; cleanup_and_return; exit 1; }

# 2. Start optional DNS and syslog bridges if staged
if [ -x "$DARLING_BIN/android-simulator-dns" ]; then
    DNS_SOCK="$DARLING_TMP/dns-oneos.sock"
    rm -f "$DNS_SOCK"
    "$DARLING_BIN/android-simulator-dns" "$DNS_SOCK" >"$LOG_DIR/dns.log" 2>&1 &
    echo $! > "$PID_DIR/dns.pid"
    status_note "Started android-simulator-dns (pid=$!)"
fi

if [ -x "$DARLING_BIN/android-simulator-syslog" ]; then
    SYSLOG_SOCK="$DARLING_TMP/syslog-oneos.sock"
    rm -f "$SYSLOG_SOCK"
    "$DARLING_BIN/android-simulator-syslog" "$SYSLOG_SOCK" >"$LOG_DIR/syslog.log" 2>&1 &
    echo $! > "$PID_DIR/syslog.pid"
    status_note "Started android-simulator-syslog (pid=$!)"
fi

# 3. Start hardware evdev -> simhid.sock bridge in rooted OneOS container mode
if [ "$EXEC_MODE" = "oneos-container" ] && [ -x "$DARLING_BIN/ios27-evdev-hid" ]; then
    "$DARLING_BIN/ios27-evdev-hid" \
        --simhid "$DEVICE_DIR/data/simhid.sock" \
        --return-file "$RETURN_REQ" >"$LOG_DIR/evdev-hid.log" 2>&1 &
    echo $! > "$PID_DIR/evdev-hid.pid"
    status_note "Started ios27-evdev-hid hardware input + VolUp+VolDown bridge (pid=$!)"
fi

# 4. Launch Darling server & iOS 27 launchd_sim container
status_note "Ready to launch darlingserver + iOS 27 SpringBoard (fps=${FPS_HZ}Hz, mode=$EXEC_MODE)"
if [ -x "$IOS27_ROOT/launch-guest.sh" ]; then
    SIMFB_HZ="$FPS_HZ" \
    ONEOS_MTLVK_SOCKET="$MTLVK_SOCK" \
    LD_LIBRARY_PATH="$DARLING_LIB" \
        /system/bin/sh "$IOS27_ROOT/launch-guest.sh" >"$LOG_DIR/guest.log" 2>&1 &
    echo $! > "$PID_DIR/launchd.pid"
fi

# 5. Supervise until VolUp+VolDown return request, session timeout, or guest exit
elapsed=0
while [ "$elapsed" -lt "$SESSION_MAX" ]; do
    if [ -f "$RETURN_REQ" ]; then
        status_note "Return requested ($RETURN_REQ)"
        break
    fi
    if [ -f "$PID_DIR/mtlvk.pid" ]; then
        mpid=$(cat "$PID_DIR/mtlvk.pid" 2>/dev/null || true)
        if [ -n "$mpid" ] && ! kill -0 "$mpid" 2>/dev/null; then
            status_note "mtlvk exited unexpectedly; returning cleanly"
            break
        fi
    fi
    sleep 1
    elapsed=$((elapsed + 1))
done

cleanup_and_return
exit 0
