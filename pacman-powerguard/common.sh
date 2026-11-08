#!/system/bin/sh
# PowerGuard v2.0 - shared primitives (sourced by all entry points)
# Target: Nothing Phone 2a (Pacman / MT6886), Android 16, Kernel 5.15.189
# Hybrid C + Shell Architecture: Native C engine (bin/pg_ctl) with shell fallback.

MODDIR="${MODDIR:-${0%/*}}"
STATE_DIR="$MODDIR/state"
PERSIST_DIR="/data/adb/pacman-powerguard"
PROFILE_FILE="$PERSIST_DIR/profile"
ORIG_FILE="$PERSIST_DIR/orig.conf"
DOZE_ORIG="$PERSIST_DIR/doze.orig"
LOG_FILE="/data/adb/ksu-perfbatt.log"
BIN="$MODDIR/bin/pg_ctl"

mkdir -p "$PERSIST_DIR" "$STATE_DIR" "$MODDIR/logs" 2>/dev/null

log() {
    echo "[$(date '+%F %T')] $*" >> "$LOG_FILE" 2>/dev/null
}

# Silent guarded sysfs/procfs write
w() {
    if [ -x "$BIN" ]; then
        "$BIN" w "$1" "$2" 2>/dev/null
    else
        [ -e "$1" ] && echo "$2" > "$1" 2>/dev/null
    fi
}

sput() {
    # $1=namespace $2=key $3=val (with state cache to avoid redundant ART JVM spawns)
    [ -z "$3" ] || [ "$3" = "null" ] && return 0
    local cfile="$STATE_DIR/.cache_${1}_${2}"
    if [ -f "$cfile" ] && [ "$(cat "$cfile" 2>/dev/null)" = "$3" ]; then
        return 0
    fi
    settings put "$1" "$2" "$3" >/dev/null 2>&1 && echo "$3" > "$cfile" 2>/dev/null
}

sget() {
    settings get "$1" "$2" 2>/dev/null
}

gpu_cap() {
    if [ -x "$BIN" ]; then
        "$BIN" apply_gpu "$1" 2>/dev/null
    else
        w /sys/module/ged/parameters/gpu_cust_upbound_freq "$1"
    fi
}

apply_cpu() {
    if [ -x "$BIN" ]; then
        "$BIN" apply_cpu "$1" "$2" 2>/dev/null
    else
        for p in /sys/devices/system/cpu/cpufreq/policy0 /sys/devices/system/cpu/cpufreq/policy6; do
            w "$p/sugov_ext/up_rate_limit_us"   "$1"
            w "$p/sugov_ext/down_rate_limit_us" "$2"
        done
    fi
}

apply_cpu_caps() {
    if [ -x "$BIN" ]; then
        "$BIN" apply_cpu_caps "$1" "$2" 2>/dev/null
    else
        [ -n "$1" ] && w /sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq "$1"
        [ -n "$2" ] && w /sys/devices/system/cpu/cpufreq/policy6/scaling_max_freq "$2"
    fi
}

apply_cpusets() {
    if [ -x "$BIN" ]; then
        "$BIN" apply_cpusets "$1" "$2" 2>/dev/null
    else
        [ -n "$1" ] && w /dev/cpuset/background/cpus "$1"
        [ -n "$2" ] && w /dev/cpuset/system-background/cpus "$2"
    fi
}

charge_bypass() {
    if [ -x "$BIN" ]; then
        "$BIN" charge_bypass "$1" 2>/dev/null
    else
        w /sys/class/power_supply/battery/disable "$1"
    fi
}

apply_io() {
    if [ -x "$BIN" ]; then
        "$BIN" apply_io "$1" 2>/dev/null
    else
        for q in /sys/block/sd*/queue/read_ahead_kb; do
            w "$q" "$1"
        done
    fi
}

apply_vm() {
    if [ -x "$BIN" ]; then
        "$BIN" apply_vm "$1" "$2" "$3" "$4" 2>/dev/null
    else
        w /proc/sys/vm/dirty_expire_centisecs    "$1"
        w /proc/sys/vm/dirty_writeback_centisecs "$2"
        w /proc/sys/vm/dirty_ratio               "$3"
        w /proc/sys/vm/swappiness                "$4"
    fi
}

apply_anim() {
    sput global window_animation_scale     "$1"
    sput global transition_animation_scale "$1"
    sput global animator_duration_scale    "$1"
}

# 11 keys are actually written; DOZE_KEYS must list exactly those (restore iterates the same set).
DOZE_KEYS="light_after_inactive_to light_pre_idle_to light_idle_to light_idle_factor light_max_idle_to inactive_to sensing_to locating_to motion_inactive_to idle_after_inactive_to idle_pending_to"

doze_val() {
    case "$1" in
        light_after_inactive_to) echo 30000 ;;
        light_pre_idle_to)       echo 60000 ;;
        light_idle_to)           echo 300000 ;;
        light_idle_factor)       echo 2.0 ;;
        light_max_idle_to)       echo 900000 ;;
        inactive_to)             echo 600000 ;;
        sensing_to)              echo 0 ;;
        locating_to)             echo 0 ;;
        motion_inactive_to)      echo 0 ;;
        idle_after_inactive_to)  echo 0 ;;
        idle_pending_to)         echo 60000 ;;
        *) return 1 ;;
    esac
}

# Snapshot Stage 1: Hardware sysfs & procfs ONLY (safe during post-fs-data)
# The native path validates the capture (cpu_up/cpu_down present, no tuned values) and only then
# commits it atomically; the marker is touched ONLY on success so a too-early boot retries later.
save_orig_hw() {
    # Structural capture-window guard (D-32): a capture is only trustworthy before PowerGuard
    # has applied anything this boot. The daemon records the boot_id when it first applies.
    local boot_id
    boot_id=$(cat /proc/sys/kernel/random/boot_id 2>/dev/null)
    if [ -n "$boot_id" ] && [ -f "$PERSIST_DIR/.applied_boot" ] \
       && [ "$(cat "$PERSIST_DIR/.applied_boot" 2>/dev/null)" = "$boot_id" ]; then
        log "baseline: refused (PowerGuard already applied this boot; capture window closed)"
        return 1
    fi
    if [ -f "$PERSIST_DIR/.hw_saved" ]; then
        # Migration (D-32): an incomplete or already-tuned baseline is worthless — the marker
        # is dropped so the next clean boot re-captures. Cheap: no daemon/config involvement.
        if [ ! -f "$ORIG_FILE" ] \
           || ! grep -q "^cpu_up=." "$ORIG_FILE" 2>/dev/null \
           || grep -qE "^(cpuset_bg=0-[12]|cpu_up=(25000|20000|500)|cpu_down=(500|20000|4000))$" "$ORIG_FILE" 2>/dev/null; then
            log "baseline: existing file missing/incomplete/poisoned -> re-capture armed"
            rm -f "$PERSIST_DIR/.hw_saved"
        else
            return 0
        fi
    fi
    if [ -x "$BIN" ]; then
        if "$BIN" snapshot_hw "$ORIG_FILE" 2>/dev/null; then
            touch "$PERSIST_DIR/.hw_saved"
            log "snapshot_hw saved -> $ORIG_FILE"
            return 0
        fi
        log "snapshot_hw deferred (incomplete capture, will retry after boot)"
        return 1
    fi
    if ! grep -q "^cpu_up=." "$ORIG_FILE" 2>/dev/null; then
        {
            echo "cpu_up=$(cat /sys/devices/system/cpu/cpufreq/policy0/sugov_ext/up_rate_limit_us 2>/dev/null)"
            echo "cpu_down=$(cat /sys/devices/system/cpu/cpufreq/policy0/sugov_ext/down_rate_limit_us 2>/dev/null)"
            echo "gpu_up=$(cat /sys/module/ged/parameters/gpu_cust_upbound_freq 2>/dev/null)"
            echo "vm_expire=$(cat /proc/sys/vm/dirty_expire_centisecs 2>/dev/null)"
            echo "vm_writeback=$(cat /proc/sys/vm/dirty_writeback_centisecs 2>/dev/null)"
            echo "vm_ratio=$(cat /proc/sys/vm/dirty_ratio 2>/dev/null)"
            echo "vm_swap=$(cat /proc/sys/vm/swappiness 2>/dev/null)"
            echo "cpu_max_p0=$(cat /sys/devices/system/cpu/cpufreq/policy0/cpuinfo_max_freq 2>/dev/null)"
            echo "cpu_max_p6=$(cat /sys/devices/system/cpu/cpufreq/policy6/cpuinfo_max_freq 2>/dev/null)"
            echo "cpuset_bg=$(cat /dev/cpuset/background/cpus 2>/dev/null)"
            echo "cpuset_sysbg=$(cat /dev/cpuset/system-background/cpus 2>/dev/null)"
            for d in sda sdb sdc; do
                [ -e "/sys/block/$d/queue/read_ahead_kb" ] && \
                    echo "ra_$d=$(cat /sys/block/$d/queue/read_ahead_kb 2>/dev/null)"
            done
            echo "snapshot_boot=$(cat /proc/sys/kernel/random/boot_id 2>/dev/null)"
            echo "snapshot_epoch=$(date +%s)"
        } > "$ORIG_FILE.tmp" 2>/dev/null
    fi
    if grep -q "^cpu_up=." "$ORIG_FILE.tmp" 2>/dev/null; then
        mv -f "$ORIG_FILE.tmp" "$ORIG_FILE" 2>/dev/null
    fi
    rm -f "$ORIG_FILE.tmp" 2>/dev/null
    touch "$PERSIST_DIR/.hw_saved"
    log "snapshot_hw saved (shell fallback) -> $ORIG_FILE"
}

# Snapshot Stage 2: Android Settings & DeviceConfig (safe ONLY after sys.boot_completed=1)
save_orig_settings() {
    [ -f "$PERSIST_DIR/.settings_saved" ] && return 0
    local to
    to=$(sget system screen_off_timeout)
    [ -z "$to" ] || [ "$to" = "null" ] && return 1
    if ! grep -q "^timeout=" "$ORIG_FILE" 2>/dev/null; then
        {
            echo "timeout=$to"
            echo "peak=$(sget system peak_refresh_rate)"
            echo "brightness_mode=$(sget system screen_brightness_mode)"
            echo "ble_scan=$(sget global ble_scan_always_enabled)"
            echo "wifi_scan=$(sget global wifi_scan_always_enabled)"
            echo "win_anim=$(sget global window_animation_scale)"
            echo "trans_anim=$(sget global transition_animation_scale)"
            echo "dur_anim=$(sget global animator_duration_scale)"
        } >> "$ORIG_FILE"
    fi

    if [ ! -s "$DOZE_ORIG" ]; then
        : > "$DOZE_ORIG"
        for k in $DOZE_KEYS; do
            v=$(device_config get device_idle "$k" 2>/dev/null)
            echo "$k=$v" >> "$DOZE_ORIG"
        done
    fi
    touch "$PERSIST_DIR/.settings_saved"
    log "snapshot_settings saved -> $ORIG_FILE + $DOZE_ORIG"
}

save_orig() {
    save_orig_hw
    save_orig_settings
}

orig_val() {
    [ -f "$ORIG_FILE" ] || return 1
    # Use tail -n1 so latest verified boot entry takes precedence
    grep -E "^$1=" "$ORIG_FILE" 2>/dev/null | tail -n1 | cut -d= -f2-
}

# Restore user's display settings ONLY (timeout + refresh rate; NEVER clobber screen_brightness_mode!)
restore_display() {
    local v
    v=$(orig_val timeout); [ -n "$v" ] && sput system screen_off_timeout "$v" || sput system screen_off_timeout 600000
    v=$(orig_val peak);    [ -n "$v" ] && sput system peak_refresh_rate "$v"  || sput system peak_refresh_rate 120.1
}

# D-31: device_idle writes are volatile and can silently fail while system_server settles.
# Contract: never cache before verify; retry 12 x 5s; cache is per-boot (boot_id) only.
doze_aggressive() {
    local cfile="$STATE_DIR/.cache_doze" boot_id want bid k i=0 ok=0 got
    boot_id=$(cat /proc/sys/kernel/random/boot_id 2>/dev/null)
    if [ -f "$cfile" ]; then
        read -r want bid < "$cfile" 2>/dev/null
        if [ "$want" = "aggressive" ] && [ -n "$boot_id" ] && [ "$bid" = "$boot_id" ]; then
            return 0
        fi
    fi
    while [ "$i" -lt 12 ]; do
        i=$((i + 1))
        for k in $DOZE_KEYS; do
            device_config put device_idle "$k" "$(doze_val "$k")" >/dev/null 2>&1
        done
        ok=0
        for k in $DOZE_KEYS; do
            got=$(device_config get device_idle "$k" 2>/dev/null)
            [ "$got" = "$(doze_val "$k")" ] && ok=$((ok + 1))
        done
        if [ "$ok" -eq 11 ]; then
            printf 'aggressive %s\n' "$boot_id" > "$cfile" 2>/dev/null
            echo "verified=11/11 boot=$boot_id epoch=$(date +%s)" > "$PERSIST_DIR/.doze_state" 2>/dev/null
            log "doze: applied and verified (11/11, attempt $i)"
            return 0
        fi
        sleep 5
    done
    echo "failed $ok/11 boot=$boot_id epoch=$(date +%s)" > "$PERSIST_DIR/.doze_state" 2>/dev/null
    log "doze: apply FAILED after 12 attempts ($ok/11)"
    return 1
}

doze_restore() {
    rm -f "$STATE_DIR/.cache_doze" 2>/dev/null
    if [ -f "$DOZE_ORIG" ]; then
        while IFS='=' read -r k v; do
            [ -z "$k" ] && continue
            if [ -z "$v" ] || [ "$v" = "null" ]; then
                device_config delete device_idle "$k" >/dev/null 2>&1
            else
                device_config put device_idle "$k" "$v" >/dev/null 2>&1
            fi
        done < "$DOZE_ORIG"
    else
        for k in $DOZE_KEYS; do
            device_config delete device_idle "$k" >/dev/null 2>&1
        done
    fi
    echo "cleared epoch=$(date +%s)" > "$PERSIST_DIR/.doze_state" 2>/dev/null
}

# Android settings + doze restore (needs system_server; safe ONLY after sys.boot_completed=1)
restore_settings() {
    rm -f "$STATE_DIR"/.cache_* 2>/dev/null
    restore_display
    local v
    v=$(orig_val ble_scan);   [ -n "$v" ] && sput global ble_scan_always_enabled  "$v"
    v=$(orig_val wifi_scan);  [ -n "$v" ] && sput global wifi_scan_always_enabled "$v"
    v=$(orig_val win_anim);   [ -n "$v" ] && sput global window_animation_scale     "$v"
    v=$(orig_val trans_anim); [ -n "$v" ] && sput global transition_animation_scale "$v"
    v=$(orig_val dur_anim);   [ -n "$v" ] && sput global animator_duration_scale    "$v"
    doze_restore
}

# Full restore to pre-module stock state (used by 'stock' profile)
restore_all() {
    restore_settings

    local v up dn g ex wb ra sw p0 p6 bg sysbg
    up=$(orig_val cpu_up);        [ -z "$up" ] && up=1000
    dn=$(orig_val cpu_down);      [ -z "$dn" ] && dn=1000
    g=$(orig_val gpu_up);         [ -z "$g"  ] && g=1010000
    ex=$(orig_val vm_expire);     [ -z "$ex" ] && ex=3000
    wb=$(orig_val vm_writeback);  [ -z "$wb" ] && wb=300
    ra=$(orig_val vm_ratio);      [ -z "$ra" ] && ra=20
    sw=$(orig_val vm_swap);       [ -z "$sw" ] && sw=100
    p0=$(orig_val cpu_max_p0);    [ -z "$p0" ] && p0=2000000
    p6=$(orig_val cpu_max_p6);    [ -z "$p6" ] && p6=2800000
    bg=$(orig_val cpuset_bg);     [ -z "$bg" ] && bg="0-3"
    sysbg=$(orig_val cpuset_sysbg); [ -z "$sysbg" ] && sysbg="0-5"
    apply_cpu "$up" "$dn"
    apply_cpu_caps "$p0" "$p6"
    apply_cpusets "$bg" "$sysbg"
    charge_bypass 0
    gpu_cap "$g"
    apply_vm "$ex" "$wb" "$ra" "$sw"
    for d in sda sdb sdc; do
        v=$(orig_val "ra_$d")
        [ -n "$v" ] && w "/sys/block/$d/queue/read_ahead_kb" "$v"
    done
    log "restore_all: settings+anim+doze+hw from snapshot"
}

# Release the contested nodes to their baseline values (state-scoped control, D1/M15).
# Used when leaving a throttling profile; never re-assert the tuned values while awake.
release_contested_shell() {
    local up dn bg sbg
    up=$(orig_val cpu_up);        [ -n "$up" ]  || up=1000
    dn=$(orig_val cpu_down);      [ -n "$dn" ]  || dn=1000
    bg=$(orig_val cpuset_bg);     [ -n "$bg" ]  || bg=0-3
    sbg=$(orig_val cpuset_sysbg); [ -n "$sbg" ] || sbg=0-5
    apply_cpu "$up" "$dn"
    apply_cpusets "$bg" "$sbg"
}

# Runtime profile matrix (NO screen_brightness_mode clobbering, NO live swapoff)
do_apply() {
    case "$1" in
        battery)
            sput system screen_off_timeout 30000
            sput system peak_refresh_rate 60.0
            sput global ble_scan_always_enabled 0
            sput global wifi_scan_always_enabled 0
            if [ -x "$BIN" ]; then
                "$BIN" apply_hw battery 2>/dev/null
            else
                apply_cpu 20000 500
                apply_cpu_caps 1400000 1800000
                apply_cpusets 0-1 0-2
                gpu_cap 700000
                apply_io 512
                apply_vm 6000 3000 25 100
            fi
            apply_anim 0.5
            doze_aggressive
            ;;
        balanced)
            restore_display
            if [ -x "$BIN" ]; then
                "$BIN" apply_hw balanced 2>/dev/null
            else
                release_contested_shell
                apply_cpu_caps 2000000 2800000
                gpu_cap 905000
                apply_io 1024
                apply_vm 3000 1500 20 100
            fi
            apply_anim 0.5
            doze_aggressive
            ;;
        performance)
            restore_display
            sput system peak_refresh_rate 120.1
            if [ -x "$BIN" ]; then
                "$BIN" apply_hw performance 2>/dev/null
            else
                release_contested_shell
                apply_cpu_caps 2000000 2800000
                gpu_cap 1010000
                apply_io 1024
                apply_vm 2000 1000 30 100
            fi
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
    log "effective applied: $1"
}

# Persisted selection (user action or script)
apply_profile() {
    if [ "$1" = "auto" ]; then
        echo auto > "$PROFILE_FILE"
        do_apply balanced
        log "profile: switched to auto (hybrid balanced primed)"
        return 0
    fi
    do_apply "$1" || return 1
    echo "$1" > "$PROFILE_FILE"
}
