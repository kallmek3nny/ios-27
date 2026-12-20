#!/system/bin/sh
# OneOS iOS 27 Guest Session Supervisor (POSIX /system/bin/sh)
#
# Invoked by OneOS's oneos_switch.sh at [5/6] when ONEOS_GUEST_RUNTIME=ios27
# or $STAGE/ios27/active exists (after One UI's zygote/system_server are paused
# and OneOS's VolUp+VolDown return watcher is armed), OR invoked safely on
# unrooted Android with ONEOS_IOS27_EXEC_MODE=android-userspace (zero root).

set -u

STAGE="${ONEOS_STAGE:-/data/local/tmp/oneos}"
IOS27_ROOT="${ONEOS_IOS27_ROOT:-$STAGE/ios27}"
EXEC_MODE="${ONEOS_IOS27_EXEC_MODE:-oneos-container}"
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)

LOG_DIR="${ONEOS_IOS27_LOG_DIR:-$IOS27_ROOT/logs}"
PID_DIR="${ONEOS_IOS27_PID_DIR:-$IOS27_ROOT/run}"
DARLING_DIR="${ONEOS_IOS27_DARLING_DIR:-$IOS27_ROOT/darling}"
DARLING_BIN="${ONEOS_IOS27_DARLING_BIN:-$DARLING_DIR/bin}"
DARLING_LIB="${ONEOS_IOS27_DARLING_LIB:-$DARLING_DIR/lib}"
DARLING_TMP="${ONEOS_IOS27_TMP_DIR:-$DARLING_DIR/tmp}"
DEVICE_DIR="${ONEOS_IOS27_DEVICE_DIR:-$IOS27_ROOT/ios27-device-ui}"
DISPLAY_DEX="${ONEOS_IOS27_DISPLAY_DEX:-$IOS27_ROOT/OneOSIos27Display.dex}"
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

start_softdog_feeder() {
    # Samsung's software watchdog (100 s) was previously fed by One UI's system_server.
    # Mirror OneOS guest_prepare.sh in an isolated setsid session (never an mksh inline
    # subshell, whose SIGTERM can propagate back to the parent process group).
    setsid /system/bin/sh -c '
        echo 0 > /sys/fs/cgroup/cgroup.procs 2>/dev/null || true
        echo -500 > /proc/self/oom_score_adj 2>/dev/null || true
        while true; do
            for wd in /dev/softdog /dev/watchdog; do
                [ -c "$wd" ] && { printf "V" > "$wd"; } 2>/dev/null || true
            done
            if [ -s "$1" ]; then
                while IFS= read -r node; do
                    [ -c "$node" ] && { printf "V" > "$node"; } 2>/dev/null || true
                done < "$1"
            fi
            sleep 15
        done
    ' _ "$STAGE/host_softdog_nodes" </dev/null >/dev/null 2>&1 &
    echo $! > "$PID_DIR/softdog.pid"
    status_note "Started Samsung softdog feeder (pid=$!)"
}

ensure_host_surfaceflinger() {
    # Keep OneOS's zygote-keeper (oneos_switch.sh) from stopping host SurfaceFlinger
    # by publishing its PID in $STAGE/data/oneos_host_sf_frozen, then thaw/start it.
    mkdir -p "$STAGE/data"
    sfp=$(pidof surfaceflinger 2>/dev/null | awk '{print $1}')
    if [ -n "$sfp" ]; then
        printf '%s\n' "$sfp" > "$STAGE/data/oneos_host_sf_frozen"
        kill -CONT "$sfp" 2>/dev/null || true
        status_note "Resumed host surfaceflinger (pid=$sfp) for iOS 27 BLAST display"
    else
        printf 'ios27\n' > "$STAGE/data/oneos_host_sf_frozen"
        setprop ctl.start surfaceflinger 2>/dev/null || true
        i=0
        while [ "$i" -lt 25 ]; do
            sfp=$(pidof surfaceflinger 2>/dev/null | awk '{print $1}')
            [ -n "$sfp" ] && break
            sleep 0.2
            i=$((i + 1))
        done
        if [ -n "$sfp" ]; then
            printf '%s\n' "$sfp" > "$STAGE/data/oneos_host_sf_frozen"
            status_note "Started host surfaceflinger (pid=$sfp) for iOS 27 BLAST display"
        fi
    fi
}

cleanup_and_return() {
    trap '' INT TERM
    status_note "Stopping iOS 27 guest session..."
    rm -f "$IOS27_ROOT/return_requested" 2>/dev/null || true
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

# 0. In rooted OneOS container mode, keep Samsung's softdog fed & host SurfaceFlinger live.
if [ "$EXEC_MODE" = "oneos-container" ]; then
    start_softdog_feeder
    ensure_host_surfaceflinger
fi

# 1. Start Android Vulkan Metal backend (mtlvk / android-mtlvk)
MTLVK_BIN="$DARLING_BIN/mtlvk"
[ -x "$MTLVK_BIN" ] || MTLVK_BIN="$DARLING_BIN/android-mtlvk"
MTLVK_SOCK="$DARLING_TMP/mtlvk-oneos.sock"
rm -f "$MTLVK_SOCK"
HOME="$DARLING_DIR/home" \
TMPDIR="$DARLING_TMP" \
XDG_CACHE_HOME="$DARLING_TMP/mtlvk-cache" \
MTLVK_IDLE_EXIT=0 \
MTLVK_VRAM_TARGETS=1 \
MTLVK_TIMING="${ONEOS_MTLVK_TIMING:-}" \
LD_LIBRARY_PATH="$DARLING_LIB" \
    "$MTLVK_BIN" "$MTLVK_SOCK" </dev/null >"$LOG_DIR/mtlvk.log" 2>&1 &
echo $! > "$PID_DIR/mtlvk.pid"
status_note "Started $(basename "$MTLVK_BIN") (pid=$!)"

# Wait up to 10s for mtlvk socket
w=0
while [ ! -S "$MTLVK_SOCK" ] && [ "$w" -lt 50 ]; do
    sleep 0.2
    w=$((w + 1))
done
[ -S "$MTLVK_SOCK" ] || { status_note "ERROR: mtlvk socket did not appear"; cleanup_and_return; exit 1; }

# 2. Start optional DNS, syslog, and low-latency AAudio bridges if staged
if [ -x "$DARLING_BIN/android-simulator-dns" ]; then
    DNS_SOCK="$DARLING_TMP/dns-oneos.sock"
    rm -f "$DNS_SOCK"
    # android-simulator-dns exits on stdin EOF; hold stdin open via a tracked sleeper
    # inside a fully detached subshell so parent stdout/stderr pipes never hang on exit.
    (
        /system/bin/sh -c 'echo $$ > "$1"; exec sleep "$2"' _ "$PID_DIR/dns-keep.pid" "$((SESSION_MAX + 60))" | \
            IOS27_DNS_SERVERS="${IOS27_DNS_SERVERS:-1.1.1.1,8.8.8.8}" \
            "$DARLING_BIN/android-simulator-dns" "$DNS_SOCK" >"$LOG_DIR/dns.log" 2>&1
    ) </dev/null >/dev/null 2>&1 &
    echo $! > "$PID_DIR/dns.pid"
    w=0
    while [ ! -S "$DNS_SOCK" ] && [ "$w" -lt 25 ]; do
        sleep 0.2
        w=$((w + 1))
    done
    status_note "Started android-simulator-dns (pid=$(cat "$PID_DIR/dns.pid"), sock=$DNS_SOCK)"
fi

if [ -x "$DARLING_BIN/android-simulator-syslog" ]; then
    SYSLOG_SOCK="$DARLING_TMP/syslog-oneos.sock"
    rm -f "$SYSLOG_SOCK"
    "$DARLING_BIN/android-simulator-syslog" "$SYSLOG_SOCK" </dev/null >"$LOG_DIR/syslog.log" 2>&1 &
    echo $! > "$PID_DIR/syslog.pid"
    w=0
    while [ ! -S "$SYSLOG_SOCK" ] && [ "$w" -lt 25 ]; do
        sleep 0.2
        w=$((w + 1))
    done
    status_note "Started android-simulator-syslog (pid=$(cat "$PID_DIR/syslog.pid"), sock=$SYSLOG_SOCK)"
fi

AUDIO_BRIDGE="$DARLING_BIN/ios27-aaudio-bridge"
[ -x "$AUDIO_BRIDGE" ] || AUDIO_BRIDGE="$IOS27_ROOT/ios27-aaudio-bridge"
if [ -x "$AUDIO_BRIDGE" ]; then
    AUDIO_SOCK="$DARLING_TMP/audio-oneos.sock"
    rm -f "$AUDIO_SOCK"
    "$AUDIO_BRIDGE" --socket "$AUDIO_SOCK" </dev/null >"$LOG_DIR/aaudio.log" 2>&1 &
    echo $! > "$PID_DIR/aaudio.pid"
    w=0
    while [ ! -S "$AUDIO_SOCK" ] && [ "$w" -lt 25 ]; do
        sleep 0.2
        w=$((w + 1))
    done
    status_note "Started ios27-aaudio-bridge (pid=$(cat "$PID_DIR/aaudio.pid"), sock=$AUDIO_SOCK)"
fi

# 3. Start fullscreen SurfaceFlinger BLAST presenter + hardware evdev HID bridge in container mode
NEON_BLIT_LIB="${ONEOS_IOS27_NEON_LIB:-$IOS27_ROOT/libios27_neon_blit.so}"
if [ "$EXEC_MODE" = "oneos-container" ] && [ -f "$DISPLAY_DEX" ]; then
    rm -f "$PID_DIR/display.stop" "$PID_DIR/display.ready"
    (
        echo 0 > /sys/fs/cgroup/cgroup.procs 2>/dev/null || true
        echo -500 > /proc/self/oom_score_adj 2>/dev/null || true
        exec env CLASSPATH="$DISPLAY_DEX" ONEOS_IOS27_NEON_LIB="$NEON_BLIT_LIB" app_process64 /system/bin \
            org.ios27.oneosdisplay.OneOSIos27Display \
            "$DEVICE_DIR/data" "$PID_DIR/display.stop" "$PID_DIR/display.ready" "$FPS_HZ" "$NEON_BLIT_LIB"
    ) </dev/null >"$LOG_DIR/display.log" 2>&1 &
    echo $! > "$PID_DIR/display.pid"
    status_note "Started OneOSIos27Display BLAST presenter (pid=$!, ${FPS_HZ}Hz, neon=$([ -f "$NEON_BLIT_LIB" ] && echo on || echo java))"
fi

EVDEV_HID="$DARLING_BIN/ios27-evdev-hid"
[ -x "$EVDEV_HID" ] || EVDEV_HID="$IOS27_ROOT/ios27-evdev-hid"
if [ "$EXEC_MODE" = "oneos-container" ] && [ -x "$EVDEV_HID" ]; then
    "$EVDEV_HID" \
        --simhid "$DEVICE_DIR/data/simhid.sock" \
        --return-file "$RETURN_REQ" >"$LOG_DIR/evdev-hid.log" 2>&1 &
    echo $! > "$PID_DIR/evdev-hid.pid"
    status_note "Started ios27-evdev-hid hardware input + VolUp+VolDown bridge (pid=$!)"
fi

# 4. Launch Darling server & iOS 27 launchd_sim container
rm -f "$DEVICE_DIR/data/framebuffer.ring" "$DEVICE_DIR/data/framebuffer.bgra" "$DEVICE_DIR/data/orientation" 2>/dev/null || true
status_note "Launching darlingserver + iOS 27 SpringBoard (fps=${FPS_HZ}Hz, mode=$EXEC_MODE)"
LAUNCH_GUEST="$IOS27_ROOT/launch-guest.sh"
[ -x "$LAUNCH_GUEST" ] || LAUNCH_GUEST="$SCRIPT_DIR/launch-guest.sh"
if [ -x "$LAUNCH_GUEST" ]; then
    ONEOS_STAGE="$STAGE" \
    ONEOS_IOS27_ROOT="$IOS27_ROOT" \
    ONEOS_IOS27_LOG_DIR="$LOG_DIR" \
    ONEOS_IOS27_PID_DIR="$PID_DIR" \
    ONEOS_IOS27_DARLING_DIR="$DARLING_DIR" \
    ONEOS_IOS27_DARLING_BIN="$DARLING_BIN" \
    ONEOS_IOS27_TMP_DIR="$DARLING_TMP" \
    ONEOS_IOS27_DEVICE_DIR="$DEVICE_DIR" \
    ONEOS_IOS27_RUNTIME_DIR="${ONEOS_IOS27_RUNTIME_DIR:-$IOS27_ROOT/ios27-runtime}" \
    ONEOS_RETURN_MAX="$SESSION_MAX" \
    SIMFB_HZ="${ONEOS_IOS27_SIMFB_HZ:-$FPS_HZ}" \
    ONEOS_MTLVK_SOCKET="$MTLVK_SOCK" \
    ONEOS_DNS_SOCKET="${DNS_SOCK:-}" \
    ONEOS_SYSLOG_SOCKET="${SYSLOG_SOCK:-}" \
    ONEOS_AUDIO_SOCKET="${AUDIO_SOCK:-}" \
    LD_LIBRARY_PATH="$DARLING_LIB" \
        /system/bin/sh "$LAUNCH_GUEST" </dev/null >"$LOG_DIR/guest.log" 2>&1 &
    echo $! > "$PID_DIR/launchd.pid"
fi

# Signal OneOS's zygote keeper to enter low-CPU polling mode once display is up.
[ "$EXEC_MODE" = "oneos-container" ] && : > "$STAGE/guest_boot_done" 2>/dev/null || true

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
