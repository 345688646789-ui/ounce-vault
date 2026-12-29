#!/bin/bash
# Builds the native OunceVault MTP.app (Swift / AppKit + WKWebView) on this Mac,
# installs it into /Applications (or ~/Applications) and launches it.
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
APP_NAME="OunceVault MTP"
EXEC_NAME="OunceVaultMTP"

pause_if_tty() {
  if [ -t 0 ]; then
    echo ""
    read -r -p "Нажмите Enter, чтобы закрыть это окно..." _ || true
  fi
}

fail() {
  echo ""
  echo "ОШИБКА: $1"
  pause_if_tty
  exit 1
}

echo "=================================================="
echo "  OunceVault MTP — нативное приложение для macOS"
echo "=================================================="

if [ "$(uname -s)" != "Darwin" ]; then
  fail "Этот скрипт нужно запускать на Mac (macOS 12 или новее)."
fi

# ---- Swift compiler (Apple Command Line Tools / Xcode) -----------------------
if ! /usr/bin/xcrun --find swiftc >/dev/null 2>&1; then
  echo "Не найден компилятор Swift (swiftc)."
  echo "Открываю установку инструментов командной строки Apple (Command Line Tools)..."
  /usr/bin/xcode-select --install >/dev/null 2>&1 || true
  fail "Установите Command Line Tools в появившемся окне (кнопка «Установить»), дождитесь окончания установки и запустите этот скрипт ещё раз."
fi
SWIFTC="$(/usr/bin/xcrun --find swiftc)"
echo "Компилятор: $SWIFTC"

for f in "$HERE/Sources/main.swift" "$HERE/Resources/Info.plist" "$HERE/Resources/app/app_server.py" "$HERE/Resources/app/ui/index.html"; do
  [ -f "$f" ] || fail "Не найден файл: $f. Распакуйте архив заново."
done

# ---- destination -------------------------------------------------------------
if [ -d "/Applications" ] && [ -w "/Applications" ]; then
  DEST_DIR="/Applications"
else
  DEST_DIR="$HOME/Applications"
  mkdir -p "$DEST_DIR"
fi
APP="$DEST_DIR/$APP_NAME.app"

# Stop a running native copy before replacing it.
if /usr/bin/pgrep -x "$EXEC_NAME" >/dev/null 2>&1; then
  /usr/bin/osascript -e "tell application \"$APP_NAME\" to quit" >/dev/null 2>&1 || true
fi
/usr/bin/pkill -x "$EXEC_NAME" >/dev/null 2>&1 || true
sleep 0.5

# ---- compile into a staging bundle ------------------------------------------
STAGE="$(mktemp -d "${TMPDIR:-/tmp}/ovmtp-native.XXXXXX")"
trap 'rm -rf "$STAGE"' EXIT
NEW="$STAGE/$APP_NAME.app"
mkdir -p "$NEW/Contents/MacOS" "$NEW/Contents/Resources"

SDK="$(/usr/bin/xcrun --sdk macosx --show-sdk-path 2>/dev/null || true)"
ARCH="$(uname -m)"
TARGET="${ARCH}-apple-macosx12.0"
echo "SDK: ${SDK:-<default>} | Target: $TARGET"
echo "Компилирую Swift..."
START=$(date +%s)
SWIFTC_ARGS=(-swift-version 5 -O -target "$TARGET" -framework Cocoa -framework WebKit)
if [ -n "$SDK" ]; then
  SWIFTC_ARGS=(-sdk "$SDK" "${SWIFTC_ARGS[@]}")
fi
if ! /usr/bin/xcrun --sdk macosx swiftc "${SWIFTC_ARGS[@]}" \
      -o "$NEW/Contents/MacOS/$EXEC_NAME" "$HERE/Sources/main.swift"; then
  fail "Компиляция Swift не удалась (см. сообщения выше)."
fi
echo "Скомпилировано за $(( $(date +%s) - START )) с."

cp -p "$HERE/Resources/Info.plist" "$NEW/Contents/Info.plist"
if [ -f "$HERE/Resources/AppIcon.icns" ]; then
  cp -p "$HERE/Resources/AppIcon.icns" "$NEW/Contents/Resources/AppIcon.icns"
fi
rm -rf "$NEW/Contents/Resources/app"
mkdir -p "$NEW/Contents/Resources/app"
cp -Rp "$HERE/Resources/app/." "$NEW/Contents/Resources/app/"
find "$NEW" -name "__pycache__" -type d -prune -exec rm -rf {} + 2>/dev/null || true
find "$NEW" -name ".DS_Store" -delete 2>/dev/null || true
chmod 755 "$NEW/Contents/MacOS/$EXEC_NAME"
printf 'APPL????' > "$NEW/Contents/PkgInfo"

# ---- install -----------------------------------------------------------------
rm -rf "$APP"
mv "$NEW" "$APP"
/usr/bin/xattr -cr "$APP" 2>/dev/null || true
/usr/bin/codesign --force --deep --sign - "$APP" >/dev/null 2>&1 || echo "Предупреждение: не удалось подписать приложение (codesign)."
/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister -f "$APP" >/dev/null 2>&1 || true

echo ""
echo "Установлено: $APP"
echo "Запускаю..."
/usr/bin/open "$APP"
