"""Publish the app firmware for over-the-air update (Phase 2.5 A9).

Builds `pio run -e app`, splits .pio/build/app/firmware.bin into base64 chunks and writes them
to the Realtime Database with the Firebase CLI (admin access, so it bypasses the rules):

    /ota/<car>/chunks/<n>   base64 of CHUNK bytes
    /ota/<car>/manifest     {version, size, sha256, chunkSize, chunks, notes, publishedAt}

Chunks are written first and the manifest last, so a device never sees a manifest for chunks
that aren't there yet. Then trigger the update from the page (Debug > Update firmware).

Usage (from the firmware folder):
    python tools/ota_publish.py ["release notes"] [--no-build] [--car crz]
"""
import base64
import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile

CHUNK = 16384
HERE = os.path.dirname(os.path.abspath(__file__))
FW_DIR = os.path.dirname(HERE)
WEB_DIR = os.path.join(os.path.dirname(FW_DIR), "web")  # holds firebase.json / .firebaserc


def firebase(*args, capture=False):
    env = dict(os.environ, MSYS_NO_PATHCONV="1")
    cmd = "firebase " + " ".join(f'"{a}"' if " " in a else a for a in args)
    r = subprocess.run(cmd, cwd=WEB_DIR, shell=True, env=env, capture_output=capture, text=True)
    if r.returncode != 0:
        sys.exit(f"firebase {' '.join(args)} failed:\n{r.stderr if capture else ''}")
    return r.stdout if capture else ""


def main():
    args = sys.argv[1:]
    build = "--no-build" not in args
    car = "crz"
    if "--car" in args:
        car = args[args.index("--car") + 1]
    notes = next((a for a in args if not a.startswith("--") and a != car), "")

    config = open(os.path.join(FW_DIR, "src", "app", "config.h"), encoding="utf-8").read()
    version = re.search(r'#define FW_VERSION "([^"]+)"', config).group(1)

    if build:
        pio = os.path.expanduser(r"~\.platformio\penv\Scripts\pio.exe")
        if subprocess.run([pio, "run", "-e", "app"], cwd=FW_DIR).returncode != 0:
            sys.exit("build failed")

    running = firebase("database:get", f"/cars/{car}/status/fw", capture=True).strip().strip('"')
    if running == version:
        sys.exit(f"The device already runs {version}. Bump FW_VERSION in src/app/config.h first.")

    data = open(os.path.join(FW_DIR, ".pio", "build", "app", "firmware.bin"), "rb").read()
    sha = hashlib.sha256(data).hexdigest()
    chunks = {str(i): base64.b64encode(data[o:o + CHUNK]).decode() for i, o in enumerate(range(0, len(data), CHUNK))}
    manifest = {
        "version": version, "size": len(data), "sha256": sha, "chunkSize": CHUNK,
        "chunks": len(chunks), "notes": notes, "publishedAt": {".sv": "timestamp"},
    }
    print(f"{version}: {len(data)} bytes, {len(chunks)} chunks, sha256 {sha[:16]}…")

    with tempfile.TemporaryDirectory() as tmp:
        cpath = os.path.join(tmp, "chunks.json")
        mpath = os.path.join(tmp, "manifest.json")
        json.dump(chunks, open(cpath, "w"))
        json.dump(manifest, open(mpath, "w"))
        print("uploading chunks…")
        firebase("database:set", f"/ota/{car}/chunks", cpath, "--force")
        firebase("database:set", f"/ota/{car}/manifest", mpath, "--force")

    print(f"Published {version} (was running {running or 'unknown'}).")
    print("Install it from the page: Debug > Update firmware (Wi-Fi), or tick 'allow cellular' "
          f"(~{len(data) * 4 // 3 // 1024 + 20} KB of mobile data).")


if __name__ == "__main__":
    main()
