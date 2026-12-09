#!/usr/bin/env bash
# Выпускает сертификат для Docker-стенда (страница приложения на MacBook).
#
# Зачем: Web Bluetooth в браузере работает только на https с доверенным
# сертификатом. Страницу приложения отдаёт MacBook, поэтому доверенный
# сертификат нужен ему -- тот же локальный CA, что и у дока.
#
# Сертификат выписывается на имя хоста MacBook (.local, через mDNS) и на текущий
# IP: имя переживает смену адреса, IP помогает, если mDNS не сработал.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p tls
cd tls

if [ -f stand.crt ] && [ -f stand.key ]; then
  echo "сертификат стенда уже есть -- удали tls/stand.*, чтобы перевыпустить"
  exit 0
fi

if [ ! -f ca.crt ]; then
  echo "нет CA -- сначала запусти tools/make_certs.sh"
  exit 1
fi

HOST="$(scutil --get LocalHostName 2>/dev/null || hostname)"
IP="$(ipconfig getifaddr en0 2>/dev/null || echo 127.0.0.1)"

echo "хост: ${HOST}.local, ip: ${IP}"
openssl ecparam -name prime256v1 -genkey -noout -out stand.key
openssl req -new -key stand.key -out stand.csr -subj "/CN=${HOST}.local"
openssl x509 -req -in stand.csr -CA ca.crt -CAkey ca.key -CAcreateserial \
  -out stand.crt -days 3650 -sha256 \
  -extfile <(printf "subjectAltName=DNS:${HOST}.local,DNS:localhost,IP:${IP},IP:127.0.0.1\nbasicConstraints=CA:FALSE\nkeyUsage=digitalSignature\nextendedKeyUsage=serverAuth\n")

rm -f stand.csr
chmod 600 stand.key
echo "готово: tls/stand.crt + tls/stand.key (в образ стенда), tls/ca.crt (поставить на телефон)"
