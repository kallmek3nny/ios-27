#!/system/bin/sh
# OneOS iOS 27 Guest Return / Idempotent Teardown (POSIX /system/bin/sh)
#
# Stops all iOS 27 guest processes (OneOSIos27Display, ios27-evdev-hid,
# darlingserver, mldr, mtlvk/android-mtlvk, dns, syslog, softdog feeder)
# cleanly and removes transient sockets without touching One UI data or mounts.

set -u

STAGE="${ONEOS_STAGE:-/data/local/tmp/oneos}"
IOS27_ROOT="${ONEOS_IOS27_ROOT:-$STAGE/ios27}"
PID_DIR="${ONEOS_IOS27_PID_DIR:-$IOS27_ROOT/run}"

kill_pid_file() {
    pf="$1"
    [ -f "$pf" ] || return 0
    pid=$(tr -dc '0-9' < "$pf" 2>/dev/null || true)
    rm -f "$pf"
    [ -n "$pid" ] || return 0
    [ "$pid" = "$$" ] && return 0
    kill -TERM "$pid" 2>/dev/null || true
    i=0
    while [ "$i" -lt 10 ]; do
        kill -0 "$pid" 2>/dev/null || return 0
        sleep 0.2
        i=$((i + 1))
    done
    kill -KILL "$pid" 2>/dev/null || true
}

# Signal OneOSIos27Display first so it removes its SurfaceControl BLAST layer cleanly.
if [ -d "$PID_DIR" ]; then
    : > "$PID_DIR/display.stop" 2>/dev/null || true
    sleep 0.2
fi

# Stop in reverse dependency order so display, audio, Metal, DNS, and syslog drain cleanly.
for svc in display evdev-hid launchd darlingserver aaudio mtlvk dns-keep dns syslog softdog; do
    kill_pid_file "$PID_DIR/$svc.pid"
done
rm -f "$PID_DIR/display.stop" "$PID_DIR/display.ready" 2>/dev/null || true

# Release OneOS's host SurfaceFlinger marker so return_to_oneui.sh restores One UI cleanly.
rm -f "$STAGE/data/oneos_host_sf_frozen" 2>/dev/null || true

# Sweep any surviving Darling guest workers (mldr renames comm via prctl(PR_SET_NAME),
# so match readlink /proc/$pid/exe against $DARLING_DIR/* and $IOS27_ROOT/* as well as prefix).
DARLING_DIR="${ONEOS_IOS27_DARLING_DIR:-$IOS27_ROOT/darling}"
DARLING_REAL=$(CDPATH= cd -- "$DARLING_DIR" 2>/dev/null && pwd -P || echo "$DARLING_DIR")
IOS27_REAL=$(CDPATH= cd -- "$IOS27_ROOT" 2>/dev/null && pwd -P || echo "$IOS27_ROOT")
PREFIX="${ONEOS_IOS27_PREFIX:-$DARLING_DIR/pfx-oneos}"
PREFIX_NAME=$(basename "$PREFIX")
me=$$
for pid in $(ps -u "$(id -u)" -o PID 2>/dev/null || true); do
    case "$pid" in ''|*[!0-9]*) continue ;; esac
    [ "$pid" = "$me" ] && continue
    item="/proc/$pid"
    [ -d "$item" ] || continue
    exe=$(readlink "$item/exe" 2>/dev/null) || exe=""
    cwd=$(readlink "$item/cwd" 2>/dev/null) || cwd=""
    matched=0
    case "$exe" in
        "$DARLING_DIR"/*|"$DARLING_REAL"/*|"$IOS27_ROOT"/*|"$IOS27_REAL"/*) matched=1 ;;
    esac
    if [ "$matched" = 0 ]; then
        if [ "$cwd" = "$PREFIX" ] || \
           ( [ -r "$item/environ" ] && tr '\000' '\n' < "$item/environ" 2>/dev/null | grep -qF "$PREFIX_NAME" ) || \
           ( [ -d "$item/fd" ] && ls -l "$item/fd" 2>/dev/null | grep -qF "$PREFIX_NAME" ); then
            matched=1
        fi
    fi
    [ "$matched" = 1 ] && kill -KILL "$pid" 2>/dev/null || true
done

# Fallback sweep by binary name (only in container mode or when explicitly requested).
if [ "${ONEOS_IOS27_SWEEP_BY_NAME:-1}" = "1" ]; then
    for name in ios27-evdev-hid ios27-aaudio-bridge mldr darlingserver android-mtlvk mtlvk android-simulator-dns android-simulator-syslog; do
        for pid in $(pidof "$name" 2>/dev/null || true); do
            [ "$pid" = "$me" ] && continue
            kill -KILL "$pid" 2>/dev/null || true
        done
    done
fi

# Remove transient UNIX domain sockets & session prefix inside the isolated stage only.
TMP_DIR="${ONEOS_IOS27_TMP_DIR:-$IOS27_ROOT/darling/tmp}"
if [ -d "$TMP_DIR" ]; then
    rm -f "$TMP_DIR"/mtlvk-*.sock "$TMP_DIR"/dns-*.sock "$TMP_DIR"/syslog-*.sock "$TMP_DIR"/audio-*.sock 2>/dev/null || true
fi
rm -rf "$PREFIX" 2>/dev/null || true
DATA_DIR="${ONEOS_IOS27_DEVICE_DIR:-$IOS27_ROOT/ios27-device-ui}/data"
if [ -d "$DATA_DIR" ]; then
    rm -f "$DATA_DIR/simhid.sock" "$DATA_DIR/textinput.sock" "$DATA_DIR/framebuffer.ring" 2>/dev/null || true
fi

printf 'IOS27 RETURN CLEAN: root=%s\n' "$IOS27_ROOT"
exit 0
