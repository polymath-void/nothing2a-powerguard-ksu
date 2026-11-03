#!/system/bin/sh
# PowerGuard auto daemon - drives effective profile when profile=="auto".
# Priority: thermal guard (with hysteresis) > charging > screen state > (manual mode ignores all).
# Sub-tick interval: 3s for fast wake responsiveness. Drift re-assert: 600s.

MODDIR=${0%/*}
. "$MODDIR/common.sh"

PIDFILE="$MODDIR/state/daemon.pid"
if [ -f "$PIDFILE" ]; then
    OLD=$(cat "$PIDFILE" 2>/dev/null)
    if [ -n "$OLD" ] && [ -d "/proc/$OLD" ]; then
        grep -q "daemon.sh" "/proc/$OLD/cmdline" 2>/dev/null && exit 0
    fi
fi
echo $$ > "$PIDFILE"

LAST=""
TICK=0
THERMAL_THROTTLED=0

while :; do
    sleep 3
    TICK=$((TICK + 1))

    MODE=$(cat "$PROFILE_FILE" 2>/dev/null || echo auto)
    if [ "$MODE" != "auto" ]; then
        LAST=""
        continue
    fi

    # Respect active AI runner session (prevents overriding AI clocks/governor)
    if [ -f "$MODDIR/state/ai_active" ]; then
        LAST="ai"
        continue
    fi

    # Read hardware state
    TEMP=$(cat /sys/class/power_supply/battery/temp 2>/dev/null)   # deci-C: 380=38.0C
    CHG=$(cat /sys/class/power_supply/usb/online 2>/dev/null)
    WAKE=$(dumpsys power 2>/dev/null | grep -m1 mWakefulness= | cut -d= -f2)

    # Thermal Hysteresis (Trip >= 41.0C, Clear <= 39.0C)
    if [ "$THERMAL_THROTTLED" = "1" ]; then
        if [ -n "$TEMP" ] && [ "$TEMP" -le 390 ]; then
            THERMAL_THROTTLED=0
            log "auto: thermal throttle cleared ($TEMP deci-C)"
        fi
    else
        if [ -n "$TEMP" ] && [ "$TEMP" -ge 410 ]; then
            THERMAL_THROTTLED=1
            log "auto: thermal throttle tripped ($TEMP deci-C)"
        fi
    fi

    if [ "$THERMAL_THROTTLED" = "1" ]; then
        EFF=battery
    elif [ "$CHG" = "1" ]; then
        EFF=performance
    elif [ "$WAKE" != "Awake" ]; then
        EFF=battery
    else
        EFF=balanced
    fi

    if [ "$EFF" != "$LAST" ]; then
        log "auto: ${LAST:-none} -> $EFF (chg=$CHG wake=$WAKE temp=$TEMP throt=$THERMAL_THROTTLED)"
        do_apply "$EFF"
        LAST=$EFF
    fi

    # Drift re-assert every 600s (200 ticks * 3s)
    if [ $((TICK % 200)) -eq 0 ] && [ -n "$LAST" ]; then
        do_apply "$LAST"
    fi
done
