#!/bin/bash
set -euo pipefail

DIR="$(cd "$(dirname "$0")" && pwd)"
cd "$DIR"

echo "=================================================="
echo "  OunceVault MTP для macOS -> Nintendo Switch 2"
echo "=================================================="

# 1. Найти Python 3
PY=""
for cand in /opt/homebrew/bin/python3 /usr/local/bin/python3 /usr/bin/python3 "$(command -v python3 || true)"; do
  if [ -n "$cand" ] && [ -x "$cand" ]; then
    PY="$cand"
    break
  fi
done
if [ -z "$PY" ]; then
  echo "Ошибка: Python 3 не найден. Установите его через: brew install python"
  read -r -p "Нажмите Enter для выхода..."
  exit 1
fi

# 2. Проверить libusb
HAS_LIBUSB=0
for p in /opt/homebrew/lib/libusb-1.0.dylib /usr/local/lib/libusb-1.0.dylib /opt/local/lib/libusb-1.0.dylib; do
  if [ -f "$p" ]; then
    HAS_LIBUSB=1
    break
  fi
done

if [ "$HAS_LIBUSB" -eq 0 ]; then
  echo "Библиотека libusb не найдена."
  BREW=""
  for b in /opt/homebrew/bin/brew /usr/local/bin/brew "$(command -v brew || true)"; do
    if [ -n "$b" ] && [ -x "$b" ]; then
      BREW="$b"
      break
    fi
  done
  if [ -n "$BREW" ]; then
    echo "Устанавливаю libusb через Homebrew ($BREW install libusb)..."
    "$BREW" install libusb || true
  else
    echo ""
    echo "Установите Homebrew и libusb одной командой в Терминале:"
    echo '  /bin/bash -c "$(curl -fsSL https://raw.githubusercontent.com/Homebrew/install/HEAD/install.sh)" && brew install libusb'
    echo ""
    read -r -p "Нажмите Enter для выхода..."
    exit 1
  fi
fi

# 3. Создать локальное .venv и установить pyusb при первом запуске
VENV="$DIR/.venv"
if [ ! -x "$VENV/bin/python" ]; then
  echo "Первый запуск: создаю окружение .venv..."
  "$PY" -m venv "$VENV"
fi
if ! "$VENV/bin/python" -c "import usb.core" >/dev/null 2>&1; then
  echo "Устанавливаю pyusb..."
  "$VENV/bin/pip" install --quiet --upgrade pip
  "$VENV/bin/pip" install --quiet pyusb
fi

# 4. Освободить USB от macOS PTPCamera (если запущен)
killall -9 PTPCamera >/dev/null 2>&1 || true

# 5. Запустить OunceVault MTP Web UI
echo "Запускаю OunceVault MTP..."
exec "$VENV/bin/python" "$DIR/app_server.py"
