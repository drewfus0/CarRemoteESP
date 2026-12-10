---
name: ota-release
description: Release a new app firmware version over the air. Bumps FW_VERSION, builds `pio run -e app`, publishes with tools/ota_publish.py, and commits. Use when the user asks to release, publish, ship or OTA the firmware.
disable-model-invocation: true
argument-hint: "[release notes]"
---

# OTA release

Publishes the app firmware to `/ota/<car>/` in the Realtime Database. The device installs it only when the user triggers it from the page (Debug > Update firmware), so this skill never installs anything by itself.

## Steps

1. **Check the tree.** Run `git status` and `git diff --stat`. Firmware changes since the last
   release must be the ones meant for this release. If unrelated work is mixed in, ask before going on.

2. **Bump the version** in `firmware/src/app/config.h`:
   `#define FW_VERSION "phase2.5-0.NN"`, so increase the last number by one. Keep the phase prefix
   unless the user names a new phase. Never reuse a version: `ota_publish.py` refuses to
   publish the version the device already runs.

3. **Build** from `firmware/`:
   ```
   pio run -e app
   ```
   Stop on any error or new warning, and show it. If `secrets.h` is missing, the build warns
   "building with placeholder values": do not publish that build.

4. **Release notes.** Use `$ARGUMENTS` if given. Otherwise, write one short line from the diff
   (what changed for the device's behaviour) and show it to the user.

5. **Publish** from `firmware/` (the build is already done):
   ```
   python tools/ota_publish.py "<notes>" --no-build
   ```
   Add `--car <id>` only if the user names another car (default `crz`). The script needs a
   logged-in Firebase CLI. If it says the device already runs this version, go back to step 2.
   Report the size, chunk count and the cellular data estimate it prints.

6. **Commit** on `main` (no branches), with the version bump and the firmware changes:
   `Firmware 0.NN: <summary>`, matching earlier commits such as
   "Firmware 0.19: phase markers for the PPK2 logic port". Do not push unless asked.

7. **Tell the user** to install it from the page: Debug > Update firmware on Wi-Fi, or tick
   "allow cellular". Afterwards the device reports `status/fw`. Check it with
   `firebase database:get /cars/crz/status/fw` (from `web/`) once the user says it's installed.
   OTA has rollback, so a version that fails to boot reverts to the previous one. If `fw` still shows the old version after
   an install, read `/cars/crz/otaStatus` and the remote log (`/cars/crz/log`) for the reason.

## Notes
- Add a dated line to the matching PHASE doc for behaviour changes (see the `phase-notes` skill).
- Do not edit `secrets.h` or commit it.
