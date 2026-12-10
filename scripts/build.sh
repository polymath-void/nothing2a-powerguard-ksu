#!/data/data/com.termux/files/usr/bin/bash
# PowerGuard & HAMA-Eco Build, Verification & Packaging Script
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
MOD_DIR="$ROOT_DIR/pacman-powerguard"
SRC_C="$MOD_DIR/src/pg_ctl.c"
BIN_OUT="$MOD_DIR/bin/pg_ctl"

VERSION="$(grep '^version=' "$MOD_DIR/module.prop" | cut -d= -f2)"
ZIP_OUT="$ROOT_DIR/pacman-powerguard-${VERSION}.zip"

echo "[1/4] Compiling native Bionic C engine ($SRC_C -> $BIN_OUT)..."
mkdir -p "$MOD_DIR/bin" "$MOD_DIR/state"
clang -O3 -Wall -Wextra -Werror -fno-ident -Wl,--gc-sections -o "$BIN_OUT" "$SRC_C"
llvm-strip --strip-all "$BIN_OUT"
chmod 0755 "$BIN_OUT"

echo "[2/4] Validating shell scripts (sh -n)..."
for sh_file in "$MOD_DIR"/*.sh; do
    sh -n "$sh_file"
    chmod 0755 "$sh_file"
done

echo "[3/4] Running unit tests & regression gates..."
if [ -d "$ROOT_DIR/tests" ]; then
    python3 -m unittest discover -s "$ROOT_DIR/tests" -v
fi

echo "[3b/4] Engine logic + thermal hysteresis + cap assertion unit tests..."
TESTS_BIN="$ROOT_DIR/tests/.test_charge_machine"
clang -O1 -Wall -Wextra -Werror -Wno-unused-function \
    -I "$MOD_DIR/src" "$ROOT_DIR/tests/test_charge_machine.c" -o "$TESTS_BIN"
"$TESTS_BIN"
rm -f "$TESTS_BIN"

echo "[4/4] Packaging KernelSU module ($ZIP_OUT)..."
rm -f "$ZIP_OUT"
(
    cd "$MOD_DIR"
    FILES=(
        module.prop
        customize.sh
        post-fs-data.sh
        service.sh
        daemon.sh
        action.sh
        uninstall.sh
        common.sh
        _selftest.sh
        ARCHITECTURE.md
        DEFECTS.md
        RULES.md
        bin/pg_ctl
        src/pg_ctl.c
    )
    if command -v zip >/dev/null 2>&1; then
        zip -r9 -q "$ZIP_OUT" "${FILES[@]}"
    else
        python3 - "$ZIP_OUT" "${FILES[@]}" <<'PY'
import os, sys, zipfile
out, files = sys.argv[1], sys.argv[2:]
with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
    for f in files:
        zi = zipfile.ZipInfo.from_file(f, f)
        zi.external_attr = (os.stat(f).st_mode & 0xFFFF) << 16
        with open(f, "rb") as src:
            zf.writestr(zi, src.read())
PY
    fi
)
echo "Build & packaging complete: $ZIP_OUT ($(du -h "$ZIP_OUT" | cut -f1))"

TARGET_DOWNLOAD="/storage/emulated/0/Download"
if [ -d "$TARGET_DOWNLOAD" ] && [ -w "$TARGET_DOWNLOAD" ]; then
    cp -f "$ZIP_OUT" "$TARGET_DOWNLOAD/"
    echo "Copied flashable zip to: $TARGET_DOWNLOAD/$(basename "$ZIP_OUT")"
fi
