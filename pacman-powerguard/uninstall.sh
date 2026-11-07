#!/system/bin/sh
# Restore ALL originals on uninstall (settings + anims + doze snapshot)
#
# KernelSU runs uninstall.sh during post-fs-data of the NEXT boot:
#  - system_server is not up, so `settings` / `device_config` would silently fail here.
#  - sysfs/procfs are already kernel/init stock after the reboot, so NO hw writes are needed
#    (writing the snapshot now would only race init's own tunables).
#  - ksud deletes $MODDIR right after this script returns.
# => copy what the restore needs to a scratch dir and defer it to a detached worker
#    that waits for sys.boot_completed.

MODDIR=${0%/*}
PERSIST_DIR="/data/adb/pacman-powerguard"

# Runtime-uninstall safety: stop a live daemon if one exists
PIDFILE="$MODDIR/state/daemon.pid"
if [ -f "$PIDFILE" ]; then
    PID=$(cat "$PIDFILE" 2>/dev/null)
    if [ -n "$PID" ] && [ -d "/proc/$PID" ] && grep -q pg_ctl "/proc/$PID/cmdline" 2>/dev/null; then
        kill -15 "$PID" 2>/dev/null
        sleep 1
        [ -d "/proc/$PID" ] && kill -9 "$PID" 2>/dev/null
    fi
    rm -f "$PIDFILE"
fi

RDIR=/data/local/tmp/pg_uninstall
rm -rf "$RDIR"
mkdir -p "$RDIR/state"
cp "$MODDIR/common.sh" "$RDIR/" 2>/dev/null
if [ -d "$PERSIST_DIR" ]; then
    cp "$PERSIST_DIR/orig.conf" "$PERSIST_DIR/doze.orig" "$RDIR/state/" 2>/dev/null
else
    cp "$MODDIR/state/orig.conf" "$MODDIR/state/doze.orig" "$RDIR/state/" 2>/dev/null
fi

nohup /system/bin/sh -c '
    RDIR=/data/local/tmp/pg_uninstall
    until [ "$(getprop sys.boot_completed)" = "1" ]; do sleep 2; done
    sleep 8
    MODDIR="$RDIR"
    . "$RDIR/common.sh"

    # Verified restore (D-40): never delete the user baseline until the framework accepted it.
    want=$(orig_val timeout); [ -n "$want" ] || want=600000
    i=0; verified=0
    while [ "$i" -lt 5 ]; do
        i=$((i + 1))
        restore_settings
        got=$(settings get system screen_off_timeout 2>/dev/null)
        if [ "$got" = "$want" ]; then verified=1; break; fi
        echo "[$(date "+%F %T")] uninstall: restore not verified yet (want=$want got=$got attempt $i)" >> /data/adb/ksu-perfbatt.log
        sleep 10
    done

    if [ "$verified" = "1" ]; then
        echo "[$(date "+%F %T")] uninstall: restore verified, removing state" >> /data/adb/ksu-perfbatt.log
        rm -f /data/adb/ksu-perfbatt.log.old
        rm -rf /data/adb/pacman-powerguard "$RDIR"
    else
        echo "[$(date "+%F %T")] uninstall: restore UNVERIFIED — baseline kept at $RDIR for next boot" >> /data/adb/ksu-perfbatt.log
    fi
' </dev/null >/dev/null 2>&1 &
