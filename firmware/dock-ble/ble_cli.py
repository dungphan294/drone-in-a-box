#!/usr/bin/env python3
"""
BLE-клиент дока drone-in-a-box для macOS.

Протокол взят не «по памяти», а из исходников:
  - UUID и раскладка кадра:  drone-in-a-box-app/wire/.../DockGatt.kt
  - каноническая форма и HMAC: drone-in-a-box-app/wire/.../DockCrypto.kt
  - приём на стороне дока:    drone-in-a-box/firmware/drone_box/components/ble_link/ble_link.c
Все три описания совпадают, и это проверяется командой `selftest` по векторам
из wire/src/commonTest/.../DockCryptoTest.kt.

Установка:
  python3 -m pip install --user bleak

Проверка (без доков и без железа):
  python3 ble_cli.py selftest

Использование:
  python3 ble_cli.py scan                      # что видно рядом
  python3 ble_cli.py pair                      # забрать ключ (окно пары открыто на доке)
  python3 ble_cli.py status                    # текущее состояние
  python3 ble_cli.py watch                     # живой поток статуса
  python3 ble_cli.py cmd h                     # команда: h home, t top, + / - step,
                                               #          e extend, r retract, s STOP,
                                               #          0-9 скорость, d затухание
"""

from __future__ import annotations

import argparse
import hashlib
import hmac
import json
import os
import struct
import sys
import time
from pathlib import Path

# --- UUID из wire/DockGatt.kt -------------------------------------------------

SERVICE_UUID = "5f6d8c20-9a1e-4b7c-8d3f-1a2b3c4d5e01"
PAIRING_UUID = "5f6d8c20-9a1e-4b7c-8d3f-1a2b3c4d5e02"
PROVISION_UUID = "5f6d8c20-9a1e-4b7c-8d3f-1a2b3c4d5e03"
COMMAND_UUID = "5f6d8c20-9a1e-4b7c-8d3f-1a2b3c4d5e04"
STATUS_UUID = "5f6d8c20-9a1e-4b7c-8d3f-1a2b3c4d5e05"

CMD_PATH = "/ble/cmd"
PROVISION_PATH = "/ble/provision"

BLE_WRITE_HEADER = 8 + 32  # nonce(8, little-endian) + HMAC-SHA256(32)
AUTH_NONCE_MAX_SKIP = 1_000_000

STATE_DIR = Path(os.environ.get("DOCK_BLE_HOME", Path.home() / ".config" / "dock_ble"))
KEY_FILE = STATE_DIR / "key"
STATE_FILE = STATE_DIR / "state.json"


# --- криптография wire-формата -----------------------------------------------


def canonical_blob(method: str, path: str, payload: bytes, nonce: int) -> bytes:
    """Длина-префиксованная каноническая форма: "<len>:<bytes>" на каждое поле.

    Порядок полей: method, path, payload, nonce. Разделитель-склейка не годится:
    перестановка полей дала бы ту же подпись для другого запроса.
    """
    out = bytearray()
    for field in (method.encode(), path.encode(), payload, str(nonce).encode()):
        out += f"{len(field)}:".encode() + field
    return bytes(out)


def canonical(method: str, path: str, query: str, nonce: int) -> bytes:
    """HTTP-вариант: третье поле -- строка запроса, а не сырые байты."""
    return canonical_blob(method, path, query.encode(), nonce)


def ble_frame(key: bytes, path: str, payload: bytes, nonce: int) -> bytes:
    """Кадр подписанной записи: nonce(8 LE) || HMAC-SHA256(32) || payload."""
    sig = hmac.new(key, canonical_blob("BLE", path, payload, nonce), hashlib.sha256).digest()
    return struct.pack("<Q", nonce) + sig + payload


def selftest() -> int:
    """Проверка по векторам wire/src/commonTest/.../DockCryptoTest.kt.

    Эталон один на три реализации (Kotlin, C в firmware, этот Python), поэтому
    расхождение видно сразу и не всплывает потом как загадочный 401.
    """
    failures = []

    def check(name: str, got, want) -> None:
        ok = got == want
        print(f"{'ok  ' if ok else 'FAIL'}  {name}")
        if not ok:
            print(f"      получено: {got}\n      ожидалось: {want}")
            failures.append(name)

    check("sha256('')",
          hashlib.sha256(b"").hexdigest(),
          "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855")
    check("sha256('abc')",
          hashlib.sha256(b"abc").hexdigest(),
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad")
    check("hmac RFC 4231 case 1",
          hmac.new(bytes([0x0b] * 20), b"Hi There", hashlib.sha256).hexdigest(),
          "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7")

    check("canonical HTTP",
          canonical("POST", "/api/cmd", "c=e", 7).decode(),
          "4:POST8:/api/cmd3:c=e1:7")
    check("canonical BLE blob",
          canonical_blob("BLE", "/ble/provision", b"net\x00secret", 1).decode(),
          "3:BLE14:/ble/provision10:net\x00secret1:1")

    key = bytes.fromhex("01080f161d242b323940474e555c636a71787f868d949ba2a9b0b7bec5ccd3da")
    check("подпись HTTP",
          hmac.new(key, canonical("POST", "/api/cmd", "c=e", 100), hashlib.sha256).hexdigest(),
          "91083fa3f576614df26bee9058b0fd379924e0d21b5cd0e435faa43f7755ce1f")
    check("подпись BLE",
          hmac.new(key, canonical_blob("BLE", "/ble/provision", b"net\x00secret", 1),
                   hashlib.sha256).hexdigest(),
          "8ce7472e7026ebffae8fb4271f18f4dcb4a8a9628c171dd55a9878e87fabc606")

    frame = ble_frame(bytes(32), CMD_PATH, b"e", 7)
    check("длина кадра команды", len(frame), BLE_WRITE_HEADER + 1)
    check("nonce в кадре (LE)", frame[0], 7)
    check("payload в кадре", frame[40:], b"e")

    # Nonce обязан быть рядом с маркером дока: иначе док отвергнет кадр как
    # replay (auth_nonce_acceptable: nonce <= high_water либо за пределом
    # AUTH_NONCE_MAX_SKIP). Проверяем счётчик клиента на временном хранилище.
    global STATE_DIR, KEY_FILE, STATE_FILE
    import tempfile
    saved = (STATE_DIR, KEY_FILE, STATE_FILE)
    with tempfile.TemporaryDirectory() as tmp:
        STATE_DIR = Path(tmp)
        KEY_FILE = STATE_DIR / "key"
        STATE_FILE = STATE_DIR / "state.json"
        first = next_nonce()
        second = next_nonce()
        synced = next_nonce(base=5000)
        STATE_DIR, KEY_FILE, STATE_FILE = saved
    check("первый nonce с единицы", first, 1)
    check("nonce растёт", second, 2)
    check("синхронизация с маркером дока", synced, 5001)

    print()
    if failures:
        print(f"Провалено проверок: {len(failures)}")
        return 1
    print("Все векторы совпали с эталоном из репозитория.")
    return 0


# --- хранение ключа и nonce --------------------------------------------------


def load_key(explicit: str | None) -> bytes:
    if explicit:
        key = bytes.fromhex(explicit.strip())
    elif KEY_FILE.exists():
        key = bytes.fromhex(KEY_FILE.read_text().strip())
    else:
        sys.exit(
            "Ключ не найден. Либо `pair` (окно пары открыто на доке), "
            "либо --key <64 hex>."
        )
    if len(key) != 32:
        sys.exit(f"Ключ должен быть 32 байта (64 hex), получено {len(key)}")
    return key


def save_key(key: bytes) -> None:
    STATE_DIR.mkdir(parents=True, exist_ok=True)
    KEY_FILE.write_text(key.hex())
    KEY_FILE.chmod(0o600)
    print(f"Ключ сохранён в {KEY_FILE}")


def load_state() -> dict:
    if not STATE_FILE.exists():
        return {}
    try:
        return json.loads(STATE_FILE.read_text())
    except json.JSONDecodeError:
        return {}


def save_state(state: dict) -> None:
    STATE_DIR.mkdir(parents=True, exist_ok=True)
    STATE_FILE.write_text(json.dumps(state, indent=2))


def next_nonce(base: int | None = None) -> int:
    """Nonce строго растёт и не уезжает далеко от маркера дока.

    Док отвергает nonce <= high_water и отвергает nonce, который опережает
    high_water больше чем на AUTH_NONCE_MAX_SKIP (1 000 000). Поэтому счётчик
    держим рядом с маркером дока: base берётся из GET /api/nonce (см. --nonce-base),
    а локальный счётчик -- чтобы не отправлять один и тот же nonce дважды.

    Важно: стартовать от времени (epoch) нельзя -- такой nonce уехал бы далеко
    за предел пропуска и был бы отвергнут. Отсюда и счёт с единицы.
    """
    state = load_state()
    used = int(state.get("nonce", 0))
    nonce = used + 1
    if base is not None:
        nonce = max(nonce, int(base) + 1)
    state["nonce"] = nonce
    save_state(state)
    return nonce


# --- BLE (bleak) -------------------------------------------------------------


def bleak():
    try:
        from bleak import BleakClient, BleakScanner  # noqa: F401
    except ImportError:
        sys.exit("Нужен bleak:  python3 -m pip install --user bleak")
    return BleakClient, BleakScanner


async def find_device(prefix: str, address: str | None, timeout: float):
    _, BleakScanner = bleak()
    if address:
        return address
    devices = await BleakScanner.discover(timeout=timeout)
    matches = [d for d in devices if d.name and d.name.startswith(prefix)]
    if not matches:
        sys.exit(f"Не найдено BLE-устройств с именем '{prefix}*'. `scan` покажет, что рядом.")
    if len(matches) > 1:
        print(f"Найдено {len(matches)} устройств, беру первое:", file=sys.stderr)
        for d in matches:
            print(f"  {d.name}  {d.address}  rssi={d.rssi}", file=sys.stderr)
    return matches[0].address


async def run(args):
    BleakClient, _ = bleak()
    address = await find_device(args.name_prefix, args.addr, args.scan_timeout)

    async with BleakClient(address) as client:
        if args.command == "status":
            raw = await client.read_gatt_char(STATUS_UUID)
            print(raw.decode(errors="replace"))

        elif args.command == "watch":
            def on_notify(_sender, data: bytearray) -> None:
                try:
                    status = json.loads(data.decode())
                except (ValueError, UnicodeDecodeError):
                    print(data)
                    return
                print(f"level={status.get('level')} dir={status.get('dir')} "
                      f"speed={status.get('speed')} moving={status.get('moving')} "
                      f"| {status.get('event', '')}")

            await client.start_notify(STATUS_UUID, on_notify)
            print("Слушаю статус. Ctrl+C — выход.")
            while True:
                await asyncio_sleep(1)

        elif args.command == "cmd":
            key = load_key(args.key)
            payload = args.command_char.encode()
            nonce = next_nonce(args.nonce_base)
            frame = ble_frame(key, CMD_PATH, payload, nonce)
            await client.write_gatt_char(COMMAND_UUID, frame, response=True)
            print(f"Отправлено {payload.decode()!r} (nonce={nonce}, {len(frame)} байт)")
            raw = await client.read_gatt_char(STATUS_UUID)
            print(raw.decode(errors="replace"))

        elif args.command == "pair":
            raw = await client.read_gatt_char(PAIRING_UUID)
            key = bytes(raw)
            if len(key) != 32:
                sys.exit(f"Ожидалось 32 байта ключа, получено {len(key)}")
            save_key(key)

        elif args.command == "provision":
            key = load_key(args.key)
            payload = args.ssid.encode() + b"\x00" + args.password.encode()
            nonce = next_nonce(args.nonce_base)
            frame = ble_frame(key, PROVISION_PATH, payload, nonce)
            await client.write_gatt_char(PROVISION_UUID, frame, response=True)
            print(f"SSID {args.ssid} отправлен (nonce={nonce})")


async def asyncio_sleep(seconds: float) -> None:
    import asyncio
    await asyncio.sleep(seconds)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--name-prefix", default="dock-",
                        help="префикс BLE-имени дока (по умолчанию dock-)")
    parser.add_argument("--addr", help="адрес устройства (macOS: UUID из bleak)")
    parser.add_argument("--scan-timeout", type=float, default=5.0)
    parser.add_argument("--key", help="ключ 64 hex; иначе берётся из ~/.config/dock_ble/key")
    parser.add_argument("--nonce-base", type=int,
                        help="маркер дока из GET /api/nonce; nonce будет base+1")
    parser.add_argument("--ssid", default="")
    parser.add_argument("--password", default="")
    sub = parser.add_subparsers(dest="command", required=True)

    sub.add_parser("selftest", help="проверить криптографию по векторам репозитория")
    sub.add_parser("scan", help="показать BLE-устройства рядом")
    sub.add_parser("status", help="прочитать состояние")
    sub.add_parser("watch", help="поток состояния")
    p_frame = sub.add_parser("frame",
                              help="собрать подписанный BLE-кадр и напечатать hex")
    p_frame.add_argument("--key", dest="frame_key", required=True,
                         help="ключ 64 hex")
    p_frame.add_argument("--cmd", default="p", help="команда одной буквой")
    p_frame.add_argument("--nonce", type=int, default=1)
    p_frame.add_argument("--path", default=CMD_PATH)
    p_cmd = sub.add_parser("cmd", help="отправить команду")
    p_cmd.add_argument("command_char", help="одна буква: h t + - e r s 0-9 d p")
    sub.add_parser("pair", help="забрать ключ дока (окно пары должно быть открыто)")
    p_prov = sub.add_parser("provision", help="отправить SSID/пароль Wi-Fi")
    p_prov.add_argument("ssid")
    p_prov.add_argument("password")

    args = parser.parse_args()

    if args.command == "selftest":
        return selftest()

    if args.command == "frame":
        key = bytes.fromhex(args.frame_key)
        if len(key) != 32:
            parser.error("ключ должен быть 32 байта (64 hex)")
        payload = args.cmd.encode()
        print(ble_frame(key, args.path, payload, args.nonce).hex())
        return 0

    if args.command == "scan":
        _, BleakScanner = bleak()
        import asyncio

        async def scan():
            devices = await BleakScanner.discover(timeout=args.scan_timeout)
            for d in sorted(devices, key=lambda x: x.name or ""):
                if d.name:
                    print(f"{d.name:24s} {d.address}  rssi={d.rssi}")

        asyncio.run(scan())
        return 0

    if args.command == "cmd" and len(args.command_char) != 1:
        parser.error("команда -- это одна буква")

    import asyncio
    asyncio.run(run(args))
    return 0


if __name__ == "__main__":
    sys.exit(main())
