#!/usr/bin/env bash
# Генерирует локальный CA и сертификат платы.
#
# Зачем: браузер отдаёт Web Bluetooth только в «безопасном контексте» --
# страница должна прийти по https с сертификатом, которому телефон доверяет.
# CA один, сертификат можно перевыпустить, не трогая телефон.
#
# Ключи -- EC P-256: они на порядок меньше RSA и меньше едят память платы.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p tls
cd tls

if [ -f ca.crt ] && [ -f server.crt ]; then
  echo "сертификаты уже есть -- удали tls/, чтобы перевыпустить"
  exit 0
fi

echo "CA..."
openssl ecparam -name prime256v1 -genkey -noout -out ca.key
openssl req -x509 -new -key ca.key -sha256 -days 3650 -out ca.crt \
  -subj "/CN=Dock Dev CA/O=drone-in-a-box"

echo "сертификат платы..."
openssl ecparam -name prime256v1 -genkey -noout -out server.key
openssl req -new -key server.key -out server.csr -subj "/CN=dock.local"
openssl x509 -req -in server.csr -CA ca.crt -CAkey ca.key -CAcreateserial \
  -out server.crt -days 3650 -sha256 \
  -extfile <(printf 'subjectAltName=DNS:dock.local,DNS:drone-in-a-box,IP:192.168.4.1\nbasicConstraints=CA:FALSE\nkeyUsage=digitalSignature\nextendedKeyUsage=serverAuth\n')

rm -f server.csr ca.srl
chmod 600 ca.key server.key
echo "готово: tls/ca.crt (поставить на телефон), tls/server.crt + tls/server.key (в прошивку)"
