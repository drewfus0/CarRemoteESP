#!/bin/bash
# Install the playit.gg agent on the Pi (from playit's own apt repository, as in the
# playit-agent README) and start it as a system service.
# Run on the Pi as tester (asks for the sudo password):  bash ~/ppk/playit_install.sh
# Afterwards: `playit setup` once to link the agent to your playit.gg account, then add a
# tunnel on playit.gg to local 127.0.0.1:80 (the ppk-web viewer).
set -e

curl -SsL https://playit-cloud.github.io/ppa/key.gpg | gpg --dearmor \
  | sudo tee /etc/apt/trusted.gpg.d/playit.gpg >/dev/null
echo "deb [signed-by=/etc/apt/trusted.gpg.d/playit.gpg] https://playit-cloud.github.io/ppa/data ./" \
  | sudo tee /etc/apt/sources.list.d/playit-cloud.list >/dev/null
sudo apt update
sudo apt install -y --no-install-recommends playit   # no desktop window on a headless Pi

sudo systemctl enable --now playit
systemctl is-active playit
echo "Now run: playit setup   (then open the link it prints to add this Pi to your account)"
