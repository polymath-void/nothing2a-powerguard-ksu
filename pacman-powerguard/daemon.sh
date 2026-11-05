#!/system/bin/sh
# PowerGuard v2.0 auto daemon launcher
# Hands off directly via exec to the zero-fork, zero-JVM native C daemon (pg_ctl daemon).

MODDIR=${0%/*}
BIN="$MODDIR/bin/pg_ctl"

if [ -x "$BIN" ]; then
    exec "$BIN" daemon "$MODDIR"
fi

# Fallback shell loop only if native binary is missing
. "$MODDIR/common.sh"
PIDFILE="$MODDIR/state/daemon.pid"
echo $$ > "$PIDFILE"
LAST=""

while :; do
    sleep 5
    MODE=$(cat "$PROFILE_FILE" 2>/dev/null || echo auto)
    [ "$MODE" != "auto" ] && { LAST=""; continue; }
    B=$(cat /sys/class/leds/lcd-backlight/brightness 2>/dev/null || echo 1)
    CHG=$(cat /sys/class/power_supply/usb/online 2>/dev/null || echo 0)
    if [ "$B" = "0" ]; then
        EFF=battery
    elif [ "$CHG" = "1" ]; then
        EFF=performance
    else
        EFF=balanced
    fi
    if [ "$EFF" != "$LAST" ]; then
        do_apply "$EFF"
        LAST="$EFF"
    fi
done
