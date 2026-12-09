# Bluetooth on the iPhone: what is impossible and what really works

Checked on 3 November 2026. The sources are at the end. The claims about the
repositories (`drone-in-a-box-app`, `firmware/dock-ble/esp32_dock`) were checked against the
code and on the live board.

## The short answer

In **Safari on an iPhone** the dock cannot be controlled over Bluetooth:
`navigator.bluetooth` does not exist in WebKit, there is no flag that turns it on,
and a PWA or "Add to Home Screen" does not help. That is a closed door, not "not
working yet".

But "control it from the iPhone over Bluetooth" is possible, in four different
ways: two with no code changes at all (Bluefy as a browser with Web Bluetooth;
beacio as a Safari extension), two that need development (a native iOS application
on CoreBluetooth inside this same repository, or a Capacitor wrapper around the
already built wasm bundle). Plus nRF Connect as a checking tool, but not as a
remote control.

## Why Safari cannot do it

Web Bluetooth is a browser-level API, only available in a secure context, and
WebKit does not have it at all. Status on caniuse: Safari 3.1 to 26.6 "Not
supported", Safari 27 "Not supported", Safari 27.1 to TP "Not supported"; Safari
on iOS 3.2 to 26.6, 27.0, 27.1 to 27.2 the same. WHATWG tracks the implementation
status with the words "Not supported and no plan to support it in the near future"
and a link to WebKit bug 101034. The same page notes that it is a userland polyfill
on top of CoreBluetooth, not WebKit support.

On the "formal WebKit oppose" position the sources disagree: one study (WalkFit
issue #105, July 2026) says WebKit filed a formal oppose in November 2025 and that
Interop 2026 rejected the proposal; another (Clyd﻿e DeSouza, November 2026) writes
that there is no public position from WebKit at all. In practice the conclusion does
not change: the status on caniuse and WHATWG stays "not supported / no plan", and
there are no flags. The disagreement is about the wording, not about the
availability of the API.

Switching browsers does not help, for a reason that has nothing to do with
"Apple wants it that way": the App Store rules require every browser on iOS to use
WebKit, so Chrome, Firefox, Brave, Edge and Arc on the iPhone inherit the same gap.
The same applies to PWAs: the overview tables say plainly "If your app needs
Bluetooth, NFC, or USB connections, build a native app. There's no workaround".

Through DMA Apple allows alternative engines in the EU (BrowserEngineKit, iOS 17.4+,
EU only), but as of the middle of 2026 no browser with an alternative engine has
shipped. The closest is a research prototype of Edge on Blink, shown by Microsoft in
June 2026 (28.6 % faster than Safari on Speedometer 3.1), which Microsoft itself
calls a research prototype rather than a product, and which does not mention Web
Bluetooth. This cannot be planned around.

## What works today

### 1. Bluefy, a browser with Web Bluetooth (no code)

Bluefy (App Store id1492822055, PNN Soft) is a separate browser for iOS with its own
Bluetooth stack, in which pages get a real `navigator.bluetooth`. This is the most
common workaround in ESP32 iOS development: the randomnerdtutorials Web BLE guide
for the ESP32 offers Bluefy instead of Safari, and public projects (for example
web control of a BLE heater, photoboot-PWA) build their iOS story on it.

Bluefy's documentation requires the site to work over HTTPS: Web Bluetooth only
lives in a secure context.

For our dock that means the page has to come from the MacBook over HTTPS (the
Docker stand at `https://<macbook IP>:8443`, with the certificate issued for that
IP), and not from the dock itself at `http://192.168.4.1/`: there is no secure
context, and `navigator.bluetooth` will not appear even in Bluefy.

### 2. beacio / iOSWebBLE, a Safari extension (no code in the app)

beacio (App Store id6761301368; in a separate listing under the same id it is called
iOSWebBLE, which looks like a rename of the same product) is a Safari Web Extension
with a companion app that injects a full W3C `navigator.bluetooth` into Safari:
`requestDevice`, `gatt.connect`, `getPrimaryService`, `getCharacteristic`,
`readValue`, `writeValue`, `startNotifications`.

For sites written against the standard API, the App Store promises it works without
changes, so our page and the wasm bridge fit as they are. beacio also has an SDK,
`@beacio/core` (npm, about 4 KB gzipped), with `beacio.requestDevice()` and an
`isIOSSafari()` helper for showing the install banner.

Requirements: iOS 26.2+ for beacio, iOS 26.0+ for the iOSWebBLE listing.
iOSWebBLE additionally has an optional CDN script `webble.js` that translates
`navigator.bluetooth` into `navigator.webble`, which is not needed for the standard
API.

To enable it: Settings, Apps, Safari, Extensions, beacio, "Allow on every website".

Risk: the product is new (June 2026), and third-party reviews mark its maturity
and its App Store conditions as unverified. It is "try it and see", not "rely on it
in production".

### 3. A native iOS application on CoreBluetooth (1 to 2 days)

This is the right path, and the repository is more ready for it than it looks:

- `wire/src/commonMain/.../DockCrypto.kt` holds HMAC-SHA256 and the canonical
  signing form **in plain Kotlin in commonMain**, without expect/actual. So on iOS
  the cryptography works as it is, with no platform dependency, and it stays covered
  by unit tests with the same vectors as the firmware.
- `shared/src/commonMain/.../DockLink.kt` is the transport interface
  (status/send/scan/joinWifi). The comment in the code says it outright: "a new
  transport is a new class, not a new session".
- `shared/src/commonMain/.../BleConnector.kt` is a plain interface and not
  expect/actual, so for iOS it is a new class in `shared/src/iosMain` and not a
  rewrite of the shared code.
- `shared/build.gradle.kts` already has `iosArm64()` and `iosSimulatorArm64()`, and
  `shared/src/iosMain` holds `MainViewController.kt` and `Platform.ios.kt`. So the
  iOS target compiles, there is only no BLE connector for it yet.
- `iosApp/` and `iosApp.xcodeproj` with the `DockApp` target are in place, and
  Xcode 26.6 with the iOS SDK 26.5 is installed on the machine.

What still has to be written: the `BleConnector` implementation on
`platform.CoreBluetooth` (Kotlin/Native ships cinterop bindings for CoreBluetooth,
checked on the first build), the cinterop dependency in `shared/build.gradle.kts`,
`NSBluetoothAlwaysUsageDescription` in `iosApp/DockApp/Info.plist` (it currently
has only `CFBundleDisplayName` and `UILaunchScreen`, and without that line the app
crashes on the first BLE access), and the important part, a device picker of our
own: iOS has no system BLE device picker, so instead of the browser's picker we need
a scan filtered by the name `dock-` and a list of what was found in `ConnectScreen`.
The `BleConnector.request(hexKey, onResult)` interface fits that: request() opens the
scan and onResult returns a ready `DockLink`.

Estimate: 1 to 2 days of work, with the usual cinterop and Kotlin framework
building in Xcode.

### 4. A Capacitor wrapper (about 1 day)

If the existing Compose Multiplatform web bundle is to stay and CoreBluetooth is
wanted without Kotlin/Native: the `@capacitor-community/bluetooth-le` wrapper
(current version 8.3.0) gives a native iOS implementation on top of CoreBluetooth,
with `requestDevice` filtered by service, `getDevices` through `retrievePeripherals`
(a quiet reconnect), `read`, `write`, `writeWithoutResponse`, `startNotifications`
and `onDisconnect`. The plugin also has a web implementation on top of Web
Bluetooth, so the same code works in the browser and in the wrapper.

The catch: the wasm bridge currently talks to `navigator.bluetooth` directly, while
the plugin in a WKWebView has its own API (`BleClient`), so `BleJs.kt` needs a
branch: "Capacitor is there, use the plugin, otherwise use Web Bluetooth". Plus
`NSBluetoothAlwaysUsageDescription` and, if BLE in the background is needed,
`bluetooth-central` in `UIBackgroundModes`.

What Capacitor buys: BLE works without a secure context, so no CA and no HTTPS,
which removes a whole class of iPhone problems.

### 5. nRF Connect for Mobile, a checking tool and not a remote control

nRF Connect for Mobile (iOS 16+) can scan, connect, read and write
characteristics, including custom 128-bit UUIDs: our `5f6d8c20-…` shows up as
Unknown Service/Characteristic, but it writes without trouble.

The limitations for our protocol: the command frame is signed
(nonce ‖ HMAC-SHA256 ‖ payload), so it has to be computed in advance
(`ble_cli.py frame --key <64hex> --cmd e --nonce N`) and pasted in as hex, and the
authentication has to be done separately: reading the key from the `pairing`
characteristic needs the pairing window open (BOOT, 60 s), and since the access is
`ESP_GATT_PERM_READ_ENCRYPTED`, an iPhone raises the system pairing request at that
moment, which has to be accepted.

The main limitation is the dead-man switch. On the stand `SESSION_TIMEOUT_MS =
1500`: only a status read (`onRead`, which sets `g_last_ble_ms`) or a command write
keeps the session alive. Notifications do **not**. So from nRF Connect the drive
stops by itself about 1.5 s after the command. Good enough to check that the dock
answers and accepts a signature, not good enough to drive it.

## The part of the dock's specification that decides the choice

The BLE frame format: `nonce(8, little-endian) ‖ HMAC-SHA256(32) ‖ payload`, signed
over the canonical form `3:BLE ‖ 8:/ble/cmd ‖ 1:<payload> ‖ <len>:<nonce>`. The
same format as the HTTP variant, so one key and one HMAC implementation work on
both transports.

The stand's characteristics: `pairing` READ (encrypted), `provision` WRITE, `command`
WRITE **with response**, `status` READ|NOTIFY. That suits the browser paths: the
Web Bluetooth call `writeValue` (with response) lands in our `command`, and
`readValue` lands in `status`. The write-without-response functions that third-party
Bluefy reviews call unverified are not needed here.

The 1.5 s dead-man applies to every path: as long as nobody reads the status, the
drive stands still. In the web version the page's polling every 400 ms does it; in
the iOS app `DockLink.status()` does the same. On top of that, iOS suspends timers
in background tabs and when the app is backgrounded, so the screen has to stay on
and the app in the foreground. On an iPhone that is one more argument for the native
app with `bluetooth-central` in `UIBackgroundModes`, if the control has to continue
with the screen locked.

## Recommendation

If the goal is "check that the dock really is controlled from the iPhone over
Bluetooth" and you do not want to wait for development: Bluefy plus the existing
Docker stand over HTTPS with the CA installed. No code, 15 minutes. beacio is the
option if staying in stock Safari matters.

If the goal is a working app to keep using: the native iOS client on CoreBluetooth
in this same repository. The interfaces are ready (`DockLink`, `BleConnector`), the
cryptography is platform independent, and Xcode and the iOS targets are in place.
It is the only option that does not depend on somebody else's App Store, does not
need a CA, and keeps working with the screen locked.

One more option worth keeping in mind, independent of BLE: the dock's own page,
served by the dock itself, already works over Wi-Fi without a key
(`DOCK_REQUIRE_AUTH 0`, `REQUIRE_AUTH=false` in the page), so the dock can be
controlled from an iPhone today, just not over Bluetooth.

## Dead ends (do not spend time on them)

- Safari on iOS: `navigator.bluetooth` is absent, there are no flags.
- Chrome / Firefox / Brave / Edge / Arc on iOS: they have to use WebKit.
- PWAs and "Add to Home Screen": the same WebKit, the same result.
- Waiting for WebKit or for an alternative engine in the EU: no product has shipped,
  the Blink prototype is research.
- Classic Bluetooth (BT Classic / SPP) in the browser: Web Bluetooth is BLE/GATT
  only, SPP is not in the API, and the iPhone does not have it either.

## Sources

- caniuse, Web Bluetooth: https://caniuse.com/web-bluetooth
- WHATWG bluetooth, implementation status (Safari; the mention of the iOSWebBLE
  polyfill): https://github.com/whatwg/bluetooth/blob/main/implementation-status.md
- OpenPWA, Web Bluetooth API, status per browser (Chromium only; no Bluetooth in a
  PWA on iOS): https://openpwa.net/reference/capabilities/web-bluetooth/
- beacio, App Store (Safari Web Extension, W3C API, iOS 26.2+):
  https://apps.apple.com/us/app/beacio/id6761301368
- iOSWebBLE, App Store (the same product/listing, iOS 26.0+, webble.js):
  https://apps.apple.com/dk/app/ioswebble/id6761301368
- beacio, documentation and the `@beacio/core` SDK:
  https://beacio.com/docs-md/is-web-bluetooth-supported-in-safari.md
- Bluefy, App Store (Web Bluetooth API, HTTPS requirement):
  https://apps.apple.com/us/app/bluefy-web-ble-browser/id1492822055
- Bluefy, product page: https://bluefy.app/
- randomnerdtutorials, ESP32 Web BLE, recommends Bluefy for iOS:
  https://randomnerdtutorials.com/esp32-web-ble-sensor-visualization/
- capacitor-community/bluetooth-le (iOS CoreBluetooth, NSBluetoothAlwaysUsageDescription,
  background modes): https://github.com/capacitor-community/bluetooth-le/
- nRF Connect for Mobile, App Store (read/write characteristics, iOS 16+):
  https://apps.apple.com/us/app/nrf-connect-for-mobile/id1054362403
- Apple, alternative browser engines in the EU (BrowserEngineKit, iOS 17.4+):
  https://developer.apple.com/support/alternative-browser-engines/
- The Register, June 2026, on the Edge prototype on Blink and the absence of any
  shipped alternative engine:
  https://www.theregister.com/software/2026/06/17/apples-webkit-performance-tax-leaves-ios-browsers-stuck-in-the-slow-lane-says-microsoft/5257384
- A study that disagrees on WebKit's position (WalkFit issue #105, July 2026):
  https://github.com/ronaldlokers/WalkFit/issues/105
