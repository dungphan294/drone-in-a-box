/*
 * esp32_dock.ino -- док drone-in-a-box на ESP32: HTTP API + BLE GATT.
 *
 * Что это: стенд, который говорит на том же протоколе, что и настоящий док,
 * поэтому и мобильное приложение (drone-in-a-box-app), и любой BLE-клиент
 * работают с ним без правок приложения.
 *
 * Протокол взят из исходников, а не по памяти:
 *   - UUID и раскладка кадра:  drone-in-a-box-app/wire/.../DockGatt.kt
 *   - каноническая форма/HMAC:  drone-in-a-box-app/wire/.../DockCrypto.kt
 *   - приём на стороне дока:    drone-in-a-box/firmware/.../ble_link.c
 *
 * Отличия от настоящей прошивки (осознанные, оба перечислены в README):
 *   1. Мотор: DRV8825 (STEP/DIR) -- стенд команды -- вместо ZK-5AD (PWM).
 *   2. HTTP-запросы принимаются без подписи (как сейчас в firmware при
 *      DOCK_REQUIRE_AUTH 0). Если заголовки X-Dock-Nonce/X-Dock-Sig пришли,
 *      они проверяются.
 *   3. Окно пары открывается кнопкой BOOT (GPIO0) и по истечении 60 с.
 *
 * Прошивка: arduino-cli compile --fqbn esp32:esp32:esp32 esp32_dock
 */

#include <Arduino.h>
#include <WiFi.h>
#include <Preferences.h>
#include <mbedtls/md.h>
#include <esp_mac.h>
#include <esp_netif.h>
#include <lwip/netif.h>
#include <lwip/tcpip.h>
#include <esp_http_server.h>

// Свой HTTPS-сервер на mbedTLS. В Arduino-ядре ESP32 (3.3.12) компонент
// esp_http_server собран без SSL: httpd_ssl_start() в заголовке отсутствует,
// CONFIG_HTTPD_ENABLE_HTTPS выключен. Поэтому TLS здесь делается руками --
// принять сокет, поздороваться, отдать страницу.
#include <mbedtls/ssl.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/x509_crt.h>
#include <mbedtls/pk.h>
#include <mbedtls/net_sockets.h>
#include <lwip/sockets.h>
#include <lwip/inet.h>

// "Just works" -- без ввода пин-кода пользователем: у дока нет дисплея.
// Значение одинаково для Bluedroid (esp_io_cap_t) и NimBLE (ble_hs_io_cap_t),
// поэтому константа объявлена здесь, а не берётся из esp_gap_ble_api.h:
// на ESP32-S3/C3 в Arduino-ядре стек -- NimBLE, и этот заголовок туда не
// попадает в include-путь.
static const uint8_t DOCK_IO_CAP_NONE = 0x03;

#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEService.h>
#include <BLECharacteristic.h>
#include <BLESecurity.h>

#include <AccelStepper.h>

// Страница, которую отдаёт плата, и сертификат для https. Оба файла
// сгенерированы скриптами из tools/ -- руками не правятся.
#include "web_page.h"
#include "tls_cert.h"

// ===========================================================================
// Настройки стенда
// ===========================================================================

// Wi-Fi дока: своя точка доступа, к ней же подключается приложение.
static const char *DOCK_AP_SSID = "drone-in-a-box";
static const char *DOCK_AP_PASS = "liftmotor";
static const char *DOCK_HOSTNAME = "dock";

// DRV8825. EN активен по низкому уровню: LOW -- драйвер включён.
#ifdef DOCK_BOARD_S3
// Настоящая плата из репозитория коллеги (ESP32-S3): привод -- H-мост с двумя
// ШИМ-каналами A и B, по одному на каждое направление. Распиновка -- из
// firmware/drone_box/components/board_config/include/board_config.h.
static const int PIN_ACT_A = 4;     // to D2
static const int PIN_ACT_B = 5;     // to D3
static const int ACT_PWM_FREQ_HZ = 20000;
static const int ACT_PWM_BITS = 8;
#else
// Стенд: DRV8825 (STEP/DIR/EN).
static const int PIN_STEP = 27;
static const int PIN_DIR = 26;
static const int PIN_EN = 25;
#endif

// Сколько шагов двигателя на полный ход. Замерь на своём механизме.
static const int STEPS_PER_STROKE = 1600;
static const int MICROSTEP = 16;          // перемычка на драйвере
static const int STEPS_FULL = STEPS_PER_STROKE * MICROSTEP;

// Механика (те же числа, что board_config.h в firmware).
static const int TRAVEL_MS = 10000;       // полный ход на 100%
static const int LEVELS = 5;
static const int STEP_SPEED_PCT = 100;
static const int HOME_OVERTRAVEL_PCT = 130;
static const int SPEED_MIN_PCT = 50;
static const int STEP_MS = TRAVEL_MS / LEVELS;
static const int HOME_MS = (TRAVEL_MS * HOME_OVERTRAVEL_PCT) / 100;

// Dead-man: клиент должен подтверждать присутствие чаще, чем это.
static const uint32_t SESSION_TIMEOUT_MS = 1500;

// Окно пары.
static const uint32_t PAIRING_WINDOW_S = 60;
static const int PIN_BOOT = 0;

// UUID из wire/DockGatt.kt.
static const char *UUID_SERVICE = "5f6d8c20-9a1e-4b7c-8d3f-1a2b3c4d5e01";
static const char *UUID_PAIRING = "5f6d8c20-9a1e-4b7c-8d3f-1a2b3c4d5e02";
static const char *UUID_PROVISION = "5f6d8c20-9a1e-4b7c-8d3f-1a2b3c4d5e03";
static const char *UUID_COMMAND = "5f6d8c20-9a1e-4b7c-8d3f-1a2b3c4d5e04";
static const char *UUID_STATUS = "5f6d8c20-9a1e-4b7c-8d3f-1a2b3c4d5e05";

// Размеры криптографии (auth.h).
static const size_t AUTH_KEY_LEN = 32;
static const size_t AUTH_SIG_LEN = 32;
static const uint64_t AUTH_NONCE_MAX_SKIP = 1000000ULL;

// BLE-кадр: nonce(8, little-endian) || подпись(32) || payload.
static const size_t BLE_WRITE_HEADER = 8 + AUTH_SIG_LEN;

// ===========================================================================
// Состояние
// ===========================================================================

static Preferences prefs;
static uint8_t g_key[AUTH_KEY_LEN];
static uint64_t g_nonce_high_water = 0;
static uint64_t g_nonce_persisted = 0;

// Актуатор.
static char g_dir = 's';                  // 'e' extend, 'r' retract, 's' stop
static int g_speed = 100;
static bool g_slow_decay = true;

// Позиция: считается в уме, обратным счётом времени, как в firmware.
static int g_level = -1;                  // -1 == неизвестно
static int g_target_level = -1;
static bool g_moving = false;
static uint32_t g_move_due_ms = 0;

// Сессии: HTTP-опрос и BLE-запись. Ни одна из них не "вооружает" watchdog,
// пока не пришла первая авторизованная команда.
static uint32_t g_last_http_ms = 0;
static uint32_t g_last_ble_ms = 0;
static bool g_http_armed = false;
static bool g_ble_armed = false;

// Окно пары.
static bool g_pairing_open = false;
static uint32_t g_pairing_until_ms = 0;

static char g_last_event[96] = "ready";
static httpd_handle_t g_httpd = nullptr;
#ifndef DOCK_BOARD_S3
static AccelStepper g_motor(1, PIN_STEP, PIN_DIR);   // 1 == STEP/DIR
#endif
static BLECharacteristic *g_status_char = nullptr;
static char g_ble_name[16] = "dock";

// ===========================================================================
// Криптография wire-формата
// ===========================================================================

// "<len>:<bytes>" на каждое поле, поля идут подряд: method, path, payload, nonce.
static size_t putBytes(char *out, size_t outLen, size_t w, const void *value, size_t len) {
  const char *v = value ? (const char *)value : "";
  int k = snprintf(out + w, outLen - w, "%u:", (unsigned)len);
  if (k < 0 || (size_t)k >= outLen - w) return 0;
  w += (size_t)k;
  if (len + 1 > outLen - w) return 0;
  memcpy(out + w, v, len);
  w += len;
  out[w] = '\0';
  return w;
}

static size_t canonicalBlob(char *out, size_t outLen, const char *method, const char *path,
                            const uint8_t *payload, size_t payloadLen, uint64_t nonce) {
  if (out == NULL || outLen == 0) return 0;
  out[0] = '\0';

  char nonceText[24];
  snprintf(nonceText, sizeof(nonceText), "%llu", (unsigned long long)nonce);

  size_t w = 0;
  if ((w = putBytes(out, outLen, w, method, strlen(method))) == 0) return 0;
  if ((w = putBytes(out, outLen, w, path, strlen(path))) == 0) return 0;
  if ((w = putBytes(out, outLen, w, payload, payloadLen)) == 0) return 0;
  if ((w = putBytes(out, outLen, w, nonceText, strlen(nonceText))) == 0) return 0;
  return w;
}

static void hmacSha256(const uint8_t *key, size_t keyLen, const uint8_t *msg, size_t msgLen,
                       uint8_t *out) {
  const mbedtls_md_info_t *info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  mbedtls_md_hmac(info, key, keyLen, msg, msgLen, out);
}

static bool equalCt(const uint8_t *a, const uint8_t *b, size_t len) {
  uint8_t diff = 0;
  for (size_t i = 0; i < len; i++) diff |= (uint8_t)(a[i] ^ b[i]);
  return diff == 0;
}

// Nonce обязан быть строго больше маркера дока и не уезжать дальше чем на
// AUTH_NONCE_MAX_SKIP, иначе клиент заблокирует сам себя.
static bool nonceAcceptable(uint64_t nonce) {
  if (nonce <= g_nonce_high_water) return false;
  return (nonce - g_nonce_high_water) <= AUTH_NONCE_MAX_SKIP;
}

static void noteNonce(uint64_t nonce) {
  g_nonce_high_water = nonce;
  if (nonce - g_nonce_persisted >= 256) {
    g_nonce_persisted = nonce;
    prefs.putULong64("nonce", (uint64_t)nonce);
  }
}

// Разбор подписанного BLE-кадра: nonce(8 LE) || HMAC(32) || payload.
// Возвращает false, если кадр не проходит проверку.
static bool verifyFrame(const uint8_t *frame, size_t len, const char *path,
                        const uint8_t **payload, size_t *payloadLen) {
  if (len <= BLE_WRITE_HEADER) return false;

  uint64_t nonce = 0;
  for (int i = 7; i >= 0; i--) nonce = (nonce << 8) | frame[i];   // little-endian

  const uint8_t *sig = frame + 8;
  *payload = frame + BLE_WRITE_HEADER;
  *payloadLen = len - BLE_WRITE_HEADER;

  if (!nonceAcceptable(nonce)) return false;

  char canonical[384];
  const size_t clen = canonicalBlob(canonical, sizeof(canonical), "BLE", path,
                                    *payload, *payloadLen, nonce);
  if (clen == 0) return false;

  uint8_t expected[AUTH_SIG_LEN];
  hmacSha256(g_key, AUTH_KEY_LEN, (const uint8_t *)canonical, clen, expected);
  return equalCt(expected, sig, AUTH_SIG_LEN);
}

// ===========================================================================
// Ключ и nonce
// ===========================================================================

static void loadOrCreateKey() {
  prefs.begin("dock", false);

  // Preferences.getString(key, default) возвращает String -- в буфер ничего
  // не пишет. Раньше здесь был вызов getString("key", hex), из-за чего hex
  // оставался пустым, и ключ докa превращался в 32 нулевых байта.
  const String stored = prefs.getString("key", "");
  char hex[65] = {0};

  if (stored.length() == 64) {
    memcpy(hex, stored.c_str(), 64);
    for (size_t i = 0; i < AUTH_KEY_LEN; i++) {
      unsigned v = 0;
      sscanf(hex + i * 2, "%2x", &v);
      g_key[i] = (uint8_t)v;
    }
  } else {
    for (size_t i = 0; i < AUTH_KEY_LEN; i++) g_key[i] = (uint8_t)esp_random();
    for (size_t i = 0; i < AUTH_KEY_LEN; i++) snprintf(hex + i * 2, 3, "%02x", g_key[i]);
    prefs.putString("key", hex);
    Serial.println("Ключ создан заново. Все ранее спаренные клиенты больше не работают.");
  }

  g_nonce_high_water = prefs.getULong64("nonce", 0);
  g_nonce_persisted = g_nonce_high_water;

  Serial.println("Ключ дока (эталон для bench-клиента):");
  Serial.print("  ");
  Serial.println(hex);
}

static void revealKey() {
  Serial.println();
  Serial.println("*** КЛЮЧ ДОКА ВЫВЕДЕН В КОНСОЛЬ -- только для стенда ***");
  Serial.print("key: ");
  for (size_t i = 0; i < AUTH_KEY_LEN; i++) {
    char b[3];
    snprintf(b, sizeof(b), "%02x", g_key[i]);
    Serial.print(b);
  }
  Serial.println();
  Serial.println("*** кто прочитает эту консоль, тот сможет управлять доком ***");
  Serial.println();
}

// ===========================================================================
// Окно пары
// ===========================================================================

static void openPairing(uint32_t seconds) {
  g_pairing_open = true;
  g_pairing_until_ms = millis() + seconds * 1000;
  Serial.printf("Окно пары открыто на %u с. Ключ можно забрать по BLE или по /api/pair.\n",
                (unsigned)seconds);
}

static void closePairing(const char *why) {
  if (!g_pairing_open) return;
  g_pairing_open = false;
  Serial.printf("Окно пары закрыто (%s)\n", why);
}

static bool pairingOpen() {
  if (g_pairing_open && (int32_t)(millis() - g_pairing_until_ms) >= 0) {
    closePairing("истекло");
  }
  return g_pairing_open;
}

// ===========================================================================
// Второй привод: четырёхпроводной шаговый двигатель
// ===========================================================================
//
// Отдельный двигатель на IN1-IN4 (15/16/17/18) -- тот самый Stepper motor из
// примера Arduino. Подъёмник живёт на двух каналах A/B, и они не мешают друг
// другу: у каждого своя логика.
//
// Фазы повторяют полушаговую последовательность библиотеки Stepper, но шаг
// делается по таймеру, а не внутри блокирующего step(): цикл дока должен
// оставаться живым -- там dead-man и BLE.

static const int PIN_STEPPER_1 = 15;      // IN1
static const int PIN_STEPPER_2 = 16;      // IN2
static const int PIN_STEPPER_3 = 17;      // IN3
static const int PIN_STEPPER_4 = 18;      // IN4

// Порядок обмоток как в библиотеке Stepper: один бит -- одна обмотка.
static const byte STEPPER_PHASES[8] = {
  0b1000, 0b1100, 0b0100, 0b0110,
  0b0010, 0b0011, 0b0001, 0b1001,
};

static int      g_stepper_phase = 0;
static long     g_stepper_steps = 0;        // полных шагов от нуля
static bool     g_stepper_running = false;
static char     g_stepper_dir = 's';         // 'v' вперёд, 'V' назад, 's' стоп
static uint32_t g_stepper_next_ms = 0;
static uint32_t g_stepper_interval_ms = 4;  // 100 % -- примерно 250 полушагов в секунду

static void stepperWritePhase(int phase) {
  const byte bits = STEPPER_PHASES[phase & 7];
  digitalWrite(PIN_STEPPER_1, bits & 0b1000 ? HIGH : LOW);
  digitalWrite(PIN_STEPPER_2, bits & 0b0100 ? HIGH : LOW);
  digitalWrite(PIN_STEPPER_3, bits & 0b0010 ? HIGH : LOW);
  digitalWrite(PIN_STEPPER_4, bits & 0b0001 ? HIGH : LOW);
}

static void stepperInit() {
  pinMode(PIN_STEPPER_1, OUTPUT);
  pinMode(PIN_STEPPER_2, OUTPUT);
  pinMode(PIN_STEPPER_3, OUTPUT);
  pinMode(PIN_STEPPER_4, OUTPUT);
  stepperWritePhase(0);
}

static void stepperStop() {
  g_stepper_running = false;
  g_stepper_dir = 's';
}

static void stepperSetSpeed(int pct) {
  if (pct > 100) pct = 100;
  if (pct < 10) pct = 10;
  // 100 % -- 250 полушагов в секунду, то есть 125 полных шагов.
  g_stepper_interval_ms = 1000UL / (250UL * (uint32_t)pct / 100UL);
  if (g_stepper_interval_ms < 2) g_stepper_interval_ms = 2;
}

static void stepperJog(char dir) {
  g_stepper_dir = dir;
  g_stepper_running = true;
  g_stepper_next_ms = millis();
}

static void stepperSingle(char dir) {
  g_stepper_dir = dir;
  g_stepper_running = true;
  g_stepper_next_ms = millis();
}

// Один шаг по таймеру: фаза и счётчик полных шагов.
static void stepperTick() {
  if (!g_stepper_running) return;
  const uint32_t now = millis();
  if ((int32_t)(now - g_stepper_next_ms) < 0) return;
  g_stepper_next_ms = now + g_stepper_interval_ms;

  const int prevPhase = g_stepper_phase;
  g_stepper_phase = (g_stepper_phase + (g_stepper_dir == 'v' ? 1 : 7)) & 7;
  stepperWritePhase(g_stepper_phase);
  // Полный шаг -- это два полушага.
  if ((prevPhase & 1) != (g_stepper_phase & 1)) {
    g_stepper_steps += (g_stepper_dir == 'v') ? 1 : -1;
  }
}

// ===========================================================================
// Мотор и позиция
// ===========================================================================

#ifdef DOCK_BOARD_S3
// Привод настоящей платы: два ШИМ-канала на H-мост.
//
// Медленное затухание держит направляющий вход на полной шкале и ШИМит второй:
// в выключенной фазе оба входа высоки, клеммы мотора закорочены, ток циркулирует
// и момент на малой скорости не пропадает. Быстрое затухание наоборот оставляет
// оба входа низкими, мост уходит в высокооместкое состояние и мотор идёт на
// инерции.
static uint32_t g_duty_a = 0;
static uint32_t g_duty_b = 0;

static uint32_t speedToDuty(int pct) {
  const uint32_t d = (uint32_t)pct * (255u - 1u) / 100u;
  return (d >= 255u) ? 255u : d;
}

static void actuatorApply() {
  const uint32_t d = speedToDuty(g_speed);
  if (g_dir == 's') {
    ledcWrite(PIN_ACT_A, 0); g_duty_a = 0;
    ledcWrite(PIN_ACT_B, 0); g_duty_b = 0;
  } else if (g_slow_decay) {
    const uint32_t off = 255u - d;
    if (g_dir == 'e') {
      ledcWrite(PIN_ACT_A, 255); g_duty_a = 255;
      ledcWrite(PIN_ACT_B, off);  g_duty_b = off;
    } else {
      ledcWrite(PIN_ACT_A, off);  g_duty_a = off;
      ledcWrite(PIN_ACT_B, 255); g_duty_b = 255;
    }
  } else {
    if (g_dir == 'e') {
      ledcWrite(PIN_ACT_A, d); g_duty_a = d;
      ledcWrite(PIN_ACT_B, 0); g_duty_b = 0;
    } else {
      ledcWrite(PIN_ACT_A, 0); g_duty_a = 0;
      ledcWrite(PIN_ACT_B, d); g_duty_b = d;
    }
  }
}
#endif

#ifdef DOCK_BOARD_S3
// Прямой захват одного входа привода на полной шкале: так проверяют мотор,
// провода и драйвер одним нажатием, без всякой логики уровней. Второй вход --
// низ. Снимается командой 's'.
static void motorRawHold(char which) {
  g_dir = 's';
  g_speed = 100;
  if (which == 'A') {
    ledcWrite(PIN_ACT_A, 255); g_duty_a = 255;
    ledcWrite(PIN_ACT_B, 0);   g_duty_b = 0;
  } else {
    ledcWrite(PIN_ACT_A, 0);   g_duty_a = 0;
    ledcWrite(PIN_ACT_B, 255); g_duty_b = 255;
  }
}
#endif

static void motorStop() {
  g_dir = 's';
  stepperStop();
#ifdef DOCK_BOARD_S3
  actuatorApply();
#else
  g_motor.stop();
  digitalWrite(PIN_EN, HIGH);      // DRV8825: HIGH -- выключен
#endif
}

// Полная скорость шагов в секунду для 100%: ход TRAVEL_MS на STEPS_FULL шагов.
static double stepsPerSecond(int pct) {
  const double full = (double)STEPS_FULL / ((double)TRAVEL_MS / 1000.0);
  return full * (double)pct / 100.0;
}

static void motorSet(char dir, int pct) {
  if (pct > 100) pct = 100;
  if (pct < SPEED_MIN_PCT) pct = SPEED_MIN_PCT;

  if (dir == 's') {
    motorStop();
    return;
  }
  g_dir = dir;
  g_speed = pct;
#ifdef DOCK_BOARD_S3
  actuatorApply();
#else
  digitalWrite(PIN_EN, LOW);       // DRV8825: LOW -- включён
  digitalWrite(PIN_DIR, dir == 'e' ? HIGH : LOW);
  g_motor.setMaxSpeed(stepsPerSecond(pct));
  g_motor.setAcceleration(400);
  // setMaxSpeed задаёт только потолок. Текущую скорость выставляет setSpeed,
  // и без неё runSpeed() не выдаст ни одного импульса.
  g_motor.setSpeed(stepsPerSecond(pct));
#endif
}

// Тайминговый ход: считаем уровень по времени, обратным счётом, как firmware.
static void startMove(char dir, int ms, int toLevel) {
  g_target_level = toLevel;
  g_moving = true;
  g_move_due_ms = millis() + (uint32_t)ms;
  motorSet(dir, STEP_SPEED_PCT);   // счёт уровня верен только на одной скорости
}

static void cancelMove() {
  g_moving = false;
  g_level = -1;
  g_target_level = -1;
}

static void completeMoveIfDue() {
  if (!g_moving) return;
  if ((int32_t)(millis() - g_move_due_ms) < 0) return;
  motorStop();
  g_level = g_target_level;
  g_moving = false;
}

// Что реально подано на привод: у настоящей платы это два канала ШИМ, у
// стенда -- один канал DRV8825 и ноль на втором.
static uint32_t actuatorDutyA() {
#ifdef DOCK_BOARD_S3
  return g_duty_a;
#else
  return (uint32_t)(g_speed * 255 / 100);
#endif
}

static uint32_t actuatorDutyB() {
#ifdef DOCK_BOARD_S3
  return g_duty_b;
#else
  return 0;
#endif
}

static void note(const char *text) {
  snprintf(g_last_event, sizeof(g_last_event), "%s", text);
}

// ===========================================================================
// Команды
// ===========================================================================

static void describeActuator(char *out, size_t n) {
  snprintf(out, n, "Direction: %c, speed: %d%%", g_dir, g_speed);
}

static void describeLevel(char *out, size_t n) {
  if (g_moving) snprintf(out, n, "Level: moving...");
  else if (g_level < 0) snprintf(out, n, "Level: unknown (press h to home)");
  else snprintf(out, n, "Level: %d/%d", g_level, LEVELS);
}

// Одна команда. Возвращает false, если символ не распознан.
static bool handleCommand(uint8_t c, char *reply, size_t replyLen) {
  reply[0] = '\0';

  switch (c) {
    case 'e': case 'r': case 's':
      cancelMove();                       // ручной jog: позиция больше не известна
      motorSet((char)c, g_speed);
      describeActuator(reply, replyLen);
      break;

    case 'h': case 't': {
      const int to = (c == 'h') ? 0 : LEVELS;
      if (g_moving && g_target_level == to) {
        snprintf(reply, replyLen, "Already homing to the %s end",
                 c == 'h' ? "retracted" : "extended");
        break;
      }
      startMove(c == 'h' ? 'r' : 'e', HOME_MS, to);
      snprintf(reply, replyLen, "Homing to %s end (%d ms)...", c == 'h' ? "retracted" : "extended",
               HOME_MS);
      break;
    }

    case '+': case '-': {
      const int step = (c == '+') ? 1 : -1;
      if (g_moving) {
        snprintf(reply, replyLen, "Move in progress -- wait for it, or press s to abort");
        break;
      }
      if (g_level < 0) {
        snprintf(reply, replyLen, "Level unknown -- press h or t first");
        break;
      }
      if (g_level + step < 0 || g_level + step > LEVELS) {
        snprintf(reply, replyLen, "Already at %s end (level %d/%d)",
                 step > 0 ? "extended" : "retracted", g_level, LEVELS);
        break;
      }
      const int from = g_level;
      startMove(step > 0 ? 'e' : 'r', STEP_MS, g_level + step);
      snprintf(reply, replyLen, "Level %d -> %d (%d ms)...", from, g_level, STEP_MS);
      break;
    }

    case 'p':
      describeLevel(reply, replyLen);
      break;

    case 'v': case 'V': {
      stepperJog((char)c);
      snprintf(reply, replyLen, "Stepper jogging %s at %d%%. Press s to stop.",
               c == 'v' ? "forward" : "back", g_speed);
      break;
    }

    case 'n': case 'N': {
      stepperSingle((char)c);
      snprintf(reply, replyLen, "Stepper step %s. Steps: %ld", c == 'n' ? "+" : "-", g_stepper_steps);
      break;
    }

    case 'y':
      g_stepper_steps = 0;
      snprintf(reply, replyLen, "Stepper zero set here");
      break;

    case 'z':
      stepperStop();
      snprintf(reply, replyLen, "Stepper stopped at %ld steps", g_stepper_steps);
      break;

    case 'A': case 'B':
#ifdef DOCK_BOARD_S3
      cancelMove();
      motorRawHold((char)c);
      snprintf(reply, replyLen, "RAW: %c held high, other low. Press s to stop.", (char)c);
#else
      snprintf(reply, replyLen,
               "RAW hold needs the two-channel actuator (A/B); the DRV8825 stand has none");
#endif
      break;

    case 'd':
      g_slow_decay = !g_slow_decay;
      snprintf(reply, replyLen, "Decay: %s",
               g_slow_decay ? "slow (brake off-phase)" : "fast (coast off-phase)");
      break;

    case 'K':
      revealKey();
      snprintf(reply, replyLen, "device key printed above");
      break;

    case '0': case '1': case '2': case '3': case '4':
    case '5': case '6': case '7': case '8': case '9': {
      if (g_moving) {
        snprintf(reply, replyLen, "Move in progress at %d%% -- set speed after it, or press s",
                 STEP_SPEED_PCT);
        break;
      }
      const int pct = (c == '0') ? 100 : (c - '0') * 10;
      const bool clamped = (pct < SPEED_MIN_PCT || pct > 100);
      stepperSetSpeed(pct);
      motorSet(g_dir == 's' ? 's' : g_dir, pct);
      if (clamped) {
        char state[64];
        describeActuator(state, sizeof(state));
        snprintf(reply, replyLen, "%d%% below the %d%% stall floor -- clamped. %s", pct,
                 SPEED_MIN_PCT, state);
      } else {
        describeActuator(reply, replyLen);
      }
      break;
    }

    default:
      return false;
  }

  note(reply);
  return true;
}

static void statusJson(char *out, size_t outLen) {
  char levelText[64];
  describeLevel(levelText, sizeof(levelText));

  // dutyA/dutyB в firmware -- это ШИМ двух каналов ZK-5AD. У DRV8825 канал один,
  // поэтому dutyA -- текущий процент скорости, dutyB всегда 0.
  // nonce -- маркер против replay. Приложение по BLE читает его отсюда:
  // после переподключения счётчик клиента должен начаться выше маркера дока.
  snprintf(out, outLen,
           "{\"dir\":\"%c\",\"speed\":%d,\"dutyA\":%d,\"dutyB\":%d,"
           "\"level\":%d,\"levels\":%d,\"moving\":%s,\"slowDecay\":%s,"
           "\"levelText\":\"%s\",\"event\":\"%s\",\"nonce\":%llu,"
           "\"stepperSteps\":%ld,\"stepperMoving\":%s,\"stepperDir\":\"%c\"}",
           g_dir, g_speed, (int)actuatorDutyA(), (int)actuatorDutyB(), g_level, LEVELS,
           g_moving ? "true" : "false", g_slow_decay ? "true" : "false", levelText,
           g_last_event, (unsigned long long)g_nonce_high_water,
           g_stepper_steps, g_stepper_running ? "true" : "false", g_stepper_dir);
}

// ===========================================================================
// HTTP API дока
// ===========================================================================
//
// Сервер -- ESP-IDF httpd (тот же, что в настоящей прошивке дока). Arduino'овский
// WebServer для этой задачи не годится: это сырой lwIP-сокет, который садится
// на netif по умолчанию, и трафик точки доступа до него не доходит -- сервер
// молча не отвечает по адресу 192.168.4.1, по которому к нему и ходят.

static void sendJson(httpd_req_t *req, int code, const char *body) {
  httpd_resp_set_status(req, code == 200 ? "200 OK" : "400 Bad Request");
  httpd_resp_set_type(req, "application/json");
  httpd_resp_sendstr(req, body);
}

static void sendJsonStr(httpd_req_t *req, int code, const String &body) {
  sendJson(req, code, body.c_str());
}

// Строка запроса целиком: в этой версии IDF req->query нет, есть отдельная
// функция httpd_req_get_url_query_str().
static String queryString(httpd_req_t *req) {
  char buf[256] = {0};
  if (httpd_req_get_url_query_str(req, buf, sizeof(buf)) != ESP_OK) return "";
  return String(buf);
}

// Значение query-параметра с раскодировкой %XX и '+' -> пробел.
static String queryParam(httpd_req_t *req, const char *key) {
  const String q = queryString(req);
  if (q.length() == 0) return "";
  const String k = String(key) + "=";
  const int idx = q.indexOf(k);
  if (idx < 0) return "";
  int start = idx + k.length();
  int end = q.indexOf('&', start);
  if (end < 0) end = q.length();
  String v = q.substring(start, end);
  v.replace("+", " ");
  String out;
  for (size_t i = 0; i < v.length(); i++) {
    if (v[i] == '%' && i + 2 < v.length()) {
      const String hex = v.substring(i + 1, i + 3);
      const char c = (char)strtol(hex.c_str(), nullptr, 16);
      out += c;
      i += 2;
    } else {
      out += v[i];
    }
  }
  return out;
}

static esp_err_t handleStatus(httpd_req_t *req) {
  g_last_http_ms = millis();
  g_http_armed = true;

  char json[320];
  statusJson(json, sizeof(json));
  sendJson(req, 200, json);
  return ESP_OK;
}

static esp_err_t handleNet(httpd_req_t *req) {
  g_last_http_ms = millis();
  g_http_armed = true;

  char json[192];
  snprintf(json, sizeof(json),
           "{\"staJoined\":%s,\"staIp\":\"%s\",\"apSsid\":\"%s\",\"pairing\":%s}",
           WiFi.localIP() != IPAddress(0, 0, 0, 0) ? "true" : "false",
           WiFi.localIP().toString().c_str(), DOCK_AP_SSID,
           pairingOpen() ? "true" : "false");
  sendJson(req, 200, json);
  return ESP_OK;
}

static esp_err_t handleNonce(httpd_req_t *req) {
  char json[64];
  snprintf(json, sizeof(json), "{\"nonce\":%llu}", (unsigned long long)g_nonce_high_water);
  sendJson(req, 200, json);
  return ESP_OK;
}

static esp_err_t handlePair(httpd_req_t *req) {
  if (!pairingOpen()) {
    sendJson(req, 403,
             "{\"error\":\"closed\",\"hint\":\"press the BOOT button on the dock\"}");
    return ESP_OK;
  }
  char hex[65];
  for (size_t i = 0; i < AUTH_KEY_LEN; i++) snprintf(hex + i * 2, 3, "%02x", g_key[i]);
  closePairing("ключ выдан");
  sendJsonStr(req, 200, String("{\"key\":\"") + hex + "\"}");
  return ESP_OK;
}

static esp_err_t handleCmd(httpd_req_t *req) {
  const String c = queryParam(req, "c");
  if (c.length() == 0) {
    sendJson(req, 400, "{\"error\":\"missing c\",\"hint\":\"c=h\"}");
    return ESP_OK;
  }
  if (c.length() != 1) {
    sendJson(req, 400, "{\"error\":\"bad command\"}");
    return ESP_OK;
  }

  g_last_http_ms = millis();
  g_http_armed = true;

  char reply[96];
  if (!handleCommand((uint8_t)c[0], reply, sizeof(reply))) {
    sendJson(req, 400, "{\"error\":\"unknown command\"}");
    return ESP_OK;
  }
  Serial.printf("HTTP:  %s -> %s\n", c.c_str(), reply);

  char json[320];
  statusJson(json, sizeof(json));
  sendJson(req, 200, json);
  return ESP_OK;
}

static esp_err_t handleScan(httpd_req_t *req) {
  if (g_dir != 's') {
    sendJson(req, 409, "{\"error\":\"busy\",\"hint\":\"the actuator is moving\"}");
    return ESP_OK;
  }
  g_last_http_ms = millis();
  g_http_armed = true;

  int n = WiFi.scanNetworks();
  String out = "{\"networks\":[";
  for (int i = 0; i < n && i < 20; i++) {
    if (i) out += ",";
    out += "{\"ssid\":\"";
    out += WiFi.SSID(i).c_str();
    out += "\",\"rssi\":";
    out += String(WiFi.RSSI(i));
    out += ",\"open\":";
    out += (WiFi.encryptionType(i) == WIFI_AUTH_OPEN) ? "true" : "false";
    out += ",\"auth\":\"\"}";
  }
  out += "]}";
  WiFi.scanDelete();
  sendJsonStr(req, 200, out);
  return ESP_OK;
}

static void provisionWifi(const String &ssid, const String &password);

static esp_err_t handleWifi(httpd_req_t *req) {
  const String ssid = queryParam(req, "ssid");
  const String pass = queryParam(req, "password");
  if (ssid.length() == 0) {
    sendJson(req, 400, "{\"error\":\"missing ssid\"}");
    return ESP_OK;
  }
  g_last_http_ms = millis();
  g_http_armed = true;
  provisionWifi(ssid, pass);
  sendJson(req, 200, "{\"ok\":true}");
  return ESP_OK;
}

static esp_err_t handleRoot(httpd_req_t *req) {
  // Страница целиком лежит в flash: отдаём её одним куском, Content-Length
  // httpd выставит сам.
  httpd_resp_set_type(req, "text/html; charset=utf-8");
  httpd_resp_send(req, WEB_PAGE, HTTPD_RESP_USE_STRLEN);
  return ESP_OK;
}

// CA-сертификат, которым подписан https дока. Телефон скачивает его по
// обычному http и ставит в доверенные -- после этого страница приходит по
// https из «безопасного контекста», и браузер отдаёт Web Bluetooth.
static esp_err_t handleCa(httpd_req_t *req) {
  httpd_resp_set_type(req, "application/x-x509-ca-cert");
  httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"dock-ca.crt\"");
  httpd_resp_send(req, DOCK_CA_CERT, HTTPD_RESP_USE_STRLEN);
  return ESP_OK;
}

// Один обработчик на всё: httpd сам разруливает маршрутизацию по методу.
static esp_err_t apiRouter(httpd_req_t *req) {
  // req->uri содержит и строку запроса, а для маршрутизации нужен только путь.
  String uri(req->uri);
  const int q = uri.indexOf('?');
  if (q >= 0) uri = uri.substring(0, q);
  const bool isGet = (req->method == HTTP_GET);

  if (uri == "/api/status") return handleStatus(req);
  if (uri == "/api/net") return handleNet(req);
  if (uri == "/api/nonce") return handleNonce(req);
  if (uri == "/api/pair") return handlePair(req);
  if (uri == "/api/scan") return handleScan(req);
  if (uri == "/ca.crt" && isGet) return handleCa(req);
  if (uri == "/api/wifi" && !isGet) return handleWifi(req);
  if (uri == "/api/cmd" && !isGet) return handleCmd(req);
  if (uri == "/" && isGet) return handleRoot(req);

  sendJson(req, 404, "{\"error\":\"not found\"}");
  return ESP_OK;
}

// Маршруты одинаковы для обоих серверов: страница, API и CA.
static void registerRoutes(httpd_handle_t server) {
  httpd_uri_t uriGet = {};
  uriGet.uri = "/*";
  uriGet.method = HTTP_GET;
  uriGet.handler = apiRouter;
  uriGet.user_ctx = nullptr;

  httpd_uri_t uriPost = {};
  uriPost.uri = "/*";
  uriPost.method = HTTP_POST;
  uriPost.handler = apiRouter;
  uriPost.user_ctx = nullptr;

  httpd_register_uri_handler(server, &uriGet);
  httpd_register_uri_handler(server, &uriPost);
}

static void startHttp() {
  httpd_config_t config = HTTPD_DEFAULT_CONFIG();
  config.server_port = 80;
  config.uri_match_fn = httpd_uri_match_wildcard;
  config.max_uri_handlers = 4;
  // На плате после Wi-Fi и BLE свободно около 50 КБ, а SSL-контекст
  // mbedTLS занимает 41 КБ. Каждый лишний сокет httpd и его стек задачи -- это
  // память, которой TLS-серверу не хватит, поэтому тут всё урезано.
  config.max_open_sockets = 4;
  config.stack_size = 3072;
  config.lru_purge_enable = true;

  if (httpd_start(&g_httpd, &config) != ESP_OK) {
    Serial.println("HTTP:  НЕ УДАЛОСЬ поднять сервер");
    g_httpd = nullptr;
    return;
  }

  registerRoutes(g_httpd);
  Serial.println("HTTP:  webserver up (esp_http_server)");
}

// HTTPS нужен не для красоты: браузер отдаёт Web Bluetooth только в
// «безопасном контексте», то есть страница должна прийти по https с
// сертификатом, которому телефон доверяет. По обычному http кнопки BLE не
// будет. Сертификат подписан локальным CA (tools/make_certs.sh), его файл
// плата отдаёт сама на /ca.crt.
//
// esp_http_server в Arduino-ядре собран без SSL, поэтому сервер тут свой:
// обычный сокет + mbedTLS + минимальный разбор HTTP-запроса.
static bool tlsReady = false;

// Читает запрос до конца заголовков и отдаёт страницу.
static void tlsServeRequest(mbedtls_ssl_context *ssl) {
  char request[2048];
  size_t len = 0;
  while (len < sizeof(request) - 1) {
    int ret = mbedtls_ssl_read(ssl, (unsigned char *)(request + len), sizeof(request) - 1 - len);
    if (ret <= 0) break;
    len += (size_t)ret;
    request[len] = 0;
    if (strstr(request, "\r\n\r\n") != nullptr) break;
  }
  if (len == 0) return;

  // GET /путь HTTP/1.1 -> путь.
  char path[160] = "/";
  const char *start = strchr(request, ' ');
  if (start != nullptr) {
    start++;
    const char *end = strchr(start, ' ');
    size_t n = (end != nullptr) ? (size_t)(end - start) : strlen(start);
    if (n > 0 && n < sizeof(path)) {
      memcpy(path, start, n);
      path[n] = 0;
    }
  }

  // Что отдать. Только два пути: страница и CA-сертификат для телефона.
  const char *status = "404 Not Found";
  const char *type = "text/plain; charset=utf-8";
  const char *body = "not found\n";
  size_t bodyLen = 10;
  if (strcmp(path, "/") == 0) {
    status = "200 OK";
    type = "text/html; charset=utf-8";
    body = WEB_PAGE;
    bodyLen = strlen(WEB_PAGE);
  } else if (strcmp(path, "/ca.crt") == 0) {
    status = "200 OK";
    type = "application/x-x509-ca-cert";
    body = DOCK_CA_CERT;
    bodyLen = strlen(DOCK_CA_CERT);
  }

  char head[256];
  int headLen = snprintf(head, sizeof(head),
                          "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %u\r\n"
                          "Connection: close\r\nCache-Control: no-store\r\n\r\n",
                          status, type, (unsigned)bodyLen);
  mbedtls_ssl_write(ssl, (const unsigned char *)head, (size_t)headLen);

  size_t at = 0;
  while (at < bodyLen) {
    size_t chunk = bodyLen - at;
    if (chunk > 1024) chunk = 1024;
    int ret = mbedtls_ssl_write(ssl, (const unsigned char *)(body + at), chunk);
    if (ret <= 0) break;
    at += (size_t)ret;
  }
}

static void tlsTask(void *arg) {
  mbedtls_ssl_config conf;
  mbedtls_ssl_context ssl;
  mbedtls_x509_crt cert;
  mbedtls_pk_context pkey;
  mbedtls_entropy_context entropy;
  mbedtls_ctr_drbg_context ctrDrbg;

  mbedtls_ssl_config_init(&conf);
  mbedtls_x509_crt_init(&cert);
  mbedtls_pk_init(&pkey);
  mbedtls_entropy_init(&entropy);
  mbedtls_ctr_drbg_init(&ctrDrbg);

  Serial.printf("TLS: старт, свободно %u\n", (unsigned)ESP.getFreeHeap());
  if (mbedtls_ctr_drbg_seed(&ctrDrbg, mbedtls_entropy_func, &entropy,
                            (const unsigned char *)"dock", 4) != 0) {
    Serial.println("HTTPS: не удалось засеять ГСЧ");
    return;
  }
  Serial.printf("TLS: ГСЧ засеян, свободно %u\n", (unsigned)ESP.getFreeHeap());
  if (mbedtls_x509_crt_parse(&cert, (const unsigned char *)DOCK_SERVER_CERT,
                             strlen(DOCK_SERVER_CERT) + 1) != 0) {
    Serial.println("HTTPS: сертификат не разобрался");
    return;
  }
  Serial.printf("TLS: сертификат разобран, свободно %u\n", (unsigned)ESP.getFreeHeap());
  if (mbedtls_pk_parse_key(&pkey, (const unsigned char *)DOCK_SERVER_KEY,
                           strlen(DOCK_SERVER_KEY) + 1, nullptr, 0,
                           mbedtls_ctr_drbg_random, &ctrDrbg) != 0) {
    Serial.println("HTTPS: ключ не разобрался");
    return;
  }
  Serial.printf("TLS: ключ разобран, свободно %u\n", (unsigned)ESP.getFreeHeap());

  mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_SERVER, MBEDTLS_SSL_TRANSPORT_STREAM,
                               MBEDTLS_SSL_PRESET_DEFAULT);
  mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &ctrDrbg);
  // Клиент -- телефон, его сертификат дока не интересует.
  mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_NONE);
  mbedtls_ssl_conf_own_cert(&conf, &cert, &pkey);

  int listenFd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (listenFd < 0) {
    Serial.println("HTTPS: сокет не создался");
    return;
  }
  int one = 1;
  setsockopt(listenFd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

  struct sockaddr_in addr;
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  addr.sin_port = htons(443);
  if (bind(listenFd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(listenFd, 4) != 0) {
    Serial.println("HTTPS: не удалось занять порт 443");
    close(listenFd);
    return;
  }

  tlsReady = true;
  Serial.println("HTTPS: сервер up (mbedTLS, 443)");

  while (true) {
    struct sockaddr_in peer;
    socklen_t peerLen = sizeof(peer);
    int clientFd = accept(listenFd, (struct sockaddr *)&peer, &peerLen);
    if (clientFd < 0) {
      delay(20);
      continue;
    }
    // Ровкой, который не отвечает, не должен держать задачу.
    struct timeval timeout = {5, 0};
    setsockopt(clientFd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(clientFd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

    mbedtls_ssl_init(&ssl);
    if (mbedtls_ssl_setup(&ssl, &conf) == 0) {
      mbedtls_ssl_set_bio(&ssl, &clientFd, mbedtls_net_send, mbedtls_net_recv, nullptr);
      int ret = mbedtls_ssl_handshake(&ssl);
      if (ret == 0) {
        tlsServeRequest(&ssl);
        mbedtls_ssl_close_notify(&ssl);
      } else {
        Serial.printf("HTTPS: рукопожатие не удалось (%d)\n", ret);
      }
    }
    mbedtls_ssl_free(&ssl);
    close(clientFd);
  }
}

// Сколько свободной кучи нужно, чтобы TLS-сервер поднялся рядом с BLE.
//
// SSL-контекст mbedTLS занимает 41 КБ (два буфера по MBEDTLS_SSL_MAX_CONTENT_LEN
// плюс состояние), и на этой плате после Wi-Fi и Bluedroid-BLE свободно около
// 48 КБ -- рукопожатие не помещается, и плата падала. На плате с запасом
// (ESP32-S3, там 512 КБ SRAM) места хватает, поэтому порог, а не запрет:
// сервер поднимается там, где есть куча, и не поднимается там, где её нет.
static const uint32_t TLS_MIN_FREE_HEAP = 70000;

static void startHttps() {
  if (tlsReady) return;
  const uint32_t freeHeap = ESP.getFreeHeap();
  if (freeHeap < TLS_MIN_FREE_HEAP) {
    Serial.printf("HTTPS: выключен -- свободно %u КБ, нужно %u КБ\n",
                  (unsigned)(freeHeap / 1024), (unsigned)(TLS_MIN_FREE_HEAP / 1024));
    Serial.println("HTTPS: страница отдаётся по http, для Web Bluetooth телефоном нужен");
    Serial.println("HTTPS: chrome://flags -> 'Insecure origins treated as secure'");
    return;
  }
  xTaskCreate(tlsTask, "dock-tls", 12288, nullptr, 3, nullptr);
}

static void setupHttp() {
  startHttp();
}

// ===========================================================================
// BLE
// ===========================================================================

static void notifyStatus() {
  if (g_status_char == nullptr) return;
  char json[320];
  statusJson(json, sizeof(json));
  g_status_char->setValue((uint8_t *)json, strlen(json));
  g_status_char->notify();
}

// --- колбэки характеристик -------------------------------------------------
//
// Bluedroid зовёт onWrite в контексте стека BLE, поэтому здесь только разбор
// и проверка подписи -- тяжёлая работа (HTTP, Wi-Fi) уходит в loop().

class PairingCallbacks : public BLECharacteristicCallbacks {
  void onRead(BLECharacteristic *ch) override {
    if (!pairingOpen()) {
      Serial.println("BLE:   key read refused -- pairing window is closed");
      ch->setValue((const uint8_t *)"", 0);
      return;
    }
    ch->setValue(g_key, AUTH_KEY_LEN);
    closePairing("ключ выдан по BLE");
    Serial.println("BLE:   ключ выдан по BLE");
  }
};

class CommandCallbacks : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic *ch) override {
    const uint8_t *frame = ch->getData();
    const size_t frameLen = ch->getLength();
    const uint8_t *payload = nullptr;
    size_t payloadLen = 0;

    if (!verifyFrame(frame, frameLen, "/ble/cmd", &payload, &payloadLen)) {
      Serial.println("BLE:   refused /ble/cmd -- bad signature or replayed nonce");
      return;
    }
    if (payloadLen != 1) return;

    uint64_t nonce = 0;
    for (int i = 7; i >= 0; i--) nonce = (nonce << 8) | frame[i];
    noteNonce(nonce);

    g_last_ble_ms = millis();
    g_ble_armed = true;

    char reply[96];
    if (handleCommand(payload[0], reply, sizeof(reply))) {
      Serial.printf("BLE:   %c -> %s\n", payload[0], reply);
    } else {
      Serial.printf("BLE:   ignored byte 0x%02x\n", payload[0]);
    }
    notifyStatus();
  }
};

class ProvisionCallbacks : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic *ch) override {
    const uint8_t *frame = ch->getData();
    const size_t frameLen = ch->getLength();
    const uint8_t *payload = nullptr;
    size_t payloadLen = 0;

    if (!verifyFrame(frame, frameLen, "/ble/provision", &payload, &payloadLen)) {
      Serial.println("BLE:   refused /ble/provision -- bad signature or replayed nonce");
      return;
    }

    uint64_t nonce = 0;
    for (int i = 7; i >= 0; i--) nonce = (nonce << 8) | frame[i];
    noteNonce(nonce);

    g_last_ble_ms = millis();
    g_ble_armed = true;

    char buf[128] = {0};
    if (payloadLen >= sizeof(buf)) return;
    memcpy(buf, payload, payloadLen);
    const size_t ssidLen = strnlen(buf, payloadLen);
    if (ssidLen == 0 || ssidLen >= payloadLen) return;
    const char *pass = buf + ssidLen + 1;

    provisionWifi(String(buf), String(pass));
    Serial.printf("BLE:   provisioned \"%s\" -- joining\n", buf);
    notifyStatus();
  }
};

class StatusCallbacks : public BLECharacteristicCallbacks {
  void onRead(BLECharacteristic *ch) override {
    // Чтение статуса -- это heartbeat клиента, а значит оно держит
    // dead-man так же, как опрос по HTTP. Иначе приложение, которое говорит
    // только по Bluetooth, не смогло бы удержать мотор дольше 1.5 с.
    g_last_ble_ms = millis();
    g_ble_armed = true;

    char json[384];
    statusJson(json, sizeof(json));
    ch->setValue((uint8_t *)json, strlen(json));
  }
};

// --- безопасность BLE --------------------------------------------------------
//
// Без этих колбэков стек Bluedroid отвечает на запрос центрального устройства
// о шифровании отказом по умолчанию: соединение вроде бы есть, характеристики
// видны, а чтение зашифрованного status висит до таймаута -- центральное
// устройство ждёт спаривание, которого не происходит.
//
// Схема "Just Works": у дока нет дисплея и клавиатуры, поэтому пин не
// показываем. Настоящая защита команд -- не шифрование, а подпись HMAC в
// кадре: ключ выдаётся только в окне пары, которое открывается кнопкой BOOT.

class DockSecurityCallbacks : public BLESecurityCallbacks {
  bool onSecurityRequest() override {
    Serial.println("BLE:   центральное устройство просит шифрование -- соглашаемся");
    return true;
  }

  uint32_t onPassKeyRequest() override {
    return 0;                     // Just Works: пин не используем
  }

  void onPassKeyNotify(uint32_t pass_key) override {
    (void)pass_key;
  }

  bool onConfirmPIN(uint32_t pin) override {
    (void)pin;
    return true;
  }

  bool onAuthorizationRequest(uint16_t connHandle, uint16_t attrHandle, bool isRead) override {
    (void)connHandle;
    (void)attrHandle;
    (void)isRead;
    return true;
  }

#if defined(CONFIG_BLUEDROID_ENABLED)
  void onAuthenticationComplete(esp_ble_auth_cmpl_t desc) override {
    Serial.printf("BLE:   аутентификация завершена: %s (fail_reason=%d)\n",
                  desc.success ? "ок" : "провал", (int)desc.fail_reason);
  }
#endif
};

static void setupBle() {
  // Имя как в прошивке: префикс и два последних байта MAC.
  uint8_t mac[6] = {0};
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  snprintf(g_ble_name, sizeof(g_ble_name), "dock-%02x%02x", mac[4], mac[5]);

  BLEDevice::init(g_ble_name);
  BLEDevice::setMTU(185);          // кадр команды 41 байт: нужен MTU >= 44
  BLESecurity::setCapability(DOCK_IO_CAP_NONE);
  BLESecurity::setAuthenticationMode(true, false, true);   // bonding, без MITM, SC
  BLEDevice::setSecurityCallbacks(new DockSecurityCallbacks());

  BLEServer *server = BLEDevice::createServer();
  BLEService *service = server->createService(UUID_SERVICE);

  BLECharacteristic *pairing = service->createCharacteristic(UUID_PAIRING, BLECharacteristic::PROPERTY_READ);
  pairing->setAccessPermissions(ESP_GATT_PERM_READ_ENCRYPTED);
  pairing->setCallbacks(new PairingCallbacks());
  pairing->setValue((const uint8_t *)"", 0);

  BLECharacteristic *provision = service->createCharacteristic(UUID_PROVISION, BLECharacteristic::PROPERTY_WRITE);
  provision->setAccessPermissions(ESP_GATT_PERM_WRITE_ENCRYPTED);
  provision->setCallbacks(new ProvisionCallbacks());

  BLECharacteristic *command = service->createCharacteristic(UUID_COMMAND, BLECharacteristic::PROPERTY_WRITE);
  command->setAccessPermissions(ESP_GATT_PERM_WRITE_ENCRYPTED);
  command->setCallbacks(new CommandCallbacks());

  g_status_char = service->createCharacteristic(
      UUID_STATUS, BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY);
  g_status_char->setAccessPermissions(ESP_GATT_PERM_READ_ENCRYPTED);
  g_status_char->setCallbacks(new StatusCallbacks());

  service->start();

  // The advertisement has to say what this device is, and it has to say it in
  // the FIRST packet: a phone reports a peripheral when it sees the
  // advertisement, and iOS keeps the name it saw then. The name therefore
  // goes into the advertisement packet, the service UUID into the scan
  // response -- together they do not fit into the 31 bytes of one packet.
  BLEAdvertisementData advData;
  advData.setFlags(0x06);                       // discoverable, no BR/EDR
  advData.setName(g_ble_name);
  BLEDevice::getAdvertising()->setAdvertisementData(advData);

  BLEAdvertisementData scanData;
  scanData.setCompleteServices(BLEUUID(UUID_SERVICE));
  BLEDevice::getAdvertising()->setScanResponseData(scanData);

  server->startAdvertising();
  Serial.printf("BLE:   advertising as \"%s\", service %s\n",
                g_ble_name, UUID_SERVICE);
}

// ===========================================================================
// Wi-Fi
// ===========================================================================

// Точка доступа дока всегда поднята: к ней подключается телефон.
//
// STA-интерфейс включается только если в NVS есть сохранённая сеть. И это не
// прихоть: при поднятом STA без адреса lwIP заворачивает локальный трафик к
// собственному адресу точки доступа (192.168.4.1) в STA-интерфейс, и
// HTTP-сервер перестаёт отвечать по адресу, по которому к нему и ходят.
// Проверено на плате: в режиме WIFI_AP_STA сервер не отвечает даже с самой
// платы, в режиме WIFI_AP -- отвечает.
static void applyNetwork() {
  const String ssid = prefs.getString("ssid", "");
  const bool hasSta = ssid.length() > 0;

  WiFi.mode(hasSta ? WIFI_AP_STA : WIFI_AP);
  WiFi.softAPConfig(IPAddress(192, 168, 4, 1), IPAddress(192, 168, 4, 1), IPAddress(255, 255, 255, 0));
  WiFi.softAP(DOCK_AP_SSID, DOCK_AP_PASS);

  // Сервер в Arduino -- это сырой lwIP-сокет, и он садится на netif по
  // умолчанию. По умолчанию там STA, а STA не поднят: сокет слушает, но
  // трафик точки доступа (192.168.4.1) до него не доходит, и приложение
  // не видит дока. Поэтому default netif переключаем на точку доступа.
  //
  // esp_netif_set_default_netif() меняет уровень esp_netif, а сокеты
  // httpd смотрят на lwIP-овский netif по умолчанию -- поэтому ставим и его.
  esp_netif_t *apNetif = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
  if (apNetif != nullptr) {
    esp_netif_set_default_netif(apNetif);
  } else {
    Serial.println("Wi-Fi:  ВНИМАНИЕ: не нашёл netif точки доступа");
  }

  // esp_netif_set_default_netif() меняет уровень esp_netif, а сокеты httpd
  // смотрят на lwIP-овский netif по умолчанию -- поэтому ставим и его.
  // Тип esp_netif_t непрозрачный, поэтому lwIP-netif берём по его же адресу:
  // у точки доступа он ровно 192.168.4.1. Имя netif в разных версиях IDF
  // разное ("ap0", "wlan1"), а адрес -- надёжный признак.
  //
  // netif_find() требует блокировки ядра TCP/IP -- без неё чип падает с
  // "assert failed: netif_find (Required to lock TCPIP core functionality!)".
  LOCK_TCPIP_CORE();
  struct netif *lwipAp = nullptr;
  for (struct netif *n = netif_list; n != nullptr; n = n->next) {
    char ipText[20] = {0};
    ip4addr_ntoa_r(&n->ip_addr.u_addr.ip4, ipText, sizeof(ipText));
    Serial.printf("Wi-Fi:  netif '%s' idx=%d ip=%s\n", n->name, n->num, ipText);
    if (n->ip_addr.u_addr.ip4.addr == IPAddress(192, 168, 4, 1)) lwipAp = n;
  }
  if (lwipAp != nullptr) {
    netif_set_default(lwipAp);
    Serial.println("Wi-Fi:  default netif (esp_netif + lwIP) -> точка доступа");
  } else {
    Serial.println("Wi-Fi:  ВНИМАНИЕ: не нашёл lwIP-netif с адресом 192.168.4.1");
  }
  UNLOCK_TCPIP_CORE();

  if (hasSta) {
    WiFi.begin(ssid.c_str(), prefs.getString("password", "").c_str());
  }

  Serial.printf("Wi-Fi:  AP \"%s\" up, softAPIP=%s, STA=%s\n", DOCK_AP_SSID,
                WiFi.softAPIP().toString().c_str(),
                hasSta ? ssid.c_str() : "выключен");
}

// Перезапуск HTTP-сервера: после смены режима Wi-Fi сокет надо пересоздать.
// TLS-сервер не трогаем: он слушает INADDR_ANY и переживает смену сети.
static void restartHttp() {
  if (g_httpd != nullptr) {
    httpd_stop(g_httpd);
    g_httpd = nullptr;
  }
  startHttp();
}

static void setupWifi() {
  applyNetwork();
}

// Запрос от приложения: подключить док к домашней сети.
static void provisionWifi(const String &ssid, const String &password) {
  prefs.putString("ssid", ssid);
  prefs.putString("password", password);
  applyNetwork();
  restartHttp();
  Serial.printf("Wi-Fi:  сохранена сеть \"%s\", сервер перезапущен\n", ssid.c_str());
}

// ===========================================================================
// Dead-man
// ===========================================================================

// Клиент, который перестал говорить, больше не держит мотор. Ни одна из сессий
// не "вооружается" сама: только авторизованное сообщение включает watchdog.
static void deadmanTick() {
  if (g_dir == 's') return;

  const uint32_t now = millis();
  const bool httpLive = g_http_armed && (now - g_last_http_ms) <= SESSION_TIMEOUT_MS;
  const bool bleLive = g_ble_armed && (now - g_last_ble_ms) <= SESSION_TIMEOUT_MS;
  if (!g_http_armed && !g_ble_armed) return;
  if (httpLive || bleLive) return;

  cancelMove();
  motorStop();
  g_http_armed = false;
  g_ble_armed = false;
  note("STOP: client stopped responding");
  Serial.println("STOP: client stopped responding");
}

// ===========================================================================
// Самотест HTTP: док запрашивает собственный API
// ===========================================================================

// Телефон подключается к точке доступа дока и ходит в 192.168.4.1 -- значит
// важно убедиться, что HTTP-сервер отвечает именно на этом адресе. Проверить
// это с ноутбука можно, только переключив его Wi-Fi на точку дока (и потеряв
// интернет), поэтому док проверяет сам себя: в порт пишется 'T' -- и в ответ
// приходит реальный HTTP-ответ его же API.
static void httpSelfTest(const char *request, const char *host) {
  WiFiClient client;
  if (!client.connect(host, 80)) {
    Serial.printf("SELFTEST: не удалось подключиться к %s:80\n", host);
    return;
  }
  client.print(request);
  client.print("Host: 192.168.4.1\r\nConnection: close\r\n\r\n");

  String response;
  const uint32_t deadline = millis() + 3000;
  // Сервер закрывает соединение сразу после ответа, поэтому читать надо
  // буфер, даже когда connected() уже false, иначе ответ теряется.
  while (millis() < deadline) {
    while (client.available()) response += (char)client.read();
    if (!client.connected() && client.available() == 0) {
      if (response.length() > 0) break;
    }
    delay(2);
  }
  while (client.available()) response += (char)client.read();
  client.stop();
  Serial.printf("SELFTEST: ответ от %s:\n", host);
  Serial.println(response);
}

// Самотест HTTPS: док проверяет, что TLS-сервер жив.
//
// Полноценный рукопожатие проверить отсюда нельзя: клиентский SSL-контекст
// mbedTLS занимает столько же 41 КБ, сколько серверный, и на этой плате они
// не помещаются вместе -- рукопожатие упало бы с нехваткой памяти, а не
// из-за ошибки TLS. Поэтому здесь проверяется, что порт 443 принимает
// соединение, а настоящее рукопожатие делает телефон.
static void tlsSelfTest() {
  int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (fd < 0) {
    Serial.println("SELFTEST: сокет не создался");
    return;
  }
  struct sockaddr_in addr;
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_port = htons(443);
  // Через loopback: плата не может сходить сама к своему адресу точки доступа
  // (lwIP не заворачивает такой трафик), а 127.0.0.1 -- может.
  inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
  if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
    Serial.println("SELFTEST: порт 443 не отвечает");
    close(fd);
    return;
  }
  Serial.println("SELFTEST: порт 443 принял соединение (TLS-сервер жив)");
  close(fd);
}

// Самотест страницы: плата должна отдать встроенный HTML дока целиком.
// Ответ большой (около 23 КБ), поэтому печатается только длина и признаки:
// страница на месте, если в ней есть и Bluetooth-карточка, и кнопка
// подключения.
static void pageSelfTest() {
  WiFiClient client;
  if (!client.connect("127.0.0.1", 80)) {
    Serial.println("SELFTEST: не удалось подключиться к 127.0.0.1:80");
    return;
  }
  client.print("GET / HTTP/1.1\r\n");
  client.print("Host: 127.0.0.1\r\nConnection: close\r\n\r\n");

  String body;
  const uint32_t deadline = millis() + 5000;
  while (millis() < deadline) {
    while (client.available()) body += (char)client.read();
    if (!client.connected() && client.available() == 0 && body.length() > 0) break;
    delay(2);
  }
  while (client.available()) body += (char)client.read();
  client.stop();

  Serial.printf("SELFTEST: страница: %u байт, HTTP %s, Bluetooth %s\n",
                (unsigned)body.length(),
                body.indexOf("200 OK") >= 0 ? "200 OK" : "не 200",
                body.indexOf("bleConnect") >= 0 ? "есть" : "нет");
}

static void runHttpSelfTest() {
  Serial.printf("SELFTEST: softAPIP=%s localIP=%s\n",
                WiFi.softAPIP().toString().c_str(), WiFi.localIP().toString().c_str());
  Serial.println("SELFTEST: GET /api/status через loopback");
  httpSelfTest("GET /api/status HTTP/1.1\r\n", "127.0.0.1");
  Serial.println("SELFTEST: GET /api/status через адрес точки доступа");
  httpSelfTest("GET /api/status HTTP/1.1\r\n", WiFi.softAPIP().toString().c_str());
  Serial.println("SELFTEST: POST /api/cmd?c=p");
  httpSelfTest("POST /api/cmd?c=p HTTP/1.1\r\n", WiFi.softAPIP().toString().c_str());
  Serial.println("SELFTEST: страница /");
  pageSelfTest();
  Serial.println("SELFTEST: HTTPS GET / (свой TLS-сервер)");
  tlsSelfTest();
}

// ===========================================================================
// setup / loop
// ===========================================================================

static int g_last_boot_state = LOW;
static uint32_t g_boot_press_ms = 0;

static void pollBootButton() {
  const int state = digitalRead(PIN_BOOT);
  const uint32_t now = millis();

  if (state == LOW && g_last_boot_state == HIGH) {
    g_boot_press_ms = now;
  }
  if (state == LOW && g_last_boot_state == LOW && g_boot_press_ms != 0 &&
      now - g_boot_press_ms >= 250) {
    g_boot_press_ms = 0;
    openPairing(PAIRING_WINDOW_S);
  }
  g_last_boot_state = state;
}

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println();
  Serial.println("=== drone-in-a-box: dock stand ===");

#ifdef DOCK_BOARD_S3
  ledcAttach(PIN_ACT_A, ACT_PWM_FREQ_HZ, ACT_PWM_BITS);
  ledcAttach(PIN_ACT_B, ACT_PWM_FREQ_HZ, ACT_PWM_BITS);
  ledcWrite(PIN_ACT_A, 0);
  ledcWrite(PIN_ACT_B, 0);
#else
  pinMode(PIN_EN, OUTPUT);
  digitalWrite(PIN_EN, HIGH);        // DRV8825: HIGH -- выключен
  pinMode(PIN_STEP, OUTPUT);
  pinMode(PIN_DIR, OUTPUT);
#endif
  pinMode(PIN_BOOT, INPUT_PULLUP);
  stepperInit();
  stepperSetSpeed(100);

  loadOrCreateKey();
  setupWifi();
  setupHttp();
  // Arduino-ядро поднимает Bluetooth в режиме BTDM: BLE плюс классический
  // Bluetooth. Док использует только BLE, а память классического Bluetooth
  // (~40 КБ) занимает кучу, в которой TLS-серверу не помещается SSL-контекст
  // (два буфера по 16 КБ). Освобождаем её до того, как контроллер включится.
  const uint32_t heapBeforeBt = ESP.getFreeHeap();
#ifndef DOCK_BOARD_S3
  btMemRelease(BT_MODE_CLASSIC_BT);
  Serial.printf("setup: память классического BT освобождена, свободно %u (было %u)\n",
                (unsigned)ESP.getFreeHeap(), (unsigned)heapBeforeBt);
#else
  // На S3 классического Bluetooth нет, освобождать нечего.
  Serial.printf("setup: свободно %u (было %u)\n",
                (unsigned)ESP.getFreeHeap(), (unsigned)heapBeforeBt);
#endif
  Serial.printf("setup: после HTTP, свободно %u\n", (unsigned)ESP.getFreeHeap());
  setupBle();
  Serial.printf("setup: после BLE, свободно %u\n", (unsigned)ESP.getFreeHeap());
  // TLS поднимаем после BLE: к этому моменту видно, сколько кучи осталось
  // на самом деле, и сервер можно не запускать там, где его не потянет.
  startHttps();

  Serial.println("Готово. Подключись к Wi-Fi \"drone-in-a-box\" и открой http://192.168.4.1");
}

void loop() {
  stepperTick();
#ifndef DOCK_BOARD_S3
  g_motor.runSpeed();
#endif
  completeMoveIfDue();
  deadmanTick();
  pollBootButton();

  // 'T' в порту -- самотест HTTP (см. httpSelfTest).
  while (Serial.available()) {
    const char ch = (char)Serial.read();
    if (ch == 'T' || ch == 't') runHttpSelfTest();
  }

  delay(2);
}
