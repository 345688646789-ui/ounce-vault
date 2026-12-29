#!/bin/bash
# Sync the Mac companion sources + icon into the self-contained "OunceVault MTP.app" bundle.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
APP="$HERE/OunceVault MTP.app"
DEST="$APP/Contents/Resources/app"
ICON_SRC="${ICON_SRC:-$HERE/../../icon.jpg}"

mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources" "$DEST/ui"
for f in app_server.py mtp_engine.py ov_mtp_cli.py requirements.txt; do
  cp -p "$HERE/$f" "$DEST/$f"
done
rm -rf "$DEST/ui"
mkdir -p "$DEST/ui"
cp -p "$HERE"/ui/* "$DEST/ui/"
find "$DEST" -name __pycache__ -type d -prune -exec rm -rf {} +
chmod 755 "$DEST/app_server.py" "$DEST/ov_mtp_cli.py"

if [ -f "$HERE/AppIcon.icns" ]; then
  cp -p "$HERE/AppIcon.icns" "$APP/Contents/Resources/AppIcon.icns"
elif [ -f "$ICON_SRC" ]; then
  python3 "$HERE/make_icns.py" "$ICON_SRC" "$APP/Contents/Resources/AppIcon.icns"
fi
chmod 755 "$APP/Contents/MacOS/OunceVaultMTP"
printf 'APPL????' > "$APP/Contents/PkgInfo"
echo "Synced sources into: $APP"
