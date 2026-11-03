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

    # Read hardware state via fast C probe (pg_ctl) or sysfs fallback
    TEMP=""
    CHG=""
    SOC=""
    DISP=""
    if [ -x "$BIN" ]; then
        st=$("$BIN" poll_status 2>/dev/null)
        for kv in $st; do
            case "$kv" in
                TEMP=*) TEMP="${kv#TEMP=}" ;;
                CHG=*)  CHG="${kv#CHG=}" ;;
                SOC=*)  SOC="${kv#SOC=}" ;;
                DISP=*) DISP="${kv#DISP=}" ;;
            esac
        done
    else
        TEMP=$(cat /sys/class/power_supply/battery/temp 2>/dev/null)   # deci-C: 380=38.0C
        CHG=$(cat /sys/class/power_supply/usb/online 2>/dev/null)
        SOC=$(cat /sys/class/thermal/thermal_zone0/temp 2>/dev/null)   # milli-C: 45000=45.0C
        DISP=$(cat /sys/class/drm/card0-DSI-1/dpms 2>/dev/null)
    fi

    # Fast display state resolution without heavy dumpsys power overhead
    if [ "$DISP" = "On" ]; then
        WAKE="Awake"
    elif [ "$DISP" = "Off" ]; then
        WAKE="Asleep"
    else
        WAKE=$(dumpsys power 2>/dev/null | grep -m1 mWakefulness= | cut -d= -f2)
    fi

    # Multi-Zone Thermal Hysteresis:
    # Battery: Trip >= 41.0C (410 deci-C), Clear <= 39.0C (390 deci-C)
    # SoC Die: Trip >= 65.0C (65000 milli-C), Clear <= 55.0C (55000 milli-C)
    if [ "$THERMAL_THROTTLED" = "1" ]; then
        batt_cool=1
        soc_cool=1
        [ -n "$TEMP" ] && [ "$TEMP" -gt 390 ] && batt_cool=0
        [ -n "$SOC" ] && [ "$SOC" -gt 55000 ] && soc_cool=0
        if [ "$batt_cool" = "1" ] && [ "$soc_cool" = "1" ]; then
            THERMAL_THROTTLED=0
            log "auto: thermal throttle cleared (batt=$TEMP deci-C soc=$SOC milli-C)"
            charge_bypass 0
        fi
    else
        if [ -n "$TEMP" ] && [ "$TEMP" -ge 410 ]; then
            THERMAL_THROTTLED=1
            log "auto: thermal throttle tripped by battery ($TEMP deci-C)"
        elif [ -n "$SOC" ] && [ "$SOC" -ge 65000 ]; then
            THERMAL_THROTTLED=1
            log "auto: thermal throttle tripped by SoC die ($SOC milli-C)"
        fi
        # If charging while thermal throttled, trigger charge bypass to stop heat accumulation
        if [ "$THERMAL_THROTTLED" = "1" ] && [ "$CHG" = "1" ]; then
            charge_bypass 1
            log "auto: charge bypass engaged during thermal throttle"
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
