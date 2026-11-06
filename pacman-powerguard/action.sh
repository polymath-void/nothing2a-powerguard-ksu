#!/system/bin/sh
# KernelSU Action Trigger: PowerGuard Cockpit & Dispatcher
# Runs the native C interactive cockpit with STDIN timeout and command dispatch.

MODDIR="${0%/*}"
BIN="$MODDIR/bin/pg_ctl"

if [ -x "$BIN" ]; then
    exec "$BIN" action "$@" "$MODDIR"
fi

# Shell fallback if native binary is unavailable
. "$MODDIR/common.sh"
CUR=$(cat "$PROFILE_FILE" 2>/dev/null || echo auto)
case "$CUR" in
    battery)     NEXT=balanced ;;
    balanced)    NEXT=performance ;;
    performance) NEXT=auto ;;
    *)           NEXT=battery ;;
esac

apply_profile "$NEXT"
echo "PowerGuard: $CUR -> $NEXT"
