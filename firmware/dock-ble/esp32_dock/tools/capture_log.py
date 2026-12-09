#!/usr/bin/env python3
"""Читает лог платы по USB-порту.

Плата сама проверяет HTTP по 'T' в порту: ответ приходит в тот же порт.
Скрипт открывает порт, перезагружает плату, (опционально) шлёт 'T' и
печатает всё, что плата написала.

Запуск:
    python3 tools/capture_log.py                  # только лог загрузки, 8 секунд
    python3 tools/capture_log.py --selftest       # плюс самотест HTTP, 30 секунд
    python3 tools/capture_log.py --no-reset --seconds 60
        # БЕЗ перезагрузки: для наблюдения за живой сессией. Обычный запуск
        # дёргает RTS и перезапускает плату, а это рвёт BLE-соединение и
        # обрывает управление приводом.
"""

import argparse
import pathlib
import sys
import time

try:
    import serial
except ImportError:
    sys.exit("нужен pyserial: python3 -m pip install pyserial")

PORT_CANDIDATES = sorted(pathlib.Path("/dev").glob("cu.usbserial-*"))


def pick_port() -> str:
    if PORT_CANDIDATES:
        return str(PORT_CANDIDATES[0])
    raise SystemExit("не найден порт /dev/cu.usbserial-* -- плата не подключена")


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default=None, help="порт платы (по умолчанию ищется сам)")
    ap.add_argument("--selftest", action="store_true", help="дополнительно отправить 'T'")
    ap.add_argument("--no-reset", action="store_true",
                    help="не перезагружать плату: для наблюдения за живой сессией")
    ap.add_argument("--seconds", type=float, default=8.0)
    args = ap.parse_args()

    port = args.port or pick_port()
    seconds = 30.0 if args.selftest else args.seconds

    s = serial.Serial(port, 115200, timeout=0.4)
    if not args.no_reset:
        # Плата на ESP32 перезагружается по RTS/DTR, а не по открытию порта.
        s.dtr = False
        s.rts = True
        time.sleep(0.12)
        s.rts = False
        time.sleep(0.8)

    buf = bytearray()
    end = time.time() + seconds
    sent = False
    while time.time() < end:
        if args.selftest and not sent and time.time() > end - seconds + 1.0:
            s.write(b"T")
            sent = True
        chunk = s.read(512)
        if chunk:
            buf += chunk
    s.close()
    print(buf.decode("utf-8", "replace"))


if __name__ == "__main__":
    main()
