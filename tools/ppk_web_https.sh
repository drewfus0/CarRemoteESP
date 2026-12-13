#!/bin/bash
# HTTPS for the PPK2 log viewer: Caddy on ports 80/443 in front of ppk-web (moved back to
# 127.0.0.1:8080). Caddy gets the Let's Encrypt certificate for ppk2.drewster.org through
# the playit tunnel and keeps serving http://rpi-PPK2.local/ on the local network.
# Run on the Pi as tester (asks for the sudo password):  bash ~/ppk/ppk_web_https.sh
# Expects Caddyfile.ppk and ppk-web.service from tools/ copied to ~/ppk/.
set -e
cd ~/ppk

# 1. Viewer back to localhost:8080 so Caddy can have ports 80 and 443.
mkdir -p ~/.config/systemd/user
cp ppk-web.service ~/.config/systemd/user/ppk-web.service
systemctl --user daemon-reload
systemctl --user restart ppk-web

# 2. Non-root services no longer need port 80: undo the earlier sysctl.
if [ -f /etc/sysctl.d/50-ppk-web.conf ]; then
  sudo rm /etc/sysctl.d/50-ppk-web.conf
  echo 1024 | sudo tee /proc/sys/net/ipv4/ip_unprivileged_port_start >/dev/null
fi

# 3. Caddy from Debian, with our config.
sudo apt install -y caddy
[ -f /etc/caddy/Caddyfile ] && sudo cp /etc/caddy/Caddyfile /etc/caddy/Caddyfile.orig
sudo cp Caddyfile.ppk /etc/caddy/Caddyfile
sudo caddy validate --config /etc/caddy/Caddyfile --adapter caddyfile
sudo systemctl enable caddy
sudo systemctl restart caddy
sleep 5
systemctl is-active caddy
systemctl --user is-active ppk-web
echo "Certificate: sudo journalctl -u caddy -n 30 | grep -i certificate"
echo "Viewer: https://ppk2.drewster.org/  and  http://$(hostname).local/"
