#!/bin/bash
# Двойной щелчок: собирает и устанавливает нативное приложение OunceVault MTP.
cd "$(dirname "$0")" || exit 1
/bin/bash "./build_and_install.sh"
rc=$?
echo ""
read -r -p "Нажмите Enter, чтобы закрыть это окно..." _ || true
exit $rc
