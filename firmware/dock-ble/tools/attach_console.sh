#!/usr/bin/env bash
# attach_console.sh -- ждёт, пока приложение можно запустить, и присоединяется
# к его stdout, чтобы видеть трассировку BLE-адаптера прямо с телефона.
#
#   bash firmware/dock-ble/tools/attach_console.sh
#
# Установка через devicectl сбрасывает доверие бесплатного provisioning-профиля,
# поэтому приложение сначала надо поставить и запустить из Xcode (cmd+R).
# Скрипт просто ждёт, когда запуск станет возможным, и вешает консоль.

set -u

DEVICE_ID="1ED47C89-2B11-5EA9-9F9F-03AA4421111D"
BUNDLE_ID="com.dronebox.app.app"
DEADLINE=$(( $(date +%s) + 1800 ))

echo "Жду, когда приложение запустится (cmd+R в Xcode)..."

while [ "$(date +%s)" -lt "$DEADLINE" ]; do
  # Проверяем обычным запуском: он не висит и не блокирует.
  OUT=$(xcrun devicectl device process launch --device "$DEVICE_ID" "$BUNDLE_ID" 2>&1)
  if ! echo "$OUT" | grep -q "Unable to launch"; then
    echo "--- приложение запускается, цепляю консоль ---"
    sleep 1
    exec xcrun devicectl device process launch --console --device "$DEVICE_ID" "$BUNDLE_ID" 2>&1 \
      | grep --line-buffered -E "\[dock\]|rror|Unable|Refus|not permitted|auth"
  fi
  sleep 8
done

echo "Не дождался запуска за отведённое время."
exit 1
