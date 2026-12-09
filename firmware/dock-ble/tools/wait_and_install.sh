#!/usr/bin/env bash
# wait_and_install.sh -- ждёт готовую сборку и ставит приложение на телефон.
#
# Пока Xcode собирает iOS-приложение (первый линк Kotlin/Native под устройство
# идёт несколько минут), этот скрипт ждёт, пока сборка реально закончится
# и приложение будет подписано, затем ставит его на подключённый iPhone
# через devicectl и запускает.
#
#   bash firmware/dock-ble/tools/wait_and_install.sh
#
# Останавливается, если за 15 минут сборка не появилась.

set -u

DEVICE_ID="1ED47C89-2B11-5EA9-9F9F-03AA4421111D"   # Samsung A9
BUNDLE_ID="com.dronebox.app.app"
DERIVED="$HOME/Library/Developer/Xcode/DerivedData"
DEADLINE=$(( $(date +%s) + 900 ))

build_busy() {
  # Сборка идёт, если жив компилятор или линковщик Kotlin/Native.
  pgrep -f "konanc|clang\+\+" > /dev/null 2>&1
}

echo "Жду завершения сборки (до 15 минут)..."

APP=""
while [ "$(date +%s)" -lt "$DEADLINE" ]; do
  APP=$(find "$DERIVED" -path "*Debug-iphoneos/app.app" -maxdepth 6 -type d 2>/dev/null | head -1)
  if [ -n "$APP" ] && [ -f "$APP/app" ] && [ -f "$APP/embedded.mobileprovision" ] && ! build_busy; then
    if codesign -v "$APP" 2>/dev/null; then
      break
    fi
  fi
  sleep 5
done

if [ -z "$APP" ] || [ ! -f "$APP/app" ]; then
  echo "Сборка не появилась за отведённое время. Проверь Xcode вручную."
  exit 1
fi

if ! codesign -v "$APP" 2>/dev/null; then
  echo "Приложение собрано, но не подписано -- установка не пройдёт."
  echo "Обычно это значит, что Xcode не смог залогиниться в Apple ID."
  echo "Xcode -> Settings (cmd+, ) -> Accounts: войди заново, чтобы создать профиль."
  exit 2
fi

echo "Сборка готова и подписана: $APP"

echo "Устанавливаю на телефон..."
xcrun devicectl device install app --device "$DEVICE_ID" "$APP" 2>&1 | tail -6

echo "Запускаю..."
xcrun devicectl device process launch --device "$DEVICE_ID" "$BUNDLE_ID" 2>&1 | tail -6
