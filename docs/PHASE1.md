# Phase 1: cloud pipeline (Firebase + web page)

Goal: the board reports position, battery and signal to Firebase, a web page shows it on a map, and a harmless **ping** command makes the round trip. Lock/unlock are deliberately refused until Phase 4 (signed commands).

**Done when:** the page shows live position from the bench, "Last seen" stays green, and **Ping** returns "pong" within one report interval.

## What's in the repo
| Path | What |
|---|---|
| `firmware/src/app/` | Phase 1 firmware (`pio run -e app`) |
| `firmware/lib/Sim7670/` | Modem driver shared by both firmwares: AT port, LTE attach, GNSS, TLS/HTTP client |
| `firmware/include/secrets.example.h` | Template for the device's Firebase credentials |
| `web/public/` | Web page (`index.html`, `app.js`, `config.js`) |
| `web/database.rules.json` | Database security rules |
| `web/firebase.json` | Firebase Hosting + rules deploy config |

## 1. Create the Firebase project (Firebase console, ~10 min)
Do these steps yourself while signed in to your Google account at <https://console.firebase.google.com>:

1. **Add project** → name it e.g. `carremote-crz`. Google Analytics isn't needed. The free **Spark** plan is enough.
2. **Build → Realtime Database → Create database.** Location: **Singapore (asia-southeast1)**, the closest available to Australia. Start in **locked mode**.
3. **Build → Authentication → Get started → Sign-in method:** enable **Google** and **Email/Password**.
4. **Authentication → Users → Add user**: this is the *device's* account.
   - Email: anything correctly formatted, e.g. `crz-device@example.com` (it never receives mail).
   - Password: generate a long random one:
     ```bash
     python -c "import secrets; print(secrets.token_urlsafe(24))"
     ```
   - Note the user's **UID** from the users list.
5. **Project settings (gear) → General → Your apps → Web (`</>`)**: register an app called "CR-Z Remote". Copy the `firebaseConfig` values.

## 2. Fill in the config files
- **`web/public/config.js`**: paste `apiKey`, `authDomain`, `databaseURL`, `projectId`, `appId`. These identify the project and aren't secret.
- **`firmware/include/secrets.h`**: copy `secrets.example.h` to `secrets.h` and fill in:
  - `FIREBASE_API_KEY`: same `apiKey`
  - `FIREBASE_DB_HOST`: the `databaseURL` **without** `https://`, e.g. `carremote-crz-default-rtdb.asia-southeast1.firebasedatabase.app`
  - `DEVICE_EMAIL` / `DEVICE_PASSWORD`: the device user from step 1.4

  `secrets.h` is git-ignored. Don't commit it.

## 3. Deploy the rules and web page
From the `web/` folder (Firebase CLI is already installed on this PC):

```bash
firebase login
```

```bash
firebase use --add
```

```bash
firebase deploy --only database,hosting
```

The deploy prints your page URL: `https://<project>.web.app`.

## 4. Give your account and the device access
1. Open the page and **Sign in with Google**. It shows **"No access yet"** and your **UID**.
2. In the console: **Realtime Database → Data**. Add this structure, using the `+` next to the root:
   ```
   acl
     crz
       owner:  "<your UID from the page>"
       device: "<the device user's UID from Authentication>"
   ```
   The rules let only the device write `status`/`history`/`ack`, and only you write `cmd`.
   *Since 2026-12-13 (W1):* more owner accounts can be added as `acl/crz/owners/<UID>: true` (the single `owner` entry still works). Nobody can read or change `acl` except through the console.
3. Reload the page. It now shows the dashboard (empty until the device reports).

## 5. Flash and watch the device
From `firmware/`:

```bash
pio run -e app -t upload
```

```bash
pio device monitor
```

Expected log:
```
CarRemoteESP phase1-0.1, car 'crz', reset reason 1
[net] attaching...
[net] up: 505-03 EUTRAN-BAND3 CSQ 16 RSRP -112
[fb] signed in, token 9xx chars
[report] #0 ok fix=1 csq=16 tx=...B rx=...B opens=2
```

## 6. Test checklist
- [ ] Page shows position on the map, battery, signal, board temperature; "Last seen" is green.
- [ ] **Ping device** → "ping → pong" appears after the next report.
- [ ] **Report every** → set 1 min → the device acks "interval=60s" and reports faster.
- [ ] After 3+ reports a trail appears (history point every 3rd report).
- [ ] Unplug the LTE antenna for 5 min, then reconnect: the device recovers on its own (log shows `[recover]`).
- [ ] Press RESET: the device reconnects using its saved refresh token, without a full sign-in.
- [ ] Note the **Data used** tile after an hour, to calibrate the data budget below.

## Data budget
Each report is one `PATCH` (status, plus history every 3rd report) and one `GET` of the command slot on a shared keep-alive TLS connection. The Firebase ID token (~950 characters) goes in every request URL, so each report is about **3–4 KB**, plus ~5 KB whenever the TLS connection has to be re-opened ("TLS connections" on the page).

| Interval | Per day | Per month |
|---|---|---|
| 30 s | ~12 MB | too much for the 100 MB plan |
| 2 min (default) | ~3 MB | ~90 MB, OK for bench testing only |
| 10 min (parked target, Phase 2) | ~0.7 MB | ~20–35 MB |

Leave the bench device on 2 min or slower, and unplug it when you're not testing.

## Design notes
- **Why raw TLS instead of the modem's HTTP commands:** `AT+HTTPPARA="URL"` rejects URLs over ~600 characters, too short for `?auth=<ID token>`. The firmware instead uses the modem's TLS socket (`AT+CCHOPEN/CCHSEND`) and builds HTTP/1.1 itself. That also gives a true `PATCH` and connection reuse. Both verified on the board on 2026-11-09.
- **Clock:** the device takes UTC from the `Date:` header of Firebase responses (used for history keys). Status timestamps use Firebase's server time (`{".sv":"timestamp"}`).
- **Command replay:** the device stores the highest command `seq` in flash *before* acting, and ignores anything not newer.
- **Not yet secure enough for lock/unlock:** TLS certificates aren't verified on the cellular (modem) path yet (Phase 7), and commands aren't signed (Phase 4). *Since Phase 2.5 (A7) the Wi-Fi path verifies Google's root CAs (`google_roots.h`).* That's why the firmware refuses `lock`/`unlock` outright for now.
