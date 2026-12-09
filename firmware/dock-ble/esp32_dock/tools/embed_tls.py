#!/usr/bin/env python3
"""Встраивает TLS-сертификат и ключ платы в заголовочный файл.

Сертификат подписан локальным CA: телефон ставит этот CA в доверенные, и
тогда страница дока приходит по https из «безопасного контекста» -- без этого
браузер не отдаёт Web Bluetooth.

Запуск:  python3 tools/embed_tls.py
"""

import pathlib
import sys

root = pathlib.Path(__file__).resolve().parent.parent
tls = root / "tls"

def read(name: str) -> str:
    path = tls / name
    if not path.exists():
        sys.exit(f"нет файла {path} -- сначала сгенерируй сертификаты (tools/make_certs.sh)")
    return path.read_text(encoding="utf-8")

cert = read("server.crt")
key = read("server.key")
ca = read("ca.crt")

if "BEGIN CERTIFICATE" not in cert or "PRIVATE KEY" not in key:
    sys.exit("server.crt / server.key выглядят не как PEM")

def literal(name: str, text: str) -> str:
    body = "".join(f'  "{line}\\n"\n' for line in text.strip().splitlines())
    return f"static const char {name}[] =\n{body};\n"

header = (
    "// Сгенерировано из tls/*.crt, tls/*.key -- руками не править.\n"
    "// python3 tools/embed_tls.py\n"
    "#pragma once\n"
    "\n"
    + literal("DOCK_SERVER_CERT", cert)
    + "\n"
    + literal("DOCK_SERVER_KEY", key)
    + "\n"
    + literal("DOCK_CA_CERT", ca)
)

out = root / "tls_cert.h"
out.write_text(header, encoding="utf-8")
print(f"{out.name}: сертификат {len(cert)} байт, ключ {len(key)} байт")
