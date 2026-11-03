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

echo "[3/4] Running Python dry-run & verification gates..."
python3 "$ROOT_DIR/scripts/ai_runner.py" --dry-run >/dev/null
if [ -d "$ROOT_DIR/tests" ]; then
    python3 -m unittest discover -s "$ROOT_DIR/tests" -v
fi

echo "[4/4] Packaging KernelSU module ($ZIP_OUT)..."
rm -f "$ZIP_OUT"
(
    cd "$MOD_DIR"
    zip -r9 -q "$ZIP_OUT" \
        module.prop \
        customize.sh \
        post-fs-data.sh \
        service.sh \
        daemon.sh \
        action.sh \
        uninstall.sh \
        common.sh \
        _selftest.sh \
        ARCHITECTURE.md \
        DEFECTS.md \
        RULES.md \
        bin/pg_ctl \
        src/pg_ctl.c
)
echo "Build & packaging complete: $ZIP_OUT ($(du -h "$ZIP_OUT" | cut -f1))"

TARGET_DOWNLOAD="/storage/emulated/0/Download"
if [ -d "$TARGET_DOWNLOAD" ] && [ -w "$TARGET_DOWNLOAD" ]; then
    cp -f "$ZIP_OUT" "$TARGET_DOWNLOAD/"
    echo "Copied flashable zip to: $TARGET_DOWNLOAD/$(basename "$ZIP_OUT")"
fi
