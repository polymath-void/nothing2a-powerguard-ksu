#!/system/bin/sh
# Restore ALL originals on uninstall (settings + anims + doze snapshot + hw stock)

MODDIR=${0%/*}
. "$MODDIR/common.sh"

PIDFILE="$MODDIR/state/daemon.pid"
if [ -f "$PIDFILE" ]; then
    PID=$(cat "$PIDFILE" 2>/dev/null)
    if [ -n "$PID" ] && [ -d "/proc/$PID" ]; then
        kill -15 "$PID" 2>/dev/null
        sleep 1
        [ -d "/proc/$PID" ] && kill -9 "$PID" 2>/dev/null
    fi
    rm -f "$PIDFILE"
fi

restore_all
rm -f /data/adb/ksu-perfbatt.log
log "uninstalled, daemon stopped, all originals restored"
