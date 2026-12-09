# Controlling the dock from an iPhone with Bluefy

> **Result of the check (9 November 2026): Bluefy does not work.**
> The nginx logs show that Bluefy 3.9.3 **downloads** the page from the local
> address (200, four times) but **does not display it**: a white screen. Over
> https there were no requests to the server at all (zero TLS handshakes), so the
> browser failed before it reached the network. Plain Safari with the same page
> works. Conclusion: this does not apply to Bluefy, and the path "control the dock
> from an iPhone over Bluetooth" was implemented natively, see
> `drone-in-a-box-app/README-dock-app.md`, section "iOS: Bluetooth over
> CoreBluetooth".
>
> The guide below is kept as a record of what was checked and why.

Checked on 9 November 2026. The dock is an ESP32 with the BLE name `dock-0b50`,
the access point `drone-in-a-box` / `liftmotor`, address `192.168.4.1`. The app is
served by the MacBook over `https://<macbook IP>:8443`.

## What BOOT is

It is a button on the ESP32 board, labelled **BOOT** or **IO0**, next to the USB
connector (on a devkit board there is a second button next to it, **EN**). Pressing
BOOT opens the dock's "pairing window" for 60 seconds: during those 60 seconds the
dock is ready to hand out its key to whoever asks.

It is only needed for the "take the key over the network" path. If the key is typed
in by hand into the **Device key** field, BOOT does not have to be pressed at all.

## Why Safari will not do it

Safari on iOS has no `navigator.bluetooth`: every browser on iOS has to use WebKit,
and the API is not in WebKit and there is no flag for it either (caniuse: Safari on
iOS 3.2 to 27.2, "Not supported"; WHATWG: "not supported and no plan"). A PWA and
"Add to Home Screen" are the same WebKit. That is why Bluefy was needed: a separate
browser for iOS with its own Bluetooth stack, where pages get real Web Bluetooth.

## Route A: the dock directly (if Bluefy gives Web Bluetooth over http)

Neither the CA, nor the MacBook, nor Docker is needed.

1. [ ] Press **BOOT** on the dock (the pairing window is 60 s).
2. [ ] Phone: **Settings, Cellular, Cellular Data off**.
   The dock's access point has no internet, iOS falls back to LTE after a few
   seconds and `192.168.4.1` becomes unreachable.
3. [ ] Phone: **Settings, Wi-Fi, `drone-in-a-box`**, password `liftmotor`.
   If iOS asks about the local network, allow it.
4. [ ] Open `http://192.168.4.1/` in **Bluefy**.
5. [ ] Tap **Pair** (the pairing window is still open): the key is stored on the
   phone.
6. [ ] Tap **Connect over Bluetooth** and pick `dock-0b50`.
7. [ ] Done: Home / Top / Extend / Retract / Stop work over BLE.

## Route B: the app on the MacBook (https, secure context)

The page is served by the MacBook, and there the origin counts as trusted, so Web
Bluetooth is available. The phone stays on the home Wi-Fi: it reaches the dock over
the air (BLE), not over the network.

1. [ ] **Turn cellular data off** (Settings, Cellular, Cellular Data).
2. [ ] The phone is on the **home Wi-Fi** (network `192.168.178.x`), Bluetooth on.
3. [ ] Find the MacBook's IP:

```bash
ipconfig getifaddr en0
```

4. [ ] Open `http://<IP>:8080/` in **Bluefy**: plain http, no certificate. This
   checks that Bluefy loads pages at all and that the phone sees the MacBook. Our
   app should open.
5. [ ] Download the CA: open `http://<IP>:8080/ca.crt` and save the file. (Over
   http, which is why no trusted certificate is needed to download it.)
6. [ ] Settings, **Profile Downloaded**, **Install**, then the phone's passcode.
7. [ ] Settings, **General, About, Certificate Trust Settings** and enable the
   toggle next to "Dock Dev CA".
8. [ ] Open `https://<IP>:8443/` in **Bluefy**.
9. [ ] In the **Device key** field (chip **Optional**) paste the key. Print it with
   `K` on the dock's serial console:

```bash
# on the dock's serial console: press K, it prints the 64 hex characters
```

10. [ ] **Connect over Bluetooth**, pick `dock-0b50`, done.

The key does not have to be typed in at all if **BOOT** is pressed on the dock: the
app takes it from the `pairing` characteristic. But then iOS shows the system
pairing request, and it has to be accepted.

The dock's CA and the Docker stand's CA are the same file (`Dock Dev CA`), so only
one certificate is installed on the phone: `~/Desktop/dock-ca.crt`.

## If the MacBook's IP changed

The stand's certificate was issued for one specific IP. When the address changes,
the page starts failing (in Bluefy that looks like "OOPS"). One command fixes it:
it reissues the certificate for the current IP and recreates the container.

```bash
bash drone-in-a-box-app/docker/tools/refresh_stand_cert.sh
```

The CA does not change, so the profile installed on the phone stays valid.

## Diagnostics instead of guesses

The `diag.html` page is served by the stand and says straight away what the browser
can do: secure context, `navigator.bluetooth` present, `localStorage` accessible.
The report is copied with one button.

| what to open | what it shows |
|---|---|
| `http://<IP>:8080/diag.html` | whether the local page loads at all; the secure context is `false`, which is normal over http |
| `https://<IP>:8443/diag.html` | the same, but now in a secure context: if `navigator.bluetooth: present`, the browser is ready for BLE |

Checked from the Mac: the network and the certificate are fine (Docker listens on
`*:8080` and `*:8443`, the macOS firewall is off, `curl --cacert` returns 200). If
the app opens in Safari but not in Bluefy, the network is not the problem and the
question is Bluefy.

## What "OOPS" means

Bluefy shows any failed page load that way.

| cause | how to check | what to do |
|---|---|---|
| Bluefy has no permission for the local network | Settings, Privacy and Security, Local Network, Bluefy | enable it; if Bluefy is not in the list, the request appears on the first attempt to open a local address and has to be accepted |
| the address does not match the certificate | `curl -s -o /dev/null -w "%{http_code}" --cacert docker/tls/ca.crt https://<IP>:8443/` is not 200 | `refresh_stand_cert.sh` |
| the phone fell back to cellular data | Settings, Wi-Fi: the network is connected | turn cellular data off |
| the address was typed without `http://` | Bluefy searched for it | use the address with the scheme and both slashes |
| the CA is not installed or not enabled | `https://` does not load, `http://` does | steps 5 to 7 of route B |
| Bluefy does not load any page at all | even `http://example.com` shows OOPS | reinstall or update Bluefy |

## Checking that the commands arrive

```bash
cd dock-ble
python3 esp32_dock/tools/capture_log.py --selftest   # wait for: BLE:   e -> ...
```

## Limitations

- **Dead-man, 1.5 s.** While the page is in the foreground it polls the status every
  400 ms and keeps the drive alive. Minimise Bluefy or lock the screen and the dock
  stops by itself. That is protection, not a fault.
- **Route B:** the app over the network (the http buttons) goes to the mock dock in
  Docker, not to the real board. In route B the real dock is only reachable over
  BLE.
- **Route A:** the dock's page over http is not a secure context, so the
  "Bluetooth" card will never appear in plain Safari. In route A it appears only
  because Bluefy unlocks the API on http.
