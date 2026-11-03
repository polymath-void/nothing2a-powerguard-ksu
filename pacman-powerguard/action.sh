#!/system/bin/sh
# KSU Manager action button: battery -> balanced -> performance -> auto -> battery

MODDIR=${0%/*}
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
