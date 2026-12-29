OunceVault MTP — нативное приложение для macOS (Swift / AppKit + WKWebView)
===========================================================================

Это настоящее окно macOS: своя иконка в Dock, строка меню, без вкладки браузера.
Файлы и папки из Finder / с Рабочего стола перетаскиваются прямо в окно:
  - бросили в любое место окна  -> сразу загружается в открытую папку Switch 2;
  - бросили .nup на зону «Direct Install .nup» -> сразу начинается прямая установка;
  - бросили .nup на иконку в Dock -> прямая установка.
Никаких дополнительных кнопок и диалогов. Файлы читаются прямо с диска Mac
(по локальному пути), без передачи через браузер.

УСТАНОВКА (один раз, около 3–10 секунд):
Вариант 1 — Терминал, одна строка (из папки, где лежит OunceVault-MTP-Native-Mac.zip):
  cd ~/Downloads && rm -rf OunceVault-MTP-Native && unzip -oq OunceVault-MTP-Native-Mac.zip && cd OunceVault-MTP-Native && bash ./build_and_install.sh

Вариант 2 — двойной щелчок по «Install OunceVault MTP.command» в распакованной папке.

Скрипт компилирует Sources/main.swift компилятором Swift от Apple, ставит
«/Applications/OunceVault MTP.app» (или ~/Applications, если /Applications недоступна),
снимает карантин, подписывает ad-hoc и сразу запускает приложение.

Если компилятор Swift не установлен, скрипт сам откроет установку
«Command Line Tools» от Apple. Дождитесь её окончания и запустите установку ещё раз.

ПЕРВЫЙ ЗАПУСК:
Приложение само создаёт окружение Python в
~/Library/Application Support/OunceVault MTP/.venv и ставит pyusb (нужен интернет).
Пока идёт запуск, в окне виден экран «Запуск OunceVault MTP...».
При выходе (Cmd+Q или закрытие окна) фоновый сервер останавливается автоматически.
Журнал: ~/Library/Application Support/OunceVault MTP/app.log

ТРЕБОВАНИЯ: macOS 12 или новее, Python 3 (brew install python или python.org), libusb (brew install libusb).
