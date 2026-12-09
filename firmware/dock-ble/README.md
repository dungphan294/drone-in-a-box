# Dock BLE: the Bluetooth link between the app and the dock

This repository holds the Bluetooth side of the Drone-in-a-Box project: the protocol
that the app and the dock speak over BLE, an Arduino firmware that turns an ESP32
into a dock, a command line client for a MacBook, and the tools that prove the
frame format on every side matches byte for byte.

The repositories next to this one:

| folder | what it is |
| --- | --- |
| `drone-in-a-box-app` (separate repository) | the application (Compose Multiplatform) plus the `docker/` stand |
| `../drone_box` | the dock firmware (ESP-IDF, ESP32-S3), in this repository |

---

## 1. What the app can and cannot do today

The application is Compose Multiplatform: one UI for Android, iOS, desktop and web.
The modules:

- `wire` is the canonical form, HMAC-SHA256 and the BLE frame. No dependencies.
- `client` holds `DockClient`, an HTTP client to the dock.
- `shared` holds `DockSession` (polling, commands, scan, Wi-Fi) and the screens.

**The part that matters for the Bluetooth question:**

- The **BLE transport is implemented in the application** for the web target
  (`wasmJs`): `client/.../DockLink.kt` is the shared transport interface,
  `webApp/.../BleJs.kt` is the bridge to Web Bluetooth, and
  `webApp/.../BleConnector.wasmJs.kt` signs the commands and polls the status.
  The "Connect over Bluetooth" button appears on the connection screen.
- The **BLE transport was added to the dock's own page**
  (`drone-in-a-box/firmware/drone_box/components/webserver/index.html`): the page
  now talks over the network *and* over Bluetooth.
- The transport was documented but not implemented before: `README-dock-app.md` said
  plainly that "`DockBle` is an `expect class` with no `actual` yet". The `actual` now
  exists for `wasmJs`. For Android and iOS there is still no `actual`.

The protocol is fixed in three places, and all three agree:

| what | where |
| --- | --- |
| UUIDs and frame layout | `drone-in-a-box-app/wire/.../DockGatt.kt` |
| canonical form and HMAC | `drone-in-a-box-app/wire/.../DockCrypto.kt` |
| the receiving side on the dock | `drone-in-a-box/firmware/drone_box/components/ble_link/ble_link.c` |

The test vectors that tie them together live in
`wire/src/commonTest/.../DockCryptoTest.kt`. The client in `ble_cli.py` is checked
against the same vectors with the `selftest` command. The signing in the dock's page
is checked separately: `node esp32_dock/tools/check_ble_frame.mjs` builds the frame
with the same code as the page and compares it byte for byte with the reference
`ble_cli.py frame`.

---

## 2. Running it on a MacBook

### 2.1 What is already installed (checked on this Mac)

| tool | state | comment |
| --- | --- | --- |
| Docker | 29.4.2 | the shortest way to get it running |
| Node | 23.11 | needed for the Kotlin JS/Wasm build |
| Xcode | 26.6 | if you go the iOS route |
| Java | 11 | Gradle 9.5.1 needs **17+**, the project is set up for **21** |
| Android SDK | missing | needed even for the web build (`:shared` pulls in the AGP plugin) |

### 2.2 Route A: Docker (recommended)

The Docker setup is already in the application clone: `drone-in-a-box-app/docker/`,
with a `.dockerignore` in place.

```bash
cd drone-in-a-box-app/docker
docker compose up --build -d
```

The first build takes a while: the image pulls JDK 21, Node and the Android SDK,
and then Gradle downloads the Kotlin toolchain and the dependencies. After that
everything is cached.

Check it:

```bash
curl http://localhost:8000/api/status          # the mock dock
curl -s -o /dev/null -w "%{http_code}\n" http://localhost:8080/   # the app
docker compose logs -f dock                    # the commands that arrive
```

The app is served on `http://localhost:8080`. The mock dock answers on
`http://localhost:8000`.

Stop it with `Ctrl+C`, or `docker compose down`.

### 2.2.1 Three bugs that had to be fixed in the Docker setup

The original `docker/` folder (it sits next to the application repository) prepared
a container in which the application **did not start**: the page was served, but it
stayed on the spinner forever. The cause was not one line but three, and all three
were silent: the browser console showed no error until it was actually read.

1. **The wrong entry point.** `index.html` in the distribution refers to
   `webApp.js`, a name from the webpack dev server. The distribution itself contains
   `app-webApp.mjs`. The browser got an HTML file instead of the JS (nginx serves
   `index.html` for any unknown path) and stayed quiet.
2. **The wrong MIME type.** nginx's `mime.types` has no `.mjs`, so the module was
   served as `application/octet-stream`, and browsers refuse to load ES modules that
   way: "Expected a JavaScript module script".
3. **An unresolved bare import.** `app-webApp.import-object.mjs` imports the npm
   dependency `@js-joda/core` by its short name. A browser cannot resolve that, so
   it needs an import map and the package itself next to the bundle.

What was changed (in `docker/Dockerfile` and `docker/nginx.conf`, both copies
updated):

- the bundle is looked up by the file that is really there (`app-webApp.mjs`), and
  the script tag is rewritten to `<script type="module" src="app-webApp.mjs">`;
- an import map for `@js-joda/core` is added to `index.html`, and the ESM build of
  the package is copied to `node_modules/@js-joda/core/dist/` next to the bundle;
- nginx gets a `location ~* \.mjs$` with `default_type application/javascript`.

Checked in the browser: the app starts, shows the control screen and polls the dock
through the `/api/status` proxy about every 400 ms.

> **Disk space.** The build pulls the Android SDK, Gradle and the Kotlin toolchain,
> and the Docker images take several gigabytes. On this Mac the disk filled up
> (891 GB of 926 GB) and the Docker engine died with `no space left on device`.
> After that `docker ps` stops answering and Docker Desktop sits in ExitBadState.
> Fix:
>
> ```bash
> df -h /System/Volumes/Data          # how much is left
> docker system prune -a --volumes    # images, cache and volumes
> pkill -9 -f "Docker Desktop"; sleep 10; open -a Docker
> ```
>
> If the engine does not come back, use "Reset to factory defaults" in the Docker
> Desktop UI (that wipes the images, so clean the disk first).

> `docker-compose.dev.yml` contains `--configure-on-demand`, and `docker/README.md`
> itself says that this option is forbidden for the JS/Wasm targets (Gradle fails with
> `Unsupported targets: [js, wasmJs]`). If the dev build fails, remove the flag from
> `command:` and try again.

### 2.3 Route B: natively (without Docker)

You need JDK 21, Node (already there) and the Android SDK.

```bash
brew install openjdk@21
export JAVA_HOME=$(/usr/libexec/java_home -v 21)
export PATH="$JAVA_HOME/bin:$PATH"

# Android SDK: only the command-line tools, AGP pulls in the platform and build-tools
mkdir -p ~/Library/Android/sdk/cmdline-tools
cd ~/Library/Android/sdk/cmdline-tools
curl -fsSLO https://dl.google.com/android/repository/commandlinetools-linux-13114758_latest.zip
unzip -q commandlinetools-linux-13114758_latest.zip && mv cmdline-tools latest
export ANDROID_HOME=~/Library/Android/sdk
yes | ~/Library/Android/sdk/cmdline-tools/latest/bin/sdkmanager --licenses
~/Library/Android/sdk/cmdline-tools/latest/bin/sdkmanager "platform-tools"
```

Then, from the application clone:

```bash
cd drone-in-a-box-app

# terminal 1: the mock dock, so there is something to talk to
python3 tools/mock_dock.py

# terminal 2: the desktop app
./gradlew :desktopApp:run

# or the web version in a browser
DOCK_URL=http://localhost:8000 ./gradlew :webApp:wasmJsBrowserDevelopmentRun

# or Android on a phone or emulator
./gradlew :androidApp:installDebug
```

iOS: open `iosApp/iosApp.xcodeproj` in Xcode and run the `iosApp` scheme.

### 2.4 Route C: no hardware at all

`tools/mock_dock.py` reproduces the dock's API, its timings and the dead-man
switch (standard library only). The only thing you need is Python 3.

```bash
cd drone-in-a-box-app
python3 tools/mock_dock.py
```

The entry point is `localhost:8000` for the desktop app and the iOS simulator, and
`10.0.2.2:8000` for the Android emulator.

### 2.5 How the app reaches the dock

By default `192.168.4.1` (the dock's own access point) or `dock.local` (if both
are on the same network). The address can be changed in the app: Settings,
connection details.

---

## 3. How the app talks to the dock

| endpoint | what for | how often |
| --- | --- | --- |
| `GET /api/status` | state | **every 400 ms** |
| `POST /api/cmd?c=X` | command | on a button press |
| `GET /api/net` | which network the dock is on | every fifth poll |
| `GET /api/scan` | list of networks | on request |
| `POST /api/wifi` | connect the dock to a network | on request |
| `GET /api/pair` | get the dock's key | during the 60 s pairing window |
| `GET /api/nonce` | the marker used for signing | when signing |

**Dead-man.** Polling `/api/status` is not just a refresh of the picture. While the
polling goes on, the dock keeps the motor alive. If the polling stops, the dock
stops the drive by itself after about 1.5 s (`BOARD_SESSION_TIMEOUT_MS`). So the app
killing the motor in the background is by design, not a bug.

Commands: `h` home, `t` top, `+`/`-` one step, `e` extend, `r` retract, `s` STOP,
`0`-`9` speed, `d` toggle decay.

---

## 4. Bluetooth: the honest picture

### 4.1 The specification (taken from the code, not from guesses)

**Service** `5f6d8c20-9a1e-4b7c-8d3f-1a2b3c4d5e01`

| characteristic | UUID | access | meaning |
| --- | --- | --- | --- |
| pairing | `…5e02` | read (only inside the pairing window) | hands over the 32-byte device key |
| provision | `…5e03` | write, signed | the Wi-Fi SSID and password as `ssid\0password` |
| command | `…5e04` | write, signed | one command byte |
| status | `…5e05` | read + notify | the state as JSON |

**The frame of a signed write:**

```
nonce (8 bytes, little-endian) ‖ HMAC-SHA256 (32 bytes) ‖ payload
```

The signature is computed over the canonical form, which is length-prefixed and
lists the fields in the order `method`, `path`, `payload`, `nonce`:

```
"3:BLE" + "8:/ble/cmd" + "1:e" + "1:7"
```

The full byte view is `"3:BLE8:/ble/cmd1:e1:7"`. For the HTTP variant the request
line takes the place of the payload: `"4:POST8:/api/cmd3:c=e1:7"`.

The length prefixes are not decoration: if the fields were simply concatenated with
a separator, swapping `path` and `query` would produce the same signature for a
different request.

**The key** is 32 random bytes, generated on the dock at first boot, kept in NVS and
only handed out through the pairing window (a BOOT button press, 60 seconds).

**The nonce**: the dock keeps a high-water mark and rejects everything `<= the
mark`, and everything more than 1 000 000 ahead of it. The client has to keep its
own counter next to the dock's mark; the mark is read from `GET /api/nonce` (it is
not a secret).

**The status** (notify) is the same JSON the HTTP API returns:

```json
{"dir":"s","speed":100,"dutyA":0,"dutyB":0,"level":-1,"levels":5,
 "moving":false,"slowDecay":true,"levelText":"Level: unknown","event":"ready"}
```

### 4.2 Three ways to control the dock over Bluetooth

**Route A: the ESP32 becomes the dock. This is the one we recommend.**

The `esp32_dock/` folder holds a firmware with a BLE GATT server using exactly
these UUIDs and this frame format, plus the dock's HTTP API and DRV8825 control.
The key is generated on the ESP32 and the pairing window is opened with the BOOT
button.

After that:

- the mobile app works as usual, over Wi-Fi, with the dock's address in the
  connection settings;
- over Bluetooth you can control anything that speaks GATT: `ble_cli.py` on a
  MacBook, nRF Connect on a phone, your own code.

**Route B: the ESP32 as a BLE to HTTP bridge.**

If you already have a real dock running the firmware from `drone-in-a-box`, the
sketch can be turned into a bridge: accept a signed BLE frame and forward it as
`POST /api/cmd` to the real dock over Wi-Fi. The signing logic is the same, only
the last step differs.

**Route C: add the BLE transport to the app itself.** Done for the web.

The app can talk to the dock over BLE directly. What was needed:

1. A transport interface in `client` (`DockLink.kt`), so that `DockSession` does not
   care whether it speaks over the network or over Bluetooth. Done.
2. An `actual` for the web target: Web Bluetooth through a `@JsFun` bridge. There is
   no `JsPromise` in Kotlin/Wasm (that is Kotlin/JS only), so the bridge is built on
   callbacks: JavaScript returns one string, `"ok:<value>"` or `"err:<name>: <text>"`.
   Done.
3. The dead-man switch moved to BLE: reading the `status` characteristic every
   400 ms is the heartbeat. Done.
4. Android and iOS still have no `actual`: they need `BluetoothGatt` and
   CoreBluetooth respectively.

---

## 4.3 What a colleague built first, and what was missing in it

The colleague's `drone-in-a-box` repository already embedded **the dock's web page
in the firmware**:

```cmake
idf_component_register(SRCS "webserver.c" ... EMBED_FILES "index.html")
```

`index.html` (17 KB) lives in flash, `esp_http_server` serves it on `/`, a JSON API
lives next to it (`/api/status`, `/api/cmd`, `/api/pair`, `/api/scan`, `/api/wifi`),
and a phone opens `http://192.168.4.1/` in a browser and drives the dock over Wi-Fi.

So the "app uploaded to the ESP32" is **not** the Compose app: its wasm bundle is
12.7 MB and does not fit in 4 MB of flash in any form. It is the dock's page from
the firmware. Checked on the colleague's setup: an ESP32-S3 with 16 MB of flash,
NimBLE and a `partitions.csv` layout of 4 MB for the application.

What was missing for control over Bluetooth:

| what was missing | why it matters | what was done |
| --- | --- | --- |
| the page had no BLE transport | the page only reaches the dock over HTTP | a Web Bluetooth transport was added to `index.html`: dock selection, command signing, status polling |
| the app had no BLE transport | `DockBle` was an `expect class` without an `actual` | an `actual` was implemented for `wasmJs` |
| reading the status over BLE did not keep the dead-man alive | `on_status_read` in `ble_link.c` never touched the session, so the drive stopped after 1.5 s | `session_touch(LINK_BLE)` was added to `on_status_read` |
| no https | **a browser does not expose `navigator.bluetooth` outside a secure context** | an HTTPS server (`esp_https_server`) and a local CA were added to the firmware |

The last point is the important one. A browser only gives Web Bluetooth over https
with a trusted certificate (or on localhost). On a plain `http://192.168.4.1/` there
is no "Connect over Bluetooth" button at all: the API is simply `undefined`.

That gives two working paths:

1. **A trusted certificate.** The dock serves its CA on `/ca.crt` (over plain http it
   can be downloaded), the phone installs that CA as trusted, and the page then
   arrives over https and the browser allows Bluetooth. This is how the colleague's
   firmware does it (`components/webserver`: `server.crt`, `server.key`, `ca.crt`,
   `esp_https_server`).
2. **Chrome on Android: "Insecure origins treated as secure".** The flag
   `chrome://flags/#unsafely-treat-insecure-origin-as-secure`, with
   `http://192.168.4.1` added to the list of origins. The page stays on http and the
   button appears. The cheap way to do it on the bench: no certificates to install
   and no HTTPS to set up.

### About memory: why HTTPS does not come up on an ESP32-D0WD-V3

The mbedTLS SSL context takes **41 KB** (two buffers of `MBEDTLS_SSL_MAX_CONTENT_LEN`
plus the state), and that was measured on the live board, not taken from the
documentation. After the Wi-Fi access point and Bluedroid BLE on an ESP32-D0WD-V3
(4 MB), about **57 KB** is free, and the handshake does not fit next to the BLE
stack. That is why the bench only starts TLS when at least 68 KB is free, and on
that board it does not start and says so in the log. On an ESP32-S3 (512 KB of
SRAM, NimBLE) there is room to spare, and HTTPS is the normal mode there.

#### Two levers that are worth telling apart

The blocker for HTTPS here is **memory, not disk space**. An SD card does not add
RAM, so "put in a card and HTTPS comes up" does not work. But there is a second
lever: in mbedTLS 3.6.6 (ESP32 core 3.3.12) the public setters for the buffer
lengths are gone and the config fields are private, so it is written as
`conf.MBEDTLS_PRIVATE(in_buf_len) = 2048;` (and `out_buf_len`) **before**
`mbedtls_ssl_setup()`. Shrinking from 16 KB to 2 to 4 KB should bring the context
down to about 15 KB instead of 41 KB, and then it fits into the 57 KB. The same
free-heap measurement that is printed at boot checks it.

The SD card is about **volume**: 4 MB of flash does not hold the Compose wasm bundle
(12.7 MB), while a 4 GB card does. Plus it lets an updated page and certificates
reach the dock without rebuilding the firmware. The SD card wiring over VSPI on the
ESP32: MOSI 23, MISO 19, SCK 18, CS 5, which does not clash with the sketch (it
uses 27/26/25/0). Note that CS on GPIO5 is a strapping pin, and the module's pull-up
must not be removed.

---

## 4.4 Checking it from a phone

### The page takes the key by itself, with one button

The key used to be available over BLE only by reading the encrypted `pairing`
characteristic, and on iOS that raises the system pairing dialog, and on Android it
is one extra step. Now, in the page:

- the **"Pair this browser"** card no longer hides while the API is open: the
  **Pair** button is always visible and takes the key over the network (the BOOT
  window has to be open, 60 s);
- `bleReadKey()` first looks for the key already stored in `localStorage` and only
  then goes to BLE, so with the key "in the pocket" the system pairing dialog is
  never shown.

A side effect: the "Pair" button is pointless on an API without signing (the
network is open anyway), but it is needed for Bluetooth, because BLE commands are
always signed.

### Android: plain Chrome

One-time setup:

```bash
# 1. the CA that signed the dock (or stand) certificate, installed on the phone
cd firmware/dock-ble/esp32_dock
cp tls/ca.crt ~/Desktop/dock-ca.crt
```

On the phone (Android, Chrome): open `http://<dock address>/ca.crt`, download the
file, then **Settings, Security, Encryption and credentials, Install a certificate,
CA certificate** and pick the downloaded file. Chrome trusts user CAs. After a
Chrome restart the page's address counts as secure.

Then:

1. The phone is on the same network as the dock (or connected to its access point
   `drone-in-a-box`, password `liftmotor`).
2. Open `https://192.168.4.1/` (or `https://dock.local/`).
3. Press **Pair** (if the dock has not handed out a key yet: press **BOOT** on the
   dock first, the window is 60 s), then **Connect over Bluetooth** and pick
   `dock-0b50`.
4. Press Home / Step ± / Top / STOP: the commands go over BLE.

If https does not work for some reason (older board, not enough memory), path 2:
`chrome://flags/#unsafely-treat-insecure-origin-as-secure`, add
`http://192.168.4.1`, restart Chrome, open `http://192.168.4.1/`.

### iPhone: Safari has no Web Bluetooth

Neither Safari nor any other browser on iOS exposes `navigator.bluetooth`: every
browser on iOS has to use WebKit, and the API is not in WebKit and there is no flag
for it. Checked: caniuse (Safari on iOS 3.2 to 27.2: "Not supported"), the WHATWG
implementation status ("not supported and no plan"), WebKit bug 101034. A PWA and
"Add to Home Screen" do not help: it is the same WebKit.

What is left on an iPhone:

* **Bluefy** (App Store id1492822055), a separate browser with its own Bluetooth
  stack, where pages get real Web Bluetooth. No code changes. The short path:
  1. **BOOT** on the dock (the pairing window is 60 s).
  2. Connect the phone to the Wi-Fi `drone-in-a-box`, password `liftmotor`.
  3. Open `http://192.168.4.1/` in **Bluefy**.
  4. **Pair**, **Connect over Bluetooth**, pick `dock-0b50`.

  Bluefy's documentation requires https (Web Bluetooth only lives in a secure
  context), so on `http://` the "Bluetooth" card may not appear: you see that
  immediately. Then the same path over https: on the phone open
  `https://<macbook-hostname>.local:8443/ca.crt` (the app served by the Docker
  stand), install the profile, enable the trust under
  **Settings, General, About, Certificate Trust Settings**, and open
  `https://<macbook-hostname>.local:8443/` in Bluefy. The dock's CA and the stand's
  CA are the same file, so one certificate on the phone is enough.
* **beacio / iOSWebBLE** (App Store id6761301368), a Safari extension that injects
  `navigator.bluetooth` into stock Safari. It needs iOS 26.2+ (iOSWebBLE: 26.0+).
  A site written against the standard API works without changes.
* **A native iOS application on CoreBluetooth**, the path that works and has been
  tested on a real phone. The adapter:
  `drone-in-a-box-app/shared/src/iosMain/kotlin/com/dronebox/app/BleConnector.ios.kt`.
  It scans for peripherals, shows its own picker (iOS has no system BLE picker),
  connects, fetches the key (typed in by hand has priority, otherwise from `pairing`
  with BOOT open) and signs commands with the same code from `wire/` that the
  browser uses.

  Build and run:

  ```bash
  cd drone-in-a-box-app
  open iosApp/iosApp.xcodeproj     # scheme iosApp, target is the phone, cmd+R
  ```

  Permissions: `NSBluetoothAlwaysUsageDescription`,
  `NSBluetoothPeripheralUsageDescription` and `UIBackgroundModes: bluetooth-central`,
  in `iosApp/DockApp/Info.plist` and `iosApp/iosApp/Info.plist`.

  Signing uses `Personal Team` (`DEVELOPMENT_TEAM = 8ZFZQDAW66`): it is free, but
  the profile lives for **7 days**, after which the app has to be installed again.
  Installing through `devicectl` resets the trust in the profile, so installing and
  launching from Xcode is better: Xcode handles the trust itself.

  **How the phone finds the dock.** The app recognises the dock by the name in the
  advertising packet, and that only works if the name is in the **first** packet:
  the phone reports a peripheral when it sees that packet, and iOS keeps what it
  saw the first time. The ESP32 library puts the name in the advertising packet by
  itself, unless the advertising data is set. When the name moved to the scan
  response, iOS had seen an unnamed peripheral and could not find the dock, even
  though advertising was working normally. So: the **name** goes in the advertising
  packet, the **service UUID** in the scan response (together they do not fit in
  31 bytes), and the scan in the app runs with `AllowDuplicates`, so iOS completes
  the first, incomplete observation.

The detailed comparison of the options is in `ios-bluetooth-options.md` in this
folder.

### Checking that the commands arrive

```bash
python3 esp32_dock/tools/capture_log.py --selftest   # wait for: BLE:   e -> ...
```

---

## 5. Flashing the ESP32

```bash
cd firmware/dock-ble/esp32_dock

# the page and the certificates go into the firmware
# (the page is taken from the colleague's repository)
python3 tools/embed_web.py
python3 tools/embed_tls.py

# certificates (once): CA plus the dock's key, the stand's key on the MacBook
bash tools/make_certs.sh
bash tools/make_stand_certs.sh

# build (checked: esp32, esp32s3, esp32c3)
arduino-cli compile --fqbn esp32:esp32:esp32:PartitionScheme=min_spiffs \
    --build-path build/esp32classic .

# flash
arduino-cli upload --fqbn esp32:esp32:esp32:PartitionScheme=min_spiffs \
    --build-path build/esp32classic -p /dev/cu.usbserial-0001 .

# monitor
arduino-cli monitor -p /dev/cu.usbserial-0001 --config baudrate=115200
```

The page in the firmware is **one for all of us**: `tools/embed_web.py` takes
`drone-in-a-box/firmware/drone_box/components/webserver/index.html` and turns it
into `web_page.h`. It is edited there, in the colleague's repository.

Checking that the page signs exactly what the dock expects:

```bash
node esp32_dock/tools/check_ble_frame.mjs
# page: 0100000000000000e3659a09...
# reference: 0100000000000000e3659a09...
# identical byte for byte
```

> Keep a **separate build directory per chip** (`--build-path build/esp32classic`).
> Otherwise the artifacts of different chips mix in the arduino-cli cache: the
> bootloader from the C3 ends up in an ESP32 build and the flash fails with
> "not an ESP32 image".

What to change for your own setup at the top of the file:

| parameter | default | meaning |
| --- | --- | --- |
| `PIN_STEP`, `PIN_DIR`, `PIN_EN` | 27, 26, 25 | DRV8825; **EN is active low** |
| `STEPS_PER_STROKE` | 1600 | steps for the full stroke, measure it |
| `TRAVEL_MS` | 10000 | full stroke at 100 %, measure it with a stopwatch |
| `LEVELS` | 5 | number of levels |
| `DOCK_AP_SSID` / `DOCK_AP_PASS` | `drone-in-a-box` / `liftmotor` | the dock's access point |
| `STEPS_FULL` | 1600 × 16 | microsteps, check them against the DRV8825 jumpers |

After flashing, the dock brings up the access point `drone-in-a-box` (address
`192.168.4.1`), advertises BLE under the name `dock-XXXX` and prints the key to the
console.

### 5.1 What had to be fixed in the firmware itself

Five bugs, each found on the live board rather than in the code:

1. **The key was all zeros.** `Preferences.getString("key", hex)` returns a `String`
   and writes nothing into the buffer, so `hex` stayed empty and `g_key` became 32
   zero bytes. The key is now read from the `String` and printed to the console.
2. **Pairing did not happen.** Without `BLESecurityCallbacks` the Bluedroid stack
   answers the central device's encryption request with a refusal by default: the
   connection is there, the characteristics are visible, and reading the encrypted
   `status` hangs until the timeout. Own callbacks fix it, and macOS pairs without a
   dialog, "Just Works".
3. **The HTTP server did not answer on the access point address.** Arduino's
   `WebServer` is a raw lwIP socket and it attaches to the default netif, which is
   STA (not up). The server was rewritten on **ESP-IDF `esp_http_server`**, the same
   server as in the real dock firmware.
4. **Default netif.** In lwIP the access point is called `ap` (not `ap0`) and has
   the address 192.168.4.1. The sketch switches the default netif both at the
   esp_netif level and at the lwIP level (`netif_set_default`).
5. **An assert crash.** `netif_find()` requires the TCP/IP core lock, and without
   `LOCK_TCPIP_CORE()` the chip reboots right during boot.

### 5.2 Self test from the console

Type `T` in the monitor and the dock answers with a real HTTP response from its own
API:

```
SELFTEST: softAPIP=192.168.4.1 localIP=0.0.0.0
SELFTEST: reply from 127.0.0.1:
HTTP/1.1 200 OK
Content-Type: application/json
{"dir":"s","speed":100,...,"event":"ready"}
```

The board cannot connect to itself on `192.168.4.1`: lwIP does not loop local
traffic back into the stack on the access point's own address. So the HTTP path is
checked with an **external client** (a phone).

> **Disk space.** Building the Arduino core takes about 7 GB, and on this Mac the
> disk was full (891 GB of 926 GB), so the build failed with "no space left on
> device". If something fails that way, clean `~/Library/Arduino15/staging` and
> `~/Library/Caches/arduino`.

---

## 6. The BLE client for the MacBook

```bash
cd dock-ble
python3 -m pip install --user bleak

python3 ble_cli.py selftest        # check the cryptography against the repo vectors
python3 ble_cli.py scan            # what is around
python3 ble_cli.py pair            # get the key (the pairing window is open on the dock)
python3 ble_cli.py status          # current state
python3 ble_cli.py watch           # live status stream
python3 ble_cli.py cmd h           # a command
```

About the nonce: the client keeps its counter in `~/.config/dock_ble/state.json`
and only ever moves up. If the dock was reset (the mark went back to zero) and the
client does not know, the signatures are rejected. Fix it by synchronising:

```bash
curl http://192.168.4.1/api/nonce     # the dock's mark
python3 ble_cli.py --nonce-base 12345 cmd e
```

The key is stored in `~/.config/dock_ble/key` with mode 600.

---

### The second drive: a NEMA 17 stepper on IN1-IN4

The dock has two drives. The lift is a two-channel actuator on A/B (GPIO 4 and 5,
20 kHz PWM, 8 bit), as in the colleague's firmware. The NEMA 17-03 stepper is a
separate one, on IN1-IN4 (GPIO 15, 16, 17, 18), as in the Arduino example
`Stepper motor(200, 15, 16, 17, 18)`.

The firmware repeats the half-step winding order of the Stepper library, but the
step is taken on a timer instead of inside a blocking `step()`: the dock's loop has
to stay alive, because the dead-man switch and BLE live in it.

| command | what it does |
| --- | --- |
| `v` / `V` | move forward / backward until a STOP arrives |
| `n` / `N` | exactly one step forward / backward |
| `y` | the current position becomes zero |
| `z` | stop the stepper only |
| `s` | STOP: stops **both** drives |

The status shows `stepperSteps`, `stepperMoving`, `stepperDir`.

**About current and torque.** A NEMA 17 is rated for 1 to 1.5 A per phase. With a
ULN2000/ULN2003 (about 0.5 A per channel) the motor will be weak, may stall under
load and will heat the driver. A real driver (A4988 / DRV8825 / TMC2209) is
needed then, but it has a different interface: STEP/DIR/EN instead of IN1 to IN4.
That mode is already in the stand: `-DDOCK_DRIVER_DRV8825`.

**About resolution and torque.** Half step (400 positions per turn) gives smooth
motion, but the torque is about 30 % lower than in full step (200 positions). Lift a
load in full step.

---

## 7. What is verified and what is not

Verified on real hardware (ESP32-D0WD-V3, MAC `8c:94:df:4d:0b:50`, port
`/dev/cu.usbserial-0001`):

- the firmware is flashed and boots: the HTTP server, the BLE advertising
  `dock-0b50`, the GATT service with its four characteristics, the key in NVS;
- reading the encrypted status and writing a signed frame (41 bytes: nonce 8 ‖
  HMAC 32 ‖ payload): the dock answers with a status and the nonce grows;
- the page is served by the board itself: `SELFTEST: page: 24535 bytes, HTTP 200
  OK, Bluetooth present`. The HTML in flash has the Bluetooth card (24 535 bytes
  after the change: the "Pair this browser" card stays visible, and the BLE key is
  taken from `localStorage` before the encrypted `pairing` read, so that no system
  pairing dialog appears on an iPhone);
- the HTTPS server on 443 accepts connections (`SELFTEST: port 443 accepted a
  connection`). A full handshake cannot be checked from the board itself: the
  client's SSL context takes the same 41 KB and does not fit next to the server's;
- the TLS server **does not come up** on that board: after Wi-Fi and Bluedroid BLE
  57 KB are free, the SSL context needs 41 KB plus the handshake, and the 68 KB
  threshold is not reached. On a board with room to spare (S3) it comes up;
- the client's cryptography matches the repository reference:
  `ble_cli.py selftest`, 13 checks (10 vectors from `DockCryptoTest.kt` plus the
  nonce logic), all green;
- **the dock page's signing matches the reference byte for byte**:
  `node esp32_dock/tools/check_ble_frame.mjs` builds the frame with the same code
  as the page and compares it with `ble_cli.py frame` (the same reference the live
  board accepts);
- **on an iPhone, control over Bluetooth works.** The native app was built in
  Xcode, signed with `Personal Team`, installed on the phone (iPhone 17 Pro Max) and
  started; the dock was found by its advertising, the key was fetched and the
  commands go over BLE. The main thing to understand about advertising: the name
  has to be in the **first** advertising packet, otherwise iOS keeps the first,
  incomplete observation and does not find the dock;
- the Docker stand: `http://localhost:8080` and `https://localhost:8443` serve the
  app, `/ca.crt` serves the CA, `/api/status` through the proxy serves the mock
  dock's JSON, and the bundle's MIME types over https are correct
  (`application/wasm`, `application/javascript`);
- the app's web target builds (`docker build --target build`), the app's page
  renders and the browser console is clean;
- the dock's API and the dead-man switch against a really running
  `tools/mock_dock.py`: `GET /api/status`, `GET /api/net` and `GET /api/nonce`
  answer with the expected JSON, `POST /api/cmd?c=h` goes into homing for 13 000 ms,
  a second `+` during a move is refused ("Move in progress"), and after 3 s
  without a poll the dock stops the drive itself and writes "web client stopped
  responding".

Not verified:

- **the whole flow from a phone**: the BLE device picker is the browser's own
  native dialog and cannot be driven by a tool. That part is left to you;
- **https on the dock**: the colleague's firmware (ESP-IDF, `esp_https_server`) with
  HTTPS is written, but it is not built here, because ESP-IDF is not installed on
  this Mac;
- the motor: the DRV8825 is not connected, the STEP/DIR/EN pins are 27/26/25 and
  EN is active low. The commands reach the driver (they are visible in the log),
  but the drive itself is not verified.

---

## 8. Useful things

```bash
# the dock's commands over HTTP (mock or real)
curl "http://localhost:8000/api/cmd?c=h"
curl "http://localhost:8000/api/cmd?c=t"
curl "http://localhost:8000/api/status"

# the project's tests
cd <path to your drone-in-a-box-app checkout>
./gradlew :wire:allTests :client:jvmTest :shared:jvmTest
```
