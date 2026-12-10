---
name: web-deploy
description: Deploy the web page and Realtime Database rules from web/ to Firebase (project carremote-crz), after checking the rules and testing the page locally. Use when the user asks to deploy, publish or push the page, site or rules.
disable-model-invocation: true
---

# Web deploy

Deploys `web/public/` (hosting) and `web/database.rules.json` (rules) to the Firebase project
`carremote-crz` (see `web/.firebaserc`). The device and the page both depend on the rules, so a bad
rule can lock the car out of its own data.

## Steps

1. **Check what changed:** `git diff --stat -- web/` plus untracked files under `web/public/`.
   If nothing under `web/` changed, say so and ask whether to deploy anyway.

2. **Check the rules** if `database.rules.json` changed:
   - It must parse: `python -c "import json,sys; json.load(open(sys.argv[1]))" web/database.rules.json`.
   - Top-level `.read`/`.write` stay `false`. `acl` stays closed. `ota` stays `.write: false`
     (only the admin CLI writes it, from `ota_publish.py`).
   - Each `cars/$car` write rule must check `auth.uid` against `acl/$car/device` or `owner`.
     Treat any `true`, or a check on `auth != null` alone, as a blocker: show the rule and stop.
   - Every path the firmware writes (`status`, `history`, `ack`, `log`, `wifiscan`, `otaStatus`,
     `diag`, `alerts`, `config`) still has a write rule for the device. Grep `firmware/src/app/`
     for any new path and confirm it is covered.

3. **Test the page locally.** Start the `web` preview (`.claude/launch.json`, port 5055), load
   `index.html` and `data.html`, and check the console for errors. Sign-in needs the real Google
   account, so do not try to sign in; a clean load with no script errors is enough.

4. **Deploy** from `web/`:
   ```
   firebase deploy --only database,hosting
   ```
   Use `--only hosting` or `--only database` if only one side changed. Report the hosting URL it
   prints, and any error in full.

5. **Confirm** by loading the hosting URL in the browser pane and checking the console. Hosting
   sends `Cache-Control: no-cache`, so a normal reload shows the new version.

6. Commit the `web/` changes on `main` if they aren't committed yet (ask first if the user
   didn't ask for a commit). Do not push unless asked.
