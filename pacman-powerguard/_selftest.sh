#!/system/bin/sh
# PowerGuard v2.3.1 — read-only self-test / health check (D-39 rewrite)
#
# Design rules for this file:
#   * It NEVER mutates state: no settings put, no device_config put, no sysfs write,
#     no deletion of the baseline or its markers.
#   * It can therefore run on a live, in-use device at any time.
#   * It reports WARN for conditions that are legitimately transient (baseline not yet
#     captured on a fresh boot) and FAIL only for real regressions.

case "$0" in
    */*) MODDIR="${0%/*}" ;;
    *)   MODDIR="." ;;
esac
BIN="$MODDIR/bin/pg_ctl"
PERSIST_DIR="/data/adb/pacman-powerguard"

FAIL=0
WARN=0
pass() { echo "PASS $1"; }
fail() { echo "FAIL $1${2:+ ($2)}"; FAIL=$((FAIL + 1)); }
warn() { echo "WARN $1${2:+ ($2)}"; WARN=$((WARN + 1)); }

echo "=== PowerGuard v2.3.1 self-test (read-only) ==="

# ---- 1. binary ---------------------------------------------------------------
if [ -x "$BIN" ]; then
    pass "binary executable"
    ver=$("$BIN" status "$MODDIR" 2>/dev/null | head -1)
    case "$ver" in
        *v2.3*) pass "version reported: $ver" ;;
        *) fail "version mismatch" "$ver" ;;
    esac
else
    fail "bin/pg_ctl missing or not executable"
fi

# ---- 2. daemon liveness + runtime state --------------------------------------
PIDFILE="$MODDIR/state/daemon.pid"
if [ -f "$PIDFILE" ]; then
    pid=$(cat "$PIDFILE" 2>/dev/null)
    if [ -n "$pid" ] && [ -d "/proc/$pid" ] && grep -q pg_ctl "/proc/$pid/cmdline" 2>/dev/null; then
        pass "daemon alive (pid $pid)"
    else
        fail "pidfile present but process is gone" "pid=$pid"
    fi
else
    fail "no daemon pidfile (daemon not running)"
fi

RT="$MODDIR/state/runtime"
if [ -s "$RT" ]; then
    pass "runtime state published"
    grep -q "bypass=" "$RT" && pass "runtime carries bypass flag" || fail "runtime missing bypass flag"
else
    fail "runtime state missing"
fi

# ---- 3. baseline integrity ---------------------------------------------------
if grep -q "^cpu_up=." "$PERSIST_DIR/orig.conf" 2>/dev/null; then
    pass "baseline contains cpu_up"
    grep -q "^snapshot_boot=" "$PERSIST_DIR/orig.conf" 2>/dev/null \
        && pass "baseline carries provenance" || warn "baseline has no snapshot_boot (pre-v2.2 file)"
else
    warn "baseline incomplete — will be re-captured before mutations on the next clean boot"
fi
grep -q "^cpu_down=\(500\|20000\|4000\)$" "$PERSIST_DIR/orig.conf" 2>/dev/null \
    && fail "baseline is poisoned (contains a PowerGuard tuned rate limit)" || pass "baseline not poisoned"

# ---- 4. doze ------------------------------------------------------------------
if [ -f "$PERSIST_DIR/.doze_state" ]; then
    case "$(cat "$PERSIST_DIR/.doze_state" 2>/dev/null)" in
        verified=*) pass "doze verified: $(cat "$PERSIST_DIR/.doze_state")" ;;
        *) warn "doze not verified: $(cat "$PERSIST_DIR/.doze_state")" ;;
    esac
else
    warn "doze state marker absent (feature never applied this boot)"
fi

# ---- 5. node contract (read-only: drift report only reads) --------------------
for pair in "sleep:16" "battery:16" "balanced:10" "performance:10"; do
    prof=${pair%%:*}
    want=${pair##*:}
    out=$("$BIN" drift "$prof" 2>/dev/null | tail -1)
    got=$(echo "$out" | sed -n 's/.*drift: \([0-9]*\)\/\([0-9]*\) differ.*/\2/p')
    if [ "$got" = "$want" ]; then
        pass "node contract $prof = $got"
    else
        fail "node contract $prof" "want=$want got=${got:-none}"
    fi
done

# ---- 6. charge invariant ------------------------------------------------------
# battery/disable must be 0 whenever the device is not plugged in.
chg=$(cat /sys/class/power_supply/usb/online 2>/dev/null)
dis=$(cat /sys/class/power_supply/battery/disable 2>/dev/null)
if [ "$chg" = "0" ] && [ "$dis" = "1" ]; then
    fail "stranded charge bypass while unplugged (battery/disable=1)"
elif [ "$dis" = "0" ]; then
    pass "charge bypass released (disable=0)"
else
    warn "charge bypass active (disable=${dis:-?}, charger=${chg:-?})"
fi

# ---- 7. control scope sanity --------------------------------------------------
out=$("$BIN" status "$MODDIR" 2>/dev/null)
case "$out" in
    *"control=caps-only"*|*"control=throttling"*) pass "control scope reported" ;;
    *) fail "status does not report control scope" ;;
esac
case "$out" in
    *"src="*) pass "screen-state source reported" ;;
    *) fail "status does not report screen-state source" ;;
esac

echo "=== RESULT: FAIL=$FAIL WARN=$WARN ==="
exit $FAIL
