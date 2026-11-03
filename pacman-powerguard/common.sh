#!/system/bin/sh
# PowerGuard common logic - sourced by service.sh / action.sh / post-fs-data.sh / daemon.sh
# ALL paths verified live on Pacman (A142, Android 16, KernelSU).
# battery/temp is deci-Celsius (380 = 38.0C). Do NOT add unverified paths. See RULES.md.

case "$0" in
    */*) MODDIR="${0%/*}" ;;
    *)   MODDIR="." ;;
esac
[ -f "$MODDIR/module.prop" ] || { echo "FATAL: common.sh sourced outside module dir (\$0=$0)" >&2; return 1 2>/dev/null || exit 1; }
PROFILE_FILE="$MODDIR/profile"
ORIG_FILE="$MODDIR/state/orig.conf"
DOZE_ORIG="$MODDIR/state/doze_orig.conf"
LOG=/data/adb/ksu-perfbatt.log
BIN="$MODDIR/bin/pg_ctl"

log() { echo "$(date '+%F %T') $*" >> "$LOG" 2>/dev/null; }

w() {
    if [ -x "$BIN" ]; then
        "$BIN" w "$1" "$2" 2>/dev/null && return 0
    fi
    [ -e "$1" ] || return 1
    [ -w "$1" ] || return 1
    printf '%s' "$2" > "$1" 2>/dev/null
}

sput() {
    settings put "$1" "$2" "$3" >/dev/null 2>&1 || log "settings-put-failed: $1 $2 $3"
}
sget() { settings get "$1" "$2" 2>/dev/null; }

save_orig_hw() {
    [ -f "$MODDIR/state/.hw_saved" ] && return 0
    [ -f "$ORIG_FILE" ] && grep -q "^cpu_up=" "$ORIG_FILE" 2>/dev/null && { touch "$MODDIR/state/.hw_saved"; return 0; }
    mkdir -p "$MODDIR/state"
    if [ -x "$BIN" ]; then
        "$BIN" snapshot_hw "$ORIG_FILE" 2>/dev/null
    else
        {
            echo "cpu_up=$(cat /sys/devices/system/cpu/cpufreq/policy0/sugov_ext/up_rate_limit_us 2>/dev/null)"
            echo "cpu_down=$(cat /sys/devices/system/cpu/cpufreq/policy0/sugov_ext/down_rate_limit_us 2>/dev/null)"
            echo "cpu_max_p0=$(cat /sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq 2>/dev/null)"
            echo "cpu_max_p6=$(cat /sys/devices/system/cpu/cpufreq/policy6/scaling_max_freq 2>/dev/null)"
            echo "cpuset_bg=$(cat /dev/cpuset/background/cpus 2>/dev/null)"
            echo "cpuset_sysbg=$(cat /dev/cpuset/system-background/cpus 2>/dev/null)"
            echo "gpu_up=$(cat /sys/module/ged/parameters/gpu_cust_upbound_freq 2>/dev/null)"
            echo "vm_expire=$(cat /proc/sys/vm/dirty_expire_centisecs 2>/dev/null)"
            echo "vm_writeback=$(cat /proc/sys/vm/dirty_writeback_centisecs 2>/dev/null)"
            echo "vm_ratio=$(cat /proc/sys/vm/dirty_ratio 2>/dev/null)"
            echo "vm_swap=$(cat /proc/sys/vm/swappiness 2>/dev/null)"
            for d in /sys/block/sd*; do
                n=${d#/sys/block/}
                echo "ra_$n=$(cat $d/queue/read_ahead_kb 2>/dev/null)"
            done
        } >> "$ORIG_FILE"
    fi
    touch "$MODDIR/state/.hw_saved"
    log "hw originals saved"
}

save_orig_settings() {
    [ -f "$MODDIR/state/.settings_saved" ] && return 0
    [ -f "$ORIG_FILE" ] && grep -q "^timeout=" "$ORIG_FILE" 2>/dev/null && { touch "$MODDIR/state/.settings_saved"; return 0; }
    mkdir -p "$MODDIR/state"
    {
        echo "timeout=$(sget system screen_off_timeout)"
        echo "brightness_mode=$(sget system screen_brightness_mode)"
        echo "ble_scan=$(sget global ble_scan_always_enabled)"
        echo "wifi_scan=$(sget global wifi_scan_always_enabled)"
        echo "peak=$(sget system peak_refresh_rate)"
        echo "anim_trans=$(sget global transition_animation_scale)"
        echo "anim_win=$(sget global window_animation_scale)"
        echo "anim_dur=$(sget global animator_duration_scale)"
    } >> "$ORIG_FILE"
    touch "$MODDIR/state/.settings_saved"
    log "settings originals saved (total $(wc -l < "$ORIG_FILE" 2>/dev/null || echo 0) entries)"
}

save_orig() {
    save_orig_hw
    save_orig_settings
}

orig_val() {
    [ -f "$ORIG_FILE" ] || { echo ""; return; }
    grep "^$1=" "$ORIG_FILE" 2>/dev/null | head -1 | cut -d= -f2-
}

# sugov_ext exposes ONLY up/down_rate_limit_us on this kernel (write-verified).
apply_cpu() {
    if [ -x "$BIN" ]; then
        "$BIN" apply_cpu "$1" "$2" 2>/dev/null && return 0
    fi
    for pol in 0 6; do
        w "/sys/devices/system/cpu/cpufreq/policy$pol/sugov_ext/up_rate_limit_us" "$1"
        w "/sys/devices/system/cpu/cpufreq/policy$pol/sugov_ext/down_rate_limit_us" "$2"
    done
}

apply_cpu_caps() {
    if [ -x "$BIN" ]; then
        "$BIN" apply_cpu_caps "$1" "$2" 2>/dev/null && return 0
    fi
    w "/sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq" "$1"
    w "/sys/devices/system/cpu/cpufreq/policy6/scaling_max_freq" "$2"
}

apply_cpusets() {
    if [ -x "$BIN" ]; then
        "$BIN" apply_cpusets "$1" "$2" 2>/dev/null && return 0
    fi
    w "/dev/cpuset/background/cpus" "$1"
    w "/dev/cpuset/system-background/cpus" "$2"
}

charge_bypass() {
    if [ -x "$BIN" ]; then
        "$BIN" charge_bypass "$1" 2>/dev/null && return 0
    fi
    w "/sys/class/power_supply/battery/disable" "$1"
}

apply_io() {
    if [ -x "$BIN" ]; then
        "$BIN" apply_io "$1" 2>/dev/null && return 0
    fi
    for q in /sys/block/sd*/queue; do
        w "$q/read_ahead_kb" "$1"
    done
}

apply_vm() {
    if [ -x "$BIN" ]; then
        "$BIN" apply_vm "$1" "$2" "$3" "$4" 2>/dev/null && return 0
    fi
    w /proc/sys/vm/dirty_expire_centisecs "$1"
    w /proc/sys/vm/dirty_writeback_centisecs "$2"
    w /proc/sys/vm/dirty_ratio "$3"
    w /proc/sys/vm/swappiness "$4"
}

# VERIFIED writable root, OPP members incl 692000/700000/905000/1010000.
gpu_cap() {
    if [ -x "$BIN" ]; then
        "$BIN" apply_gpu "$1" 2>/dev/null && return 0
    fi
    w /sys/module/ged/parameters/gpu_cust_upbound_freq "$1"
}

# VERIFIED: keys exist, stock=1.0 each. Snappy visuals cost zero battery.
apply_anim() {
    sput global transition_animation_scale "$1"
    sput global window_animation_scale "$1"
    sput global animator_duration_scale "$1"
}

restore_anim() {
    t=$(orig_val anim_trans); [ -n "$t" ] && [ "$t" != "null" ] && sput global transition_animation_scale "$t"
    w=$(orig_val anim_win);   [ -n "$w" ] && [ "$w" != "null" ] && sput global window_animation_scale "$w"
    d=$(orig_val anim_dur);   [ -n "$d" ] && [ "$d" != "null" ] && sput global animator_duration_scale "$d"
}

# Android 16 doze params live in device_config namespace device_idle.
DOZE_KEYS="inactive_to sensing_to locating_to motion_inactive_to idle_after_inactive_to idle_pending_to max_idle_pending_to idle_to light_after_inactive_to light_idle_to"

doze_backup() {
    [ -f "$DOZE_ORIG" ] && return 0
    mkdir -p "$MODDIR/state"
    : > "$DOZE_ORIG"
    for k in $DOZE_KEYS; do
        v=$(device_config get device_idle "$k" 2>/dev/null)
        [ -z "$v" ] && v=null
        echo "$k=$v" >> "$DOZE_ORIG"
    done
    log "doze originals snapshotted: $(tr '\n' ' ' < "$DOZE_ORIG")"
}

doze_aggressive() {
    doze_backup
    device_config put device_idle inactive_to 600000 >/dev/null 2>&1
    device_config put device_idle sensing_to 60000 >/dev/null 2>&1
    device_config put device_idle locating_to 30000 >/dev/null 2>&1
    device_config put device_idle motion_inactive_to 600000 >/dev/null 2>&1
    device_config put device_idle idle_after_inactive_to 900000 >/dev/null 2>&1
    device_config put device_idle idle_pending_to 60000 >/dev/null 2>&1
    device_config put device_idle max_idle_pending_to 120000 >/dev/null 2>&1
    device_config put device_idle idle_to 1800000 >/dev/null 2>&1
    device_config put device_idle light_after_inactive_to 120000 >/dev/null 2>&1
    device_config put device_idle light_idle_to 600000 >/dev/null 2>&1
    log "doze: aggressive"
}

doze_restore() {
    if [ -f "$DOZE_ORIG" ]; then
        while IFS='=' read -r k v; do
            [ -z "$k" ] && continue
            if [ "$v" = "null" ] || [ -z "$v" ]; then
                device_config delete device_idle "$k" >/dev/null 2>&1
            else
                device_config put device_idle "$k" "$v" >/dev/null 2>&1
            fi
        done < "$DOZE_ORIG"
        log "doze: original snapshot restored"
    else
        for k in $DOZE_KEYS; do
            device_config delete device_idle "$k" >/dev/null 2>&1
        done
        log "doze: no snapshot, keys reset to AOSP defaults"
    fi
}

restore_display() {
    t=$(orig_val timeout);         [ -n "$t" ] && [ "$t" != "null" ] && sput system screen_off_timeout "$t"
    b=$(orig_val brightness_mode); [ -n "$b" ] && [ "$b" != "null" ] && sput system screen_brightness_mode "$b"
    p=$(orig_val peak);            [ -n "$p" ] && [ "$p" != "null" ] && sput system peak_refresh_rate "$p"
    bl=$(orig_val ble_scan);       [ -n "$bl" ] && [ "$bl" != "null" ] && sput global ble_scan_always_enabled "$bl"
    wf=$(orig_val wifi_scan);      [ -n "$wf" ] && [ "$wf" != "null" ] && sput global wifi_scan_always_enabled "$wf"
}

restore_all() {
    restore_display
    restore_anim
    doze_restore
    t=$(orig_val gpu_up);      [ -n "$t" ] && gpu_cap "$t"
    t=$(orig_val cpu_up);      [ -n "$t" ] && apply_cpu "$t" "$(orig_val cpu_down)"
    t0=$(orig_val cpu_max_p0); t6=$(orig_val cpu_max_p6)
    [ -n "$t0" ] && [ -n "$t6" ] && apply_cpu_caps "$t0" "$t6"
    bg=$(orig_val cpuset_bg);  sysbg=$(orig_val cpuset_sysbg)
    [ -n "$bg" ] && [ -n "$sysbg" ] && apply_cpusets "$bg" "$sysbg"
    charge_bypass 0
    t=$(orig_val vm_expire);   [ -n "$t" ] && apply_vm "$t" "$(orig_val vm_writeback)" "$(orig_val vm_ratio)" "$(orig_val vm_swap)"
    for d in /sys/block/sd*; do
        n=${d#/sys/block/}
        v=$(orig_val "ra_$n")
        [ -n "$v" ] && w "$d/queue/read_ahead_kb" "$v"
    done
    log "restore_all: settings+anim+doze+hw from snapshot"
}

# Runtime profile matrix (NO live swapoff/zram_resize to protect system stability)
do_apply() {
    case "$1" in
        battery)
            sput system screen_off_timeout 30000
            sput system peak_refresh_rate 60.0
            sput system screen_brightness_mode 1
            sput global ble_scan_always_enabled 0
            sput global wifi_scan_always_enabled 0
            apply_cpu 20000 500
            apply_cpu_caps 1400000 1800000
            apply_cpusets 0-2 0-3
            gpu_cap 700000
            apply_io 512
            apply_vm 6000 3000 25 100
            apply_anim 0.5
            doze_aggressive
            ;;
        balanced)
            restore_display
            apply_cpu 5000 5000
            apply_cpu_caps 1800000 2300000
            apply_cpusets 0-3 0-5
            gpu_cap 905000
            apply_io 1024
            apply_vm 3000 300 20 100
            apply_anim 0.5
            doze_restore
            ;;
        performance)
            sput system screen_off_timeout 120000
            sput system peak_refresh_rate 120.1
            apply_cpu 500 20000
            apply_cpu_caps 2000000 2800000
            apply_cpusets 0-3 0-5
            gpu_cap 1010000
            apply_io 1024
            apply_vm 2000 1000 30 120
            apply_anim 0.35
            doze_restore
            ;;
        stock)
            restore_all
            ;;
        *)
            log "unknown effective profile: $1"
            return 1
            ;;
    esac
    case "$1" in
        battery)     gpu_cap 700000 ;;
        balanced)    gpu_cap 905000 ;;
        performance) gpu_cap 1010000 ;;
    esac
    log "effective applied: $1"
}

# Persisted selection (user action or script)
apply_profile() {
    if [ "$1" = "auto" ]; then
        echo auto > "$PROFILE_FILE"
        do_apply balanced
        log "profile: switched to auto (balanced primed)"
        return 0
    fi
    do_apply "$1" || return 1
    echo "$1" > "$PROFILE_FILE"
}
