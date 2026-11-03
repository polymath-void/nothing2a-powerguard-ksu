#!/system/bin/sh
# PowerGuard v1.4 self-test: regression assertions for hybrid C engine,
# separated snapshots, action.sh cycle, thermal hysteresis, and safe profile matrix.

case "$0" in
    */*) MODDIR="${0%/*}" ;;
    *)   MODDIR="." ;;
esac
. "$MODDIR/common.sh"

FAIL=0
ok()  { echo "PASS $1"; }
bad() { echo "FAIL $1 (want=$2 got=$3)"; FAIL=$((FAIL+1)); }
eq()  { g=$(eval "$3" 2>/dev/null); [ "$g" = "$2" ] && ok "$1" || bad "$1" "$2" "$g"; }

echo "=== STEP1: pg_ctl native binary test ==="
apply_cpu 1000 1000
gpu_cap 1010000
if [ -x "$BIN" ]; then
    eq "pg_ctl_exists" "true" "[ -x '$BIN' ] && echo true"
    g=$("$BIN" r /sys/module/ged/parameters/gpu_cust_upbound_freq 2>/dev/null)
    [ -n "$g" ] && ok "pg_ctl_read_gpu ($g)" || bad "pg_ctl_read_gpu" "non-empty" "$g"
else
    bad "pg_ctl_exists" "executable" "missing"
fi

echo "=== STEP2: separated snapshots ==="
rm -f "$ORIG_FILE" "$DOZE_ORIG" "$MODDIR/state/.hw_saved" "$MODDIR/state/.settings_saved"
save_orig_hw
eq "hw_marker_created" "true" "[ -f '$MODDIR/state/.hw_saved' ] && echo true"
save_orig_settings
eq "settings_marker_created" "true" "[ -f '$MODDIR/state/.settings_saved' ] && echo true"
eq "snapshot_entries" "18" "wc -l < $ORIG_FILE | tr -d ' '"
eq "snap_timeout" "600000" "grep ^timeout= $ORIG_FILE | cut -d= -f2"
eq "snap_peak" "120.1" "grep ^peak= $ORIG_FILE | cut -d= -f2"
eq "snap_cpu_up" "1000" "grep ^cpu_up= $ORIG_FILE | cut -d= -f2"

echo "=== STEP3: do_apply battery ==="
do_apply battery 2>&1 | sed 's/^/  /'
eq "timeout" "30000" "settings get system screen_off_timeout"
eq "peak" "60.0" "settings get system peak_refresh_rate"
eq "bright_mode" "1" "settings get system screen_brightness_mode"
eq "anim_trans" "0.5" "settings get global transition_animation_scale"
eq "anim_win" "0.5" "settings get global window_animation_scale"
eq "wifi_scan" "0" "settings get global wifi_scan_always_enabled"
eq "up_p0" "20000" "cat /sys/devices/system/cpu/cpufreq/policy0/sugov_ext/up_rate_limit_us"
eq "up_p6" "20000" "cat /sys/devices/system/cpu/cpufreq/policy6/sugov_ext/up_rate_limit_us"
eq "down_p0" "500" "cat /sys/devices/system/cpu/cpufreq/policy0/sugov_ext/down_rate_limit_us"
eq "down_p6" "500" "cat /sys/devices/system/cpu/cpufreq/policy6/sugov_ext/down_rate_limit_us"
eq "gpu_cap" "700000" "cat /sys/module/ged/parameters/gpu_cust_upbound_freq"
eq "ra_sda" "512" "cat /sys/block/sda/queue/read_ahead_kb"
eq "ra_sdb" "512" "cat /sys/block/sdb/queue/read_ahead_kb"
eq "ra_sdc" "512" "cat /sys/block/sdc/queue/read_ahead_kb"
eq "dirty_expire" "6000" "cat /proc/sys/vm/dirty_expire_centisecs"
eq "dirty_wb" "3000" "cat /proc/sys/vm/dirty_writeback_centisecs"
eq "dirty_ratio" "25" "cat /proc/sys/vm/dirty_ratio"
eq "doze_aggressive_pending" "60000" "device_config get device_idle idle_pending_to"
eq "doze_aggressive_inactive" "600000" "device_config get device_idle inactive_to"

echo "=== STEP4: do_apply ai profile ==="
do_apply ai 2>&1 | sed 's/^/  /'
eq "ai_cpu_up" "0" "cat /sys/devices/system/cpu/cpufreq/policy0/sugov_ext/up_rate_limit_us"
eq "ai_cpu_down" "10000" "cat /sys/devices/system/cpu/cpufreq/policy0/sugov_ext/down_rate_limit_us"
eq "ai_gpu_cap" "1010000" "cat /sys/module/ged/parameters/gpu_cust_upbound_freq"
eq "ai_vm_swap" "10" "cat /proc/sys/vm/swappiness"

echo "=== STEP5: doze_restore round-trip ==="
doze_restore
eq "doze_pending_back" "null" "device_config get device_idle idle_pending_to"

echo "=== STEP6: restore_all (stock entry return) ==="
restore_all
eq "timeout_back" "600000" "settings get system screen_off_timeout"
eq "peak_back" "120.1" "settings get system peak_refresh_rate"
eq "bright_back" "0" "settings get system screen_brightness_mode"
eq "anim_back" "1.0" "settings get global transition_animation_scale"
eq "wifi_back" "1" "settings get global wifi_scan_always_enabled"
eq "up_back" "1000" "cat /sys/devices/system/cpu/cpufreq/policy0/sugov_ext/up_rate_limit_us"
eq "up6_back" "1000" "cat /sys/devices/system/cpu/cpufreq/policy6/sugov_ext/up_rate_limit_us"
eq "gpu_back" "1010000" "cat /sys/module/ged/parameters/gpu_cust_upbound_freq"
eq "ra_sda_back" "1024" "cat /sys/block/sda/queue/read_ahead_kb"
eq "ra_sdb_back" "1024" "cat /sys/block/sdb/queue/read_ahead_kb"
eq "ra_sdc_back" "512" "cat /sys/block/sdc/queue/read_ahead_kb"
eq "dirty_back" "3000" "cat /proc/sys/vm/dirty_expire_centisecs"
eq "ratio_back" "20" "cat /proc/sys/vm/dirty_ratio"
eq "swap_back" "100" "cat /proc/sys/vm/swappiness"

echo "=== STEP7: apply_profile('auto') cycle test ==="
apply_profile auto
eq "auto_exit_code" "0" "echo $?"
eq "auto_profile_written" "auto" "cat $PROFILE_FILE"
# ensure balanced was primed
eq "balanced_gpu" "905000" "cat /sys/module/ged/parameters/gpu_cust_upbound_freq"

echo "=== STEP8: full action.sh cycle round-trip ==="
sh "$MODDIR/action.sh" >/dev/null
eq "action_after_auto" "battery" "cat $PROFILE_FILE"
sh "$MODDIR/action.sh" >/dev/null
eq "action_after_battery" "balanced" "cat $PROFILE_FILE"
sh "$MODDIR/action.sh" >/dev/null
eq "action_after_balanced" "performance" "cat $PROFILE_FILE"
sh "$MODDIR/action.sh" >/dev/null
eq "action_after_perf" "auto" "cat $PROFILE_FILE"

# reset to clean stock state
restore_all

echo "=== RESULT: FAIL=$FAIL ==="
exit $FAIL
