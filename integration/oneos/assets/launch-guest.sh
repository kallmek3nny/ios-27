#!/system/bin/sh
# OneOS iOS 27 On-Device Darling + launchd_sim Guest Launcher (POSIX /system/bin/sh)
#
# Runs 100% standalone on the phone (zero PC / Python / ADB dependency).
# Invoked by oneos_ios27_switch.sh after mtlvk, dns, syslog, aaudio, display,
# and evdev-hid are online.
#
# Works identically in:
#   - ONEOS_IOS27_EXEC_MODE=oneos-container    (rooted OneOS takeover)
#   - ONEOS_IOS27_EXEC_MODE=android-userspace  (safe non-root org.ios27.host testing)

set -u

STAGE="${ONEOS_STAGE:-/data/local/tmp/oneos}"
IOS27_ROOT="${ONEOS_IOS27_ROOT:-$STAGE/ios27}"
LOG_DIR="${ONEOS_IOS27_LOG_DIR:-$IOS27_ROOT/logs}"
PID_DIR="${ONEOS_IOS27_PID_DIR:-$IOS27_ROOT/run}"
DARLING_DIR="${ONEOS_IOS27_DARLING_DIR:-$IOS27_ROOT/darling}"
DARLING_BIN="${ONEOS_IOS27_DARLING_BIN:-$DARLING_DIR/bin}"
DARLING_TMP="${ONEOS_IOS27_TMP_DIR:-$DARLING_DIR/tmp}"
DEVICE_DIR="${ONEOS_IOS27_DEVICE_DIR:-$IOS27_ROOT/ios27-device-ui}"
RUNTIME_DIR="${ONEOS_IOS27_RUNTIME_DIR:-$IOS27_ROOT/ios27-runtime}"
SESSION_MAX="${ONEOS_RETURN_MAX:-600}"
FPS_HZ="${SIMFB_HZ:-${ONEOS_IOS27_FPS:-60}}"
DSERVER_LOG_LEVEL="${ONEOS_IOS27_DSERVER_LOG_LEVEL:-error}"

CALLER_SIM_ENV="${ONEOS_IOS27_SIM_ENV:-}"
CALLER_BOOTSTRAP="${ONEOS_IOS27_BOOTSTRAP_PLIST:-}"
CALLER_FPS="${ONEOS_IOS27_FPS:-}"
if [ -f "$IOS27_ROOT/session-config.env" ]; then
    # shellcheck disable=SC1090
    . "$IOS27_ROOT/session-config.env"
fi
[ -n "$CALLER_SIM_ENV" ] && ONEOS_IOS27_SIM_ENV="$CALLER_SIM_ENV"
[ -n "$CALLER_BOOTSTRAP" ] && ONEOS_IOS27_BOOTSTRAP_PLIST="$CALLER_BOOTSTRAP"
[ -n "$CALLER_FPS" ] && ONEOS_IOS27_FPS="$CALLER_FPS"
FPS_HZ="${SIMFB_HZ:-${ONEOS_IOS27_FPS:-120}}"

PREFIX="${ONEOS_IOS27_PREFIX:-$DARLING_DIR/pfx-oneos}"
SIM_ENV_HOST="${ONEOS_IOS27_SIM_ENV:-$IOS27_ROOT/sim.env}"
BOOTSTRAP_PLIST="${ONEOS_IOS27_BOOTSTRAP_PLIST:-$IOS27_ROOT/bootstrap.plist}"
LAUNCHD_SIM="$RUNTIME_DIR/sbin/launchd_sim"
DNS_SOCK="${ONEOS_DNS_SOCKET:-$DARLING_TMP/dns-oneos.sock}"
SYSLOG_SOCK="${ONEOS_SYSLOG_SOCKET:-$DARLING_TMP/syslog-oneos.sock}"
DM_HELPER="${ONEOS_IOS27_DM_HELPER:-}"

mkdir -p "$LOG_DIR" "$PID_DIR" "$DARLING_DIR/home" "$DARLING_TMP" "$DEVICE_DIR/data/var/log" "$DEVICE_DIR/data/var/run"

if [ ! -x "$DARLING_BIN/darling" ]; then
    echo "launch-guest: missing $DARLING_BIN/darling" >&2
    exit 1
fi
if [ ! -f "$SIM_ENV_HOST" ] || [ ! -f "$BOOTSTRAP_PLIST" ]; then
    echo "launch-guest: missing staged $SIM_ENV_HOST or $BOOTSTRAP_PLIST (run stage-oneos-ios27.py first)" >&2
    exit 1
fi

# Start with a clean Darling prefix each session (persistent iOS data lives in $DEVICE_DIR/data).
rm -rf "$PREFIX" 2>/dev/null || true
rm -f "$DEVICE_DIR/data/framebuffer.ring" "$DEVICE_DIR/data/framebuffer.bgra" "$DEVICE_DIR/data/orientation" 2>/dev/null || true

USER_NAME=$(id -un 2>/dev/null || echo mobile)
VIEW="/Volumes/SystemRoot"

# Assemble IOS27_INIT_PROGRAM + newline-delimited IOS27_INIT_ARGS matching tools/ios27-boot.py.
INIT_PROG="/usr/libexec/ios27-simhost"
INIT_ARGS="/usr/libexec/ios27-sim-env-exec
${VIEW}${SIM_ENV_HOST}
${VIEW}${LAUNCHD_SIM}
${VIEW}${BOOTSTRAP_PLIST}"

if [ -n "$DM_HELPER" ] && [ -x "$DM_HELPER" ]; then
    INIT_ARGS="${VIEW}${DM_HELPER}
${VIEW}${RUNTIME_DIR}/System/Library/PrivateFrameworks/DataMigration.framework
${INIT_ARGS}"
fi

if [ -S "$DNS_SOCK" ] && [ -x "$DARLING_DIR/libexec/darling/usr/libexec/ios27-guest-network-start" ]; then
    INIT_ARGS="${VIEW}${DNS_SOCK}
${INIT_PROG}
${INIT_ARGS}"
    INIT_PROG="/usr/libexec/ios27-guest-network-start"
fi

if [ -x "$DARLING_DIR/libexec/darling/usr/libexec/ios27-guest-runtime-paths" ]; then
    INIT_ARGS="${INIT_PROG}
${INIT_ARGS}"
    INIT_PROG="/usr/libexec/ios27-guest-runtime-paths"
fi

# Resolve guest startup target (staged by Darling kit).
GUEST_STARTUP="$DARLING_BIN/guest-startup"
[ -x "$GUEST_STARTUP" ] || GUEST_STARTUP="/bin/true"

export DARLING_NONROOT=1
export DPREFIX="$PREFIX"
export HOME="$DARLING_DIR/home"
export TMPDIR="$DARLING_TMP"
export USER="$USER_NAME"
export LOGNAME="$USER_NAME"
export DSERVER_LOG_LEVEL="$DSERVER_LOG_LEVEL"
export DSERVER_INIT="/usr/libexec/ios27-init-runner-v2"
export IOS27_INIT_UID="${ONEOS_IOS27_GUEST_UID:-501}"
export IOS27_INIT_GID="${ONEOS_IOS27_GUEST_GID:-20}"
export IOS27_INIT_PROGRAM="$INIT_PROG"
export IOS27_INIT_ARGS="$INIT_ARGS"
export IOS27_INIT_REPORT="${VIEW}${LOG_DIR}/init-result.json"
export IOS27_INIT_OUTPUT="${VIEW}${LOG_DIR}/init-output.log"
export SIMHOST_BOOTSTRAP_DONE=1
export SIMFB_HZ="$FPS_HZ"
if [ -S "$SYSLOG_SOCK" ]; then
    export IOS_SIMULATOR_SYSLOG_SOCKET="${VIEW}${SYSLOG_SOCK}"
fi

echo "launch-guest: starting darling prefix=$PREFIX init=$INIT_PROG fps=${FPS_HZ}Hz"

"$DARLING_BIN/darling" exec "$GUEST_STARTUP" </dev/null >>"$LOG_DIR/darling-exec.log" 2>&1 &
EXEC_PID=$!

# Wait up to 15s for darlingserver to publish .init.pid
init_pid=""
w=0
while [ "$w" -lt 75 ]; do
    if [ -f "$PREFIX/.init.pid" ]; then
        init_pid=$(tr -dc '0-9' < "$PREFIX/.init.pid" 2>/dev/null || true)
        if [ -n "$init_pid" ] && kill -0 "$init_pid" 2>/dev/null; then
            break
        fi
    fi
    sleep 0.2
    w=$((w + 1))
done

if [ -z "$init_pid" ]; then
    echo "launch-guest: ERROR darlingserver did not create $PREFIX/.init.pid" >&2
    kill -KILL "$EXEC_PID" 2>/dev/null || true
    exit 1
fi

echo "$init_pid" > "$PID_DIR/darlingserver.pid"
echo "launch-guest: darlingserver alive pid=$init_pid"

stop_guest() {
    echo "launch-guest: stopping darlingserver pid=$init_pid"
    kill -TERM "$init_pid" 2>/dev/null || true
    kill -KILL "$EXEC_PID" 2>/dev/null || true
    exit 0
}
trap stop_guest INT TERM

# Keep supervising while darlingserver (.init.pid) stays alive up to SESSION_MAX.
elapsed=0
while [ "$elapsed" -lt "$SESSION_MAX" ]; do
    if ! kill -0 "$init_pid" 2>/dev/null; then
        echo "launch-guest: darlingserver pid=$init_pid exited after ${elapsed}s"
        break
    fi
    sleep 1
    elapsed=$((elapsed + 1))
done

kill -TERM "$init_pid" 2>/dev/null || true
wait "$EXEC_PID" 2>/dev/null || true
exit 0
