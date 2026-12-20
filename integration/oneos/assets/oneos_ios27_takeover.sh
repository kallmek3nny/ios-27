#!/system/bin/sh
# OneOS iOS 27 D2-Safe Standalone Fullscreen Takeover (POSIX /system/bin/sh)
#
# Designed specifically for DirtyFrag ephemeral soft-root on Samsung Galaxy S25+
# (and any rooted OneOS phone) with ZERO brick vectors:
#   - ZERO persist.* property writes (never calls resetprop -p)
#   - ZERO /data, /system, /vendor, or /apex bind mounts
#   - ZERO touches to vold, gatekeeper, weaver, keystore2, or installd
#   - VolUp + VolDown held 3 seconds ALWAYS returns cleanly to One UI in-place
#   - Hard reboot ALWAYS drops ephemeral root and boots 100% untouched One UI
#
# Runs host hardware services (softdog, OneOSIos27Display NEON HWC, ios27-evdev-hid)
# as root while dropping Darling/mtlvk/AAudio/SpringBoard to org.ios27.host's
# unprivileged UID so Darling stays in proven LAUNCHER_MODE_NONROOT (zero namespaces).

set -u

STAGE="${ONEOS_STAGE:-/data/local/tmp/oneos}"
RUN_DIR="$STAGE/ios27-takeover"
IOS27_PKG="${ONEOS_IOS27_PACKAGE:-org.ios27.host}"
IOS27_BASE="/data/user/0/$IOS27_PKG/files"
IOS27_STAGE="${ONEOS_IOS27_ROOT:-$IOS27_BASE/oneos-ios27-stage}"
DARLING_DIR="${ONEOS_IOS27_DARLING_DIR:-$IOS27_BASE/darling}"
DEVICE_DIR="${ONEOS_IOS27_DEVICE_DIR:-$IOS27_BASE/ios27-device-ui}"
RUNTIME_DIR="${ONEOS_IOS27_RUNTIME_DIR:-$IOS27_BASE/ios27-runtime}"
FPS_HZ="${ONEOS_IOS27_FPS:-60}"
SESSION_MAX="${ONEOS_RETURN_MAX:-600}"
MIN_BATT="${ONEOS_IOS27_MIN_BATTERY:-30}"
MAX_TEMP_TENTHS="${ONEOS_IOS27_MAX_TEMP_TENTHS:-460}"
TMPFS_FB_DIR="/tmp/ios27-fb"
SIM_TMPFS_ENV="$IOS27_STAGE/sim-oneos-tmpfs.env"
SF_PINNED_IDS=""

refuse() {
    printf 'IOS27 TAKEOVER REFUSED: %s\n' "$*" >&2
    exit 2
}

log_msg() {
    mkdir -p "$RUN_DIR" 2>/dev/null || true
    printf '[%s] %s\n' "$(date '+%H:%M:%S' 2>/dev/null || echo 00:00:00)" "$*" >> "$RUN_DIR/takeover.log"
    printf 'oneos-ios27-takeover: %s\n' "$*"
}

# --- 1. READ-ONLY PREFLIGHT (zero host changes before every check passes) ---
[ "$(id -u 2>/dev/null || echo 1)" = "0" ] || refuse "must run as root (run DirtyFrag first)"
[ "${ONEOS_RETURN_KEYS:-1}" = "1" ] || refuse "ONEOS_RETURN_KEYS must stay 1 (VolUp+VolDown escape lock)"
case "$SESSION_MAX" in ''|*[!0-9]*) refuse "invalid ONEOS_RETURN_MAX=$SESSION_MAX" ;; esac
[ "$SESSION_MAX" -ge 300 ] && [ "$SESSION_MAX" -le 900 ] || refuse "ONEOS_RETURN_MAX=$SESSION_MAX must be 300..900"
if env | grep -q '^ONEOS_TUNNEL_'; then
    refuse "ONEOS_TUNNEL_* keys are forbidden"
fi

# Battery & thermal gate
if [ -r /sys/class/power_supply/battery/capacity ]; then
    cap=$(tr -dc '0-9' < /sys/class/power_supply/battery/capacity 2>/dev/null || true)
    if [ -n "$cap" ] && [ "$cap" -lt "$MIN_BATT" ]; then
        refuse "battery ${cap}% below ${MIN_BATT}% safety floor"
    fi
fi
if [ -r /sys/class/power_supply/battery/temp ]; then
    temp=$(tr -dc '0-9-' < /sys/class/power_supply/battery/temp 2>/dev/null || true)
    if [ -n "$temp" ] && [ "$temp" -gt "$MAX_TEMP_TENTHS" ]; then
        refuse "battery temp ${temp} (0.1C) exceeds ${MAX_TEMP_TENTHS}"
    fi
fi

# Resolve org.ios27.host UID and validate staged files & SHA-256 manifest
[ -d "$IOS27_STAGE" ] || refuse "missing staged iOS 27 runtime at $IOS27_STAGE"
IOS27_UID=$(stat -c '%u' "/data/user/0/$IOS27_PKG" 2>/dev/null || true)
case "$IOS27_UID" in ''|0|*[!0-9]*) refuse "invalid unprivileged UID ($IOS27_UID) for $IOS27_PKG" ;; esac

DISPLAY_DEX="$IOS27_STAGE/OneOSIos27Display.dex"
NEON_LIB="$IOS27_STAGE/libios27_neon_blit.so"
EVDEV_HID="$IOS27_STAGE/ios27-evdev-hid"
[ -f "$DISPLAY_DEX" ] || refuse "missing $DISPLAY_DEX"
[ -x "$EVDEV_HID" ] || refuse "missing executable $EVDEV_HID"
[ -x "$IOS27_STAGE/oneos_ios27_preflight.sh" ] || refuse "missing $IOS27_STAGE/oneos_ios27_preflight.sh"
[ -x "$IOS27_STAGE/oneos_ios27_switch.sh" ] || refuse "missing $IOS27_STAGE/oneos_ios27_switch.sh"

# Run the iOS 27 stage preflight (checks binaries, dyld cache, and full manifest.sha256)
ONEOS_IOS27_EXEC_MODE=android-userspace \
ONEOS_STAGE="$IOS27_STAGE" \
ONEOS_IOS27_ROOT="$IOS27_STAGE" \
ONEOS_IOS27_DARLING_DIR="$DARLING_DIR" \
ONEOS_IOS27_DEVICE_DIR="$DEVICE_DIR" \
ONEOS_IOS27_RUNTIME_DIR="$RUNTIME_DIR" \
    /system/bin/sh "$IOS27_STAGE/oneos_ios27_preflight.sh" || exit 2

SU_BIN=$(command -v su 2>/dev/null || echo /system/bin/su)
[ -x "$SU_BIN" ] || refuse "missing su binary for unprivileged UID drop"

if [ "${ONEOS_PREPARE_ONLY:-0}" = "1" ]; then
    log_msg "IOS27 TAKEOVER DRY-RUN OK (uid=$IOS27_UID fps=${FPS_HZ}Hz max=${SESSION_MAX}s neon=$([ -f "$NEON_LIB" ] && echo on || echo java))"
    exit 0
fi

# --- 2. DETACH FROM APP CGROUP & PROTECT SUPERVISOR FROM OOM ---
mkdir -p "$RUN_DIR"
chown 0:0 "$RUN_DIR" 2>/dev/null || true
chmod 700 "$RUN_DIR" 2>/dev/null || true
echo $$ > /sys/fs/cgroup/cgroup.procs 2>/dev/null || true
echo -1000 > /proc/$$/oom_score_adj 2>/dev/null || true

RETURN_REQ="$RUN_DIR/return_requested"
GUEST_RETURN_REQ="$IOS27_STAGE/return_requested"
rm -f "$RETURN_REQ" "$GUEST_RETURN_REQ" "$RUN_DIR/display.stop" "$RUN_DIR/display.ready"

# Snapshot volatile host settings (restored in-place on return; zero persist.* touched)
ORIG_SELINUX=$(getenforce 2>/dev/null || echo Enforcing)
ORIG_CPUMAX=$(cat /sys/devices/system/cpu/cpufreq_limit/cpufreq_max_limit 2>/dev/null || echo "")
ORIG_CPUMIN=$(cat /sys/devices/system/cpu/cpufreq_limit/cpufreq_min_limit 2>/dev/null || echo "")
ORIG_P0_MAX=$(cat /sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq 2>/dev/null || echo "")
ORIG_P0_MIN=$(cat /sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq 2>/dev/null || echo "")
ORIG_P6_MAX=$(cat /sys/devices/system/cpu/cpufreq/policy6/scaling_max_freq 2>/dev/null || echo "")
ORIG_P6_MIN=$(cat /sys/devices/system/cpu/cpufreq/policy6/scaling_min_freq 2>/dev/null || echo "")
ORIG_GPUMAX=$(cat /sys/class/kgsl/kgsl-3d0/devfreq/max_freq 2>/dev/null || echo "")
ORIG_GPUMIN=$(cat /sys/class/kgsl/kgsl-3d0/devfreq/min_freq 2>/dev/null || echo "")
ORIG_IB=$(cat /sys/class/input_booster/enable_event 2>/dev/null || echo "")
HAD_PERFSERVER=0
[ "$(getprop init.svc.perfsdkserver 2>/dev/null)" = "running" ] && HAD_PERFSERVER=1
HAD_ZYGOTE2=0
[ -n "$(getprop init.svc.zygote_secondary 2>/dev/null)" ] && HAD_ZYGOTE2=1

apply_perf_profile() {
    mode="$1"
    if [ "$mode" = "full" ]; then
        [ -w /sys/devices/system/cpu/cpufreq_limit/cpufreq_max_limit ] && echo -1 > /sys/devices/system/cpu/cpufreq_limit/cpufreq_max_limit 2>/dev/null || true
        [ -w /sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq ] && echo 3532800 > /sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq 2>/dev/null || true
        [ -w /sys/devices/system/cpu/cpufreq/policy6/scaling_max_freq ] && echo 4473600 > /sys/devices/system/cpu/cpufreq/policy6/scaling_max_freq 2>/dev/null || true
        # Raise CPU min_freq floor while One UI TouchBoost/PowerHAL is paused so WALT never idles down to 384 MHz mid-swipe.
        [ -w /sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq ] && echo 1555200 > /sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq 2>/dev/null || true
        [ -w /sys/devices/system/cpu/cpufreq/policy6/scaling_min_freq ] && echo 1804800 > /sys/devices/system/cpu/cpufreq/policy6/scaling_min_freq 2>/dev/null || true
        [ -w /sys/class/kgsl/kgsl-3d0/devfreq/max_freq ] && echo 1200000000 > /sys/class/kgsl/kgsl-3d0/devfreq/max_freq 2>/dev/null || true
        # Keep GPU min_freq dynamic (160 MHz) so Adreno 830 stays cool at idle and boosts cleanly to 1.20 GHz on load.
        [ -w /sys/class/kgsl/kgsl-3d0/devfreq/min_freq ] && echo 160000000 > /sys/class/kgsl/kgsl-3d0/devfreq/min_freq 2>/dev/null || true
        [ -w /sys/class/input_booster/enable_event ] && echo 1 > /sys/class/input_booster/enable_event 2>/dev/null || true
    elif [ "$mode" = "balanced" ]; then
        # Thermal step-down >=44.0C: restore idle min_freq while keeping 3.07 GHz burst (~2x faster than Samsung's 1.68 GHz cap).
        [ -n "$ORIG_P0_MIN" ] && [ -w /sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq ] && echo "$ORIG_P0_MIN" > /sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq 2>/dev/null || true
        [ -n "$ORIG_P6_MIN" ] && [ -w /sys/devices/system/cpu/cpufreq/policy6/scaling_min_freq ] && echo "$ORIG_P6_MIN" > /sys/devices/system/cpu/cpufreq/policy6/scaling_min_freq 2>/dev/null || true
        [ -w /sys/devices/system/cpu/cpufreq_limit/cpufreq_max_limit ] && echo 3072000 > /sys/devices/system/cpu/cpufreq_limit/cpufreq_max_limit 2>/dev/null || true
        [ -w /sys/class/kgsl/kgsl-3d0/devfreq/min_freq ] && echo 160000000 > /sys/class/kgsl/kgsl-3d0/devfreq/min_freq 2>/dev/null || true
        [ -w /sys/class/kgsl/kgsl-3d0/devfreq/max_freq ] && echo 900000000 > /sys/class/kgsl/kgsl-3d0/devfreq/max_freq 2>/dev/null || true
    fi
}

# Snapshot active Wi-Fi / cellular default route & DNS BEFORE stopping system_server
# (mirrors OneOS guest_prepare.sh table 4242 + priority 14999 so web pages & UDP DNS stay online).
NET_IFACE=""
NET_GW4=""
NET_SUB4=""
NET_GW6=""
IOS27_DNS_SERVERS=""
snapshot_host_network() {
    for tbl in wlan0 rmnet_data0 rmnet_data1 rmnet_data2; do
        line=$(ip route show table "$tbl" 2>/dev/null | awk '$1=="default"{print; exit}')
        if [ -n "$line" ]; then
            NET_IFACE=$(printf '%s\n' "$line" | awk '{for(i=1;i<NF;i++) if($i=="dev"){print $(i+1); exit}}')
            NET_GW4=$(printf '%s\n' "$line" | awk '{for(i=1;i<NF;i++) if($i=="via"){print $(i+1); exit}}')
            NET_SUB4=$(ip route show table "$tbl" 2>/dev/null | awk -v d="$NET_IFACE" '$1!="default" && $0 ~ ("dev " d) {print $1; exit}')
            NET_GW6=$(ip -6 route show table "$tbl" 2>/dev/null | awk '$1=="default"{for(i=1;i<NF;i++) if($i=="via"){print $(i+1); exit}}')
            break
        fi
    done
    # Extract IPv4 DNS servers strictly from DnsAddresses: [...] (e.g. /68.105.28.11) + Cloudflare/Google fallback
    dns_list=$(dumpsys connectivity 2>/dev/null | grep -oE 'DnsAddresses: \[[^]]*\]' | grep -oE '/[0-9]+\.[0-9]+\.[0-9]+\.[0-9]+' | sed 's|^/||' | awk '!seen[$0]++' | head -n 4 | tr '\n' ',' | sed 's/,$//')
    if [ -n "$dns_list" ]; then
        IOS27_DNS_SERVERS="${dns_list},1.1.1.1,8.8.8.8"
    else
        IOS27_DNS_SERVERS="1.1.1.1,8.8.8.8"
    fi
}

enable_takeover_net() {
    [ -n "$NET_IFACE" ] || return 0
    ip route flush table 4242 2>/dev/null || true
    [ -n "$NET_SUB4" ] && ip route replace "$NET_SUB4" dev "$NET_IFACE" table 4242 2>/dev/null || true
    if [ -n "$NET_GW4" ]; then
        ip route replace default via "$NET_GW4" dev "$NET_IFACE" table 4242 2>/dev/null || true
    else
        ip route replace default dev "$NET_IFACE" table 4242 2>/dev/null || true
    fi
    ip rule del priority 14999 2>/dev/null || true
    ip rule add iif lo lookup 4242 priority 14999 2>/dev/null || true
    if [ -n "$NET_GW6" ]; then
        ip -6 route flush table 4242 2>/dev/null || true
        ip -6 route replace default via "$NET_GW6" dev "$NET_IFACE" table 4242 2>/dev/null || true
        ip -6 rule del priority 14999 2>/dev/null || true
        ip -6 rule add iif lo lookup 4242 priority 14999 2>/dev/null || true
    fi
    log_msg "Takeover network armed: table 4242 via $NET_IFACE (gw4=${NET_GW4:-direct}, dns=$IOS27_DNS_SERVERS)"
}

teardown_takeover_net() {
    ip rule del priority 14999 2>/dev/null || true
    ip route flush table 4242 2>/dev/null || true
    ip -6 rule del priority 14999 2>/dev/null || true
    ip -6 route flush table 4242 2>/dev/null || true
}

# OneOS proven Samsung S25+ LTPO 24 Hz -> 120 Hz hardware VRR kick (SurfaceFlinger backdoor 1035).
# One UI leaves the LTPO panel in 24 Hz idle when zygote stops; double-switching through an
# alternate mode (60/80 Hz) back to the 120 Hz mode programs the composer hardware to real 120 Hz.
kick_surfaceflinger_120hz() {
    sf_dump=$(dumpsys SurfaceFlinger --displays 2>/dev/null || true)
    [ -n "$sf_dump" ] || sf_dump=$(dumpsys SurfaceFlinger 2>/dev/null || true)
    ids=$(dumpsys SurfaceFlinger --display-id 2>/dev/null | sed -n 's/^Display \([0-9][0-9]*\).*/\1/p')
    [ -n "$ids" ] || ids=$(printf '%s\n' "$sf_dump" | sed -n 's/^Display \([0-9][0-9]*\).*/\1/p' | awk '!seen[$0]++')
    kicked=0
    for id in $ids; do
        sel=$(printf '%s\n' "$sf_dump" | awk -v d="$id" '($0 == "Display " d || index($0, "Display " d " ") == 1) { f = 1; next } f && /^Display / { f = 0 }
            f && /activeMode=\{/ { if (match($0, /[0-9]+x[0-9]+/)) res = substr($0, RSTART, RLENGTH) }
            f && /^ *\{id=[0-9]+,/ { m = $0; sub(/^ *\{id=/, "", m); sub(/,.*/, "", m)
                rr = ""; if (match($0, /[0-9]+x[0-9]+/)) rr = substr($0, RSTART, RLENGTH)
                v = $0; if (!sub(/.*vsyncRate=/, "", v)) v = 0; k++; id_[k] = m; res_[k] = rr; hz[k] = int(v + 0.5) }
            END { b = -1; bv = 0; bh = 0; o = -1; ov = 0
                for (i = 1; i <= k; i++) if (res == "" || res_[i] == res) { c = hz[i] > 120 ? 120 : hz[i]
                    if (c > bv || (c == bv && hz[i] < bh)) { bv = c; bh = hz[i]; b = id_[i] } }
                for (i = 1; i <= k; i++) if ((res == "" || res_[i] == res) && id_[i] != b && hz[i] != bv && hz[i] >= 48 && hz[i] > ov) { ov = hz[i]; o = id_[i] }
                if (b >= 0) print b, bv, o, ov }')
        set -- $sel
        [ $# = 4 ] || { log_msg "SurfaceFlinger 120Hz kick: no matching mode for display $id"; continue; }
        if [ "$3" != -1 ]; then
            timeout 4 service call SurfaceFlinger 1035 i32 "$3" i64 "$id" f "$4" f "$4" >/dev/null 2>&1 || true
            sleep 0.35
        fi
        timeout 4 service call SurfaceFlinger 1035 i32 "$1" i64 "$id" f "$2" f "$2" >/dev/null 2>&1 || true
        SF_PINNED_IDS="$SF_PINNED_IDS $id"
        kicked=1
        vrr_now=$(cat /sys/class/lcd/panel/vrr 2>/dev/null | tr '\n' ' ' || echo "?")
        log_msg "SurfaceFlinger 120Hz kick: display $id mode $3(${4}Hz)->$1(${2}Hz), panel_vrr=${vrr_now}"
    done
    [ "$kicked" = 1 ] || log_msg "SurfaceFlinger 120Hz kick: warning - 0 displays kicked (ids='$ids')"
}

release_surfaceflinger_pin() {
    for id in $SF_PINNED_IDS; do
        timeout 3 service call SurfaceFlinger 1035 i32 999 i64 "$id" f 60 f 120 >/dev/null 2>&1 || true
    done
}

snapshot_host_network

# Record softdog nodes held open by system_server BEFORE stopping it
SOFTDOG_LIST="$RUN_DIR/softdog_nodes"
rm -f "$SOFTDOG_LIST"
for p in $(pidof system_server 2>/dev/null || true); do
    for fd in /proc/"$p"/fd/*; do
        t=$(readlink "$fd" 2>/dev/null) || continue
        case "$t" in /dev/watchdog*|/dev/softdog*) echo "$t" ;; esac
    done
done 2>/dev/null | sort -u > "$SOFTDOG_LIST"

kill_pf() {
    pf="$1"
    sig="${2:-TERM}"
    [ -f "$pf" ] || return 0
    pid=$(tr -dc '0-9' < "$pf" 2>/dev/null || true)
    rm -f "$pf"
    [ -n "$pid" ] && [ "$pid" != "$$" ] || return 0
    kill -"$sig" "$pid" 2>/dev/null || true
    [ "$sig" = "KILL" ] && return 0
    i=0
    while [ "$i" -lt 10 ]; do
        kill -0 "$pid" 2>/dev/null || return 0
        sleep 0.2
        i=$((i + 1))
    done
    kill -KILL "$pid" 2>/dev/null || true
}

RETURNED=0
restore_oneui() {
    # Never let a child signal interrupt One UI restoration mid-flight.
    trap '' INT TERM
    [ "$RETURNED" = 1 ] && return 0
    RETURNED=1
    log_msg "Returning cleanly to One UI (in-place)..."
    : > "$RUN_DIR/workers.stop" 2>/dev/null || true

    # 1. Stop unprivileged iOS 27 guest session cleanly
    : > "$GUEST_RETURN_REQ" 2>/dev/null || true
    sleep 1
    kill_pf "$RUN_DIR/guest.pid" TERM
    ONEOS_STAGE="$IOS27_STAGE" \
    ONEOS_IOS27_ROOT="$IOS27_STAGE" \
    ONEOS_IOS27_DARLING_DIR="$DARLING_DIR" \
    ONEOS_IOS27_DEVICE_DIR="$DEVICE_DIR" \
        "$SU_BIN" -M -g "$IOS27_UID" -G 3003 "$IOS27_UID" -s /system/bin/sh -c "/system/bin/sh '$IOS27_STAGE/oneos_ios27_return.sh'" \
        </dev/null >>"$RUN_DIR/takeover.log" 2>&1 || true

    # 2. Remove fullscreen BLAST display layer & stop hardware input/keepers
    : > "$RUN_DIR/display.stop" 2>/dev/null || true
    sleep 0.3
    kill_pf "$RUN_DIR/display.pid" TERM
    kill_pf "$RUN_DIR/evdev.pid" TERM
    # Kill shell loop helpers directly with SIGKILL (they run in isolated setsid sessions).
    kill_pf "$RUN_DIR/zygote_guard.pid" KILL
    kill_pf "$RUN_DIR/softdog.pid" KILL

    # 3. Restore volatile host knobs, network rules, SurfaceFlinger pin & bring One UI back
    teardown_takeover_net
    release_surfaceflinger_pin
    if [ -n "$ORIG_CPUMAX" ] && [ -w /sys/devices/system/cpu/cpufreq_limit/cpufreq_max_limit ]; then
        echo "$ORIG_CPUMAX" > /sys/devices/system/cpu/cpufreq_limit/cpufreq_max_limit 2>/dev/null || true
    fi
    if [ -n "$ORIG_CPUMIN" ] && [ -w /sys/devices/system/cpu/cpufreq_limit/cpufreq_min_limit ]; then
        echo "$ORIG_CPUMIN" > /sys/devices/system/cpu/cpufreq_limit/cpufreq_min_limit 2>/dev/null || true
    fi
    if [ -n "$ORIG_P0_MAX" ] && [ -w /sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq ]; then
        echo "$ORIG_P0_MAX" > /sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq 2>/dev/null || true
    fi
    if [ -n "$ORIG_P0_MIN" ] && [ -w /sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq ]; then
        echo "$ORIG_P0_MIN" > /sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq 2>/dev/null || true
    fi
    if [ -n "$ORIG_P6_MAX" ] && [ -w /sys/devices/system/cpu/cpufreq/policy6/scaling_max_freq ]; then
        echo "$ORIG_P6_MAX" > /sys/devices/system/cpu/cpufreq/policy6/scaling_max_freq 2>/dev/null || true
    fi
    if [ -n "$ORIG_P6_MIN" ] && [ -w /sys/devices/system/cpu/cpufreq/policy6/scaling_min_freq ]; then
        echo "$ORIG_P6_MIN" > /sys/devices/system/cpu/cpufreq/policy6/scaling_min_freq 2>/dev/null || true
    fi
    if [ -n "$ORIG_GPUMAX" ] && [ -w /sys/class/kgsl/kgsl-3d0/devfreq/max_freq ]; then
        echo "$ORIG_GPUMAX" > /sys/class/kgsl/kgsl-3d0/devfreq/max_freq 2>/dev/null || true
    fi
    if [ -n "$ORIG_GPUMIN" ] && [ -w /sys/class/kgsl/kgsl-3d0/devfreq/min_freq ]; then
        echo "$ORIG_GPUMIN" > /sys/class/kgsl/kgsl-3d0/devfreq/min_freq 2>/dev/null || true
    fi
    if [ -n "$ORIG_IB" ] && [ -w /sys/class/input_booster/enable_event ]; then
        echo "$ORIG_IB" > /sys/class/input_booster/enable_event 2>/dev/null || true
    fi
    rm -rf "$TMPFS_FB_DIR" 2>/dev/null || true
    rm -f "$SIM_TMPFS_ENV" 2>/dev/null || true
    [ "$ORIG_SELINUX" = "Enforcing" ] && setenforce 1 2>/dev/null || true
    [ "$HAD_PERFSERVER" = 1 ] && setprop ctl.start perfsdkserver 2>/dev/null || true
    setprop ctl.start surfaceflinger 2>/dev/null || true
    tries=0
    while [ "$tries" -lt 4 ]; do
        setprop ctl.start zygote 2>/dev/null || true
        [ "$HAD_ZYGOTE2" = 1 ] && setprop ctl.start zygote_secondary 2>/dev/null || true
        sleep 1
        [ "$(getprop init.svc.zygote 2>/dev/null)" = "running" ] && break
        tries=$((tries + 1))
    done

    rm -f "$RETURN_REQ" "$GUEST_RETURN_REQ" "$RUN_DIR/display.stop" "$RUN_DIR/display.ready" "$RUN_DIR/workers.stop"
    log_msg "One UI resumed cleanly (zygote=$(getprop init.svc.zygote 2>/dev/null || echo ?), selinux=$(getenforce 2>/dev/null || echo ?))."
}

trap 'restore_oneui; exit 0' INT TERM EXIT

# --- 3. ARM ESCAPE HATCH & SOFTDOG FEEDER BEFORE PAUSING ONE UI ---
# Launch all helpers via setsid + standalone /system/bin/sh -c (NEVER mksh inline subshells)
# so terminating a helper can never propagate SIGTERM back to our process group.
rm -f "$RUN_DIR/workers.stop"
log_msg "Arming VolUp+VolDown 3s escape hatch & Samsung softdog feeder..."

setsid /system/bin/sh -c '
    echo 0 > /sys/fs/cgroup/cgroup.procs 2>/dev/null || true
    echo -500 > /proc/self/oom_score_adj 2>/dev/null || true
    while [ ! -f "$2" ]; do
        for wd in /dev/softdog /dev/watchdog; do
            [ -c "$wd" ] && { printf "V" > "$wd"; } 2>/dev/null || true
        done
        if [ -s "$1" ]; then
            while IFS= read -r n; do
                [ -c "$n" ] && { printf "V" > "$n"; } 2>/dev/null || true
            done < "$1"
        fi
        sleep 10
    done
' _ "$SOFTDOG_LIST" "$RUN_DIR/workers.stop" </dev/null >/dev/null 2>&1 &
echo $! > "$RUN_DIR/softdog.pid"

setsid "$EVDEV_HID" \
    --simhid "$DEVICE_DIR/data/simhid.sock" \
    --return-file "$RETURN_REQ" </dev/null >"$RUN_DIR/evdev-hid.log" 2>&1 &
echo $! > "$RUN_DIR/evdev.pid"
log_msg "Armed ios27-evdev-hid (pid=$(cat "$RUN_DIR/evdev.pid"))"

# --- 4. PAUSE ONE UI FRAMEWORK (VOLATILE RAM ONLY; ZERO persist.* / ZERO MOUNTS) ---
log_msg "Pausing One UI zygote/system_server (keeping surfaceflinger & audioserver live)..."
setenforce 0 2>/dev/null || true
setprop sys.rescue_boot_count 0 2>/dev/null || true
setprop crashrecovery.rescue_boot_count 0 2>/dev/null || true
setprop audio.offload.disable 1 2>/dev/null || true
setprop audio.deep_buffer.media false 2>/dev/null || true
chmod 666 /dev/socket/dnsproxyd 2>/dev/null || true
bpftool map update pinned /sys/fs/bpf/netd_shared/map_netd_configuration_map key hex 00 00 00 00 value hex 00 00 00 00 2>/dev/null || true

setprop ctl.stop zygote 2>/dev/null || true
[ "$HAD_ZYGOTE2" = 1 ] && setprop ctl.stop zygote_secondary 2>/dev/null || true
[ "$HAD_PERFSERVER" = 1 ] && setprop ctl.stop perfsdkserver 2>/dev/null || true
kill -9 $(pidof zygote64 2>/dev/null) 2>/dev/null || true
kill -9 $(pidof zygote_secondary 2>/dev/null) 2>/dev/null || true
kill -9 $(pidof system_server 2>/dev/null) 2>/dev/null || true
sleep 0.3

# Close softdog cleanly after system_server releases its fd
for wd in /dev/watchdog /dev/softdog; do
    [ -c "$wd" ] && { printf 'V' > "$wd"; } 2>/dev/null || true
done

# Unlock full Snapdragon 8 Elite CPU (4.47 GHz Prime / 3.53 GHz Perf) & Adreno 830 GPU (1.20 GHz)
apply_perf_profile full

# Arm volatile routing table 4242 + priority 14999 so Wi-Fi & UDP DNS stay online without system_server
enable_takeover_net

# Ensure host surfaceflinger is running and kick Samsung LTPO panel from 24 Hz -> real 120 Hz hardware VRR!
if ! pidof surfaceflinger >/dev/null 2>&1; then
    setprop ctl.start surfaceflinger 2>/dev/null || true
    sleep 1
fi
kick_surfaceflinger_120hz

# Stage tmpfs RAM framebuffer directory (eliminates F2FS flash writeback & 132 ms copy spikes!)
rm -rf "$TMPFS_FB_DIR" 2>/dev/null || true
mkdir -p "$TMPFS_FB_DIR"
chown "$IOS27_UID:$IOS27_UID" "$TMPFS_FB_DIR" 2>/dev/null || true
chmod 755 "$TMPFS_FB_DIR" 2>/dev/null || true
RING_PATH="$DEVICE_DIR/data/framebuffer.ring"
SIM_ENV_USE="$IOS27_STAGE/sim.env"
BOOTSTRAP_USE="$IOS27_STAGE/bootstrap.plist"
if [ -d "$TMPFS_FB_DIR" ] && [ -f "$IOS27_STAGE/sim.env" ] && [ -f "$IOS27_STAGE/bootstrap-tmpfs.plist" ]; then
    grep -vE '^(SIMFB_RING|SIMFB_OUT|SIMFB_RING_IDLE_MS|SIMFB_HZ|SIMHID_LOG|OS_ACTIVITY_MODE)=' "$IOS27_STAGE/sim.env" > "$SIM_TMPFS_ENV" 2>/dev/null || true
    {
        printf 'SIMFB_RING=/Volumes/SystemRoot%s/framebuffer.ring\n' "$TMPFS_FB_DIR"
        printf 'SIMFB_OUT=/Volumes/SystemRoot/dev/null\n'
        printf 'SIMFB_RING_IDLE_MS=0\n'
        printf 'SIMFB_HZ=0\n'
        printf 'SIMHID_LOG=/Volumes/SystemRoot/dev/null\n'
        printf 'OS_ACTIVITY_MODE=disable\n'
    } >> "$SIM_TMPFS_ENV"
    chown "$IOS27_UID:$IOS27_UID" "$SIM_TMPFS_ENV" 2>/dev/null || true
    chmod 644 "$SIM_TMPFS_ENV" 2>/dev/null || true
    RING_PATH="$TMPFS_FB_DIR/framebuffer.ring"
    SIM_ENV_USE="$SIM_TMPFS_ENV"
    BOOTSTRAP_USE="$IOS27_STAGE/bootstrap-tmpfs.plist"
    log_msg "Using tmpfs RAM framebuffer ring ($RING_PATH, SIMFB_RING_IDLE_MS=0, SIMFB_HZ=0 immediate)"
fi

# --- 5. START FULLSCREEN 120Hz FUTEX+NEON HWC DISPLAY IMMEDIATELY (INSTANT ANIMATED BOOT SPLASH!) ---
setsid /system/bin/sh -c '
    echo 0 > /sys/fs/cgroup/cgroup.procs 2>/dev/null || true
    echo -500 > /proc/self/oom_score_adj 2>/dev/null || true
    renice -n -10 $$ 2>/dev/null || true
    exec env CLASSPATH="$1" ONEOS_IOS27_NEON_LIB="$2" ONEOS_IOS27_RING_PATH="$7" app_process64 /system/bin \
        org.ios27.oneosdisplay.OneOSIos27Display \
        "$3" "$4" "$5" "$6" "$2" "$7"
' _ "$DISPLAY_DEX" "$NEON_LIB" "$DEVICE_DIR/data" "$RUN_DIR/display.stop" "$RUN_DIR/display.ready" "$FPS_HZ" "$RING_PATH" \
    </dev/null >"$RUN_DIR/display.log" 2>&1 &
echo $! > "$RUN_DIR/display.pid"
renice -n -10 "$(cat "$RUN_DIR/evdev.pid" 2>/dev/null)" 2>/dev/null || true
log_msg "Started OneOSIos27Display FUTEX+NEON HWC presenter (pid=$(cat "$RUN_DIR/display.pid"), ${FPS_HZ}Hz, ring=$RING_PATH)"

# Keep init from respawning One UI zygote during the iOS 27 session (isolated setsid session)
setsid /system/bin/sh -c '
    echo 0 > /sys/fs/cgroup/cgroup.procs 2>/dev/null || true
    while [ ! -f "$2" ]; do
        case "$(getprop init.svc.zygote 2>/dev/null)" in running|restarting) setprop ctl.stop zygote 2>/dev/null || true ;; esac
        if [ "$1" = 1 ]; then
            case "$(getprop init.svc.zygote_secondary 2>/dev/null)" in running|restarting) setprop ctl.stop zygote_secondary 2>/dev/null || true ;; esac
        fi
        sleep 1
    done
' _ "$HAD_ZYGOTE2" "$RUN_DIR/workers.stop" </dev/null >/dev/null 2>&1 &
echo $! > "$RUN_DIR/zygote_guard.pid"

# Launch iOS 27 guest stack as org.ios27.host's unprivileged UID + AID_INET (3003) for Wi-Fi/DNS
setsid "$SU_BIN" -M -g "$IOS27_UID" -G 3003 "$IOS27_UID" -s /system/bin/sh -c "
    exec env \
        ONEOS_IOS27_EXEC_MODE=android-userspace \
        ONEOS_STAGE='$IOS27_STAGE' \
        ONEOS_IOS27_ROOT='$IOS27_STAGE' \
        ONEOS_IOS27_DARLING_DIR='$DARLING_DIR' \
        ONEOS_IOS27_DEVICE_DIR='$DEVICE_DIR' \
        ONEOS_IOS27_RUNTIME_DIR='$RUNTIME_DIR' \
        ONEOS_IOS27_SIM_ENV='$SIM_ENV_USE' \
        ONEOS_IOS27_BOOTSTRAP_PLIST='$BOOTSTRAP_USE' \
        ONEOS_IOS27_FPS='$FPS_HZ' \
        ONEOS_IOS27_SIMFB_HZ=0 \
        ONEOS_MTLVK_TIMING=1 \
        IOS27_DNS_SERVERS='$IOS27_DNS_SERVERS' \
        ONEOS_RETURN_MAX='$SESSION_MAX' \
        ONEOS_RETURN_KEYS=1 \
        ONEOS_RETURN_MODE=inplace \
        /system/bin/sh '$IOS27_STAGE/oneos_ios27_switch.sh'
" </dev/null >"$RUN_DIR/guest-switch.log" 2>&1 &
echo $! > "$RUN_DIR/guest.pid"
log_msg "Started unprivileged iOS 27 guest (uid=$IOS27_UID+inet pid=$(cat "$RUN_DIR/guest.pid"))"

# --- 6. SUPERVISE WITH LIVE THERMAL & PRIORITY GUARD ---
elapsed=0
reniced_guest=0
perf_state="full"
while [ "$elapsed" -lt "$SESSION_MAX" ]; do
    if [ -f "$RETURN_REQ" ]; then
        log_msg "Return requested via VolUp+VolDown ($RETURN_REQ)"
        break
    fi
    gpid=$(cat "$RUN_DIR/guest.pid" 2>/dev/null || true)
    if [ -n "$gpid" ] && ! kill -0 "$gpid" 2>/dev/null; then
        log_msg "iOS 27 guest supervisor exited; returning cleanly to One UI"
        break
    fi
    # Boost critical rendering/GPU/IPC daemons once booted (and refresh every 15s for newly launched helpers).
    if [ "$elapsed" -ge 6 ] && { [ "$reniced_guest" = 0 ] || [ $((elapsed % 15)) -eq 0 ]; }; then
        for cname in mtlvk darlingserver; do
            for cp in $(pidof "$cname" 2>/dev/null || true); do
                renice -n -10 "$cp" 2>/dev/null || true
            done
        done
        for mp in $(pidof mldr 2>/dev/null || true); do
            [ -r "/proc/$mp/cmdline" ] || continue
            cl=$(tr '\0' ' ' < "/proc/$mp/cmdline" 2>/dev/null || true)
            case "$cl" in
                *backboardd*|*SpringBoard.app/SpringBoard*|*ios27-metalhostd*|*iosurfaced*) renice -n -10 "$mp" 2>/dev/null || true ;;
            esac
        done
        reniced_guest=1
    fi
    # Thermal & anti-throttle guard every 5 seconds
    if [ $((elapsed % 5)) -eq 0 ] && [ -r /sys/class/power_supply/battery/temp ]; then
        cur_t=$(tr -dc '0-9-' < /sys/class/power_supply/battery/temp 2>/dev/null || echo 0)
        if [ -n "$cur_t" ] && [ "$cur_t" -ge 475 ]; then
            log_msg "Thermal safety guard (${cur_t} >= 47.5C): returning cleanly to One UI"
            break
        elif [ -n "$cur_t" ] && [ "$cur_t" -ge 440 ]; then
            if [ "$perf_state" != "balanced" ]; then
                apply_perf_profile balanced
                perf_state="balanced"
                log_msg "Thermal step-down (${cur_t} >= 44.0C): 3.07 GHz CPU / 900 MHz GPU"
            fi
        elif [ -n "$cur_t" ] && [ "$cur_t" -le 425 ]; then
            apply_perf_profile full
            perf_state="full"
        fi
    fi
    sleep 1
    elapsed=$((elapsed + 1))
done

restore_oneui
exit 0
