#!/system/bin/sh
# PowerGuard install script (v2.4)

ui_print "- PowerGuard v2.4 for Pacman (MT6886 / Dimensity 7200 Pro)"
ui_print "- Native C daemon: zero Java VM spawns on wake/sleep; verified sysfs writes"
ui_print "- Charge state machine: IDLE/HOLD/FULL_OVERRIDE/THERMAL_BYPASS + invariant checks"
ui_print "- State-scoped CPU control; flock single instance; degraded-thermal fail-safe"
ui_print "- Protection: Zero auto-brightness clobbering, persistent stock snapshots"
ui_print "- Default: AUTO mode (charging->perf, screen off/AOD->sleep, awake->balanced)"

set_perm_recursive "$MODPATH" 0 0 0755 0644
for f in common.sh service.sh post-fs-data.sh action.sh uninstall.sh daemon.sh _selftest.sh; do
    set_perm "$MODPATH/$f" 0 0 0755
done
if [ -f "$MODPATH/bin/pg_ctl" ]; then
    set_perm "$MODPATH/bin/pg_ctl" 0 0 0755
fi

mkdir -p /data/adb/pacman-powerguard "$MODPATH/state" "$MODPATH/logs" "$MODPATH/bin"
[ -f "/data/adb/pacman-powerguard/profile" ] || echo auto > "/data/adb/pacman-powerguard/profile"
[ -f "/data/adb/pacman-powerguard/charge.conf" ] || echo "on 80 75 actuator=none" > "/data/adb/pacman-powerguard/charge.conf"
