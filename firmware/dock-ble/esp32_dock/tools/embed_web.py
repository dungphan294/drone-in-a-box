#!/usr/bin/env python3
"""Встраивает страницу дока в заголовочный файл для прошивки.

Страница -- одна на всех: firmware/drone_box/components/webserver/index.html в
репозитории drone-in-a-box. Стенд на ESP32 отдаёт тот же файл, что и настоящая
прошивка, чтобы UI и логика не расходились.

Запуск:  python3 tools/embed_web.py
"""

import pathlib
import sys

root = pathlib.Path(__file__).resolve().parent.parent
# Стенд лежит в firmware/dock-ble/esp32_dock, рядом с firmware/drone_box.
page = root.parent.parent / "drone_box" / "components" / "webserver" / "index.html"

if not page.exists():
    sys.exit(f"нет страницы {page}")

html = page.read_text(encoding="utf-8")

if ')HTML"' in html:
    sys.exit('в index.html нельзя использовать последовательность )HTML"')

header = (
    "// Сгенерировано из " + str(page.relative_to(root.parent.parent)) +
    " -- руками не править.\n"
    "// python3 tools/embed_web.py\n"
    "#pragma once\n"
    "\n"
    "static const char WEB_PAGE[] = R\"HTML(" + html + ")HTML\";\n"
)

out = root / "web_page.h"
out.write_text(header, encoding="utf-8")
print(f"{out.name}: {len(html)} байт страницы")
