#!/usr/bin/env bash
# bluefy-check.sh -- проверка готовности к управлению доком с iPhone через Bluefy.
#
#   DOCK_KEY=<64 hex> bash firmware/dock-ble/tools/bluefy-check.sh
#
# DOCK_KEY is the key the board prints at boot. It is read from the environment and
# must never be committed. DOCKER and CA_DESKTOP can be overridden the same way.
#
# Ничего не меняет: только читает состояние и печатает, что вводить на телефоне.

set -u

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DOCK_BLE="$(cd "$HERE/.." && pwd)"

PORT="/dev/cu.usbserial-0001"
# The app repo (drone-in-a-box-app) is a separate repository; point DOCKER at its docker/ folder.
DOCKER="${DOCKER:-$DOCK_BLE/../../../drone-in-a-box-app/docker}"
CA_DESKTOP="${CA_DESKTOP:-$HOME/Desktop/dock-ca.crt}"
CA_DOCK="$DOCK_BLE/esp32_dock/tls/ca.crt"
CA_STAND="$DOCKER/tls/ca.crt"
KEY="${DOCK_KEY:-<DOCK_KEY: 64 hex, printed by the board at boot>}"

IP=$(ipconfig getifaddr en0 2>/dev/null || ipconfig getifaddr en1 2>/dev/null || echo "")
URL_HTTPS="https://$IP:8443/"
URL_HTTP="http://$IP:8080/"

echo "== 1. Плата =="
if [ -e "$PORT" ]; then
  echo "   OK: порт $PORT на месте"
else
  echo "   ПЛАТА НЕ ПОДКЛЮЧЕНА: нет $PORT (USB + питание)"
fi

echo
echo "== 2. Стенд на Mac =="
echo "   IP Mac сейчас: ${IP:-не найден}"
CODE_TLS=$(curl -s -o /dev/null -w "%{http_code}" --cacert "$CA_STAND" "$URL_HTTPS" 2>/dev/null || echo 000)
CODE_HTTP=$(curl -s -o /dev/null -w "%{http_code}" "$URL_HTTP" 2>/dev/null || echo 000)
CODE_CA=$(curl -s -o /dev/null -w "%{http_code}" "${URL_HTTP}ca.crt" 2>/dev/null || echo 000)
echo "   https $URL_HTTPS -> $CODE_TLS"
echo "   http  $URL_HTTP -> $CODE_HTTP"
echo "   CA по http      -> $CODE_CA  (файл ca.crt для установки на телефон)"
if [ "$CODE_TLS" != "200" ]; then
  echo "   ВНИМАНИЕ: сертификат не сошёлся с адресом (IP сменился)."
  echo "   Починить:  bash $DOCKER/tools/refresh_stand_cert.sh"
fi

echo
echo "== 3. CA (его же ставим на телефон) =="
if [ -f "$CA_DESKTOP" ] && [ -f "$CA_DOCK" ]; then
  A=$(shasum -a 256 "$CA_DESKTOP" | cut -d' ' -f1)
  B=$(shasum -a 256 "$CA_DOCK"    | cut -d' ' -f1)
  echo "   файл на десктопе: $CA_DESKTOP"
  if [ "$A" = "$B" ]; then
    echo "   OK: CA дока и CA стенда — один и тот же ($(echo "$A" | cut -c1-16)...)"
  else
    echo "   ВНИМАНИЕ: CA на десктопе и CA дока разные"
  fi
else
  echo "   НЕТ ФАЙЛА CA: $CA_DESKTOP"
fi

echo
echo "== 4. Ключ дока (64 hex, вставлять в поле Device key) =="
echo "   $KEY"
echo "   (этот же ключ док печатает при загрузке, 115200 бод)"

echo
echo "== 5. Что делать на iPhone =="
echo "   1) Выключить сотовые данные: Настройки -> Сотовые связи -> Сотовые данные выкл."
echo "   2) Остаться в домашней Wi-Fi (сеть 192.168.178.x)"
echo "   3) Bluefy -> $URL_HTTP"
echo "      (проверка, что страницы грузятся; CA качается отсюда же)"
echo "   4) Скачать CA: ${URL_HTTP}ca.crt -> Настройки -> Профиль загружен -> Установить"
echo "      -> Основные -> Об этом устройстве -> Доверие сертификатам -> включить 'Dock Dev CA'"
echo "   5) Bluefy -> $URL_HTTPS  (https: origin считается доверенным)"
echo "   6) Поле Device key -> чип 'Optional' -> вставить ключ из п.4"
echo "   7) Connect over Bluetooth -> выбрать dock-0b50"
echo
echo "   BOOT -- это кнопка на плате ESP32 (подписана BOOT или IO0, рядом с USB)."
echo "   Нажатие открывает окно выдачи ключа на 60 секунд. Она нужна только"
echo "   для варианта 'взять ключ по сети'; с вставленным ключом (п.6) не нужна."
echo
echo "== 6. Лог платы (проверить, что команды дошли) =="
echo "   python3 $DOCK_BLE/esp32_dock/tools/capture_log.py --selftest"
echo "   ждать: BLE:   e -> ..."
