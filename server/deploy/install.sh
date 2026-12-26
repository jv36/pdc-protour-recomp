#!/usr/bin/env bash
# Install / update the PDC Pro Tour online server on a Linux VPS (systemd).
# Usage (as root, from the directory containing pdc_server.py and deploy/):
#   sudo bash deploy/install.sh
set -euo pipefail

SRC_DIR="$(cd "$(dirname "$0")/.." && pwd)"
APP_DIR=/opt/pdc-server
DATA_DIR=/var/lib/pdc-server
SERVICE=pdc-server

if ! command -v python3 >/dev/null 2>&1; then
    echo "python3 is required (e.g. apt-get install -y python3)" >&2
    exit 1
fi

id -u pdc >/dev/null 2>&1 || useradd --system --home-dir "$DATA_DIR" --shell /usr/sbin/nologin pdc

install -d -m 755 "$APP_DIR"
install -d -m 755 -o pdc -g pdc "$DATA_DIR"
install -m 644 "$SRC_DIR/pdc_server.py" "$APP_DIR/pdc_server.py"

install -m 644 "$SRC_DIR/deploy/pdc-server.service" "/etc/systemd/system/${SERVICE}.service"
systemctl daemon-reload
systemctl enable --now "$SERVICE"
systemctl restart "$SERVICE"

# Firewall (ufw if present; firewalld checked too)
if command -v ufw >/dev/null 2>&1; then
    ufw allow 27020/tcp >/dev/null || true
    ufw allow 27100:27199/tcp >/dev/null || true
elif command -v firewall-cmd >/dev/null 2>&1; then
    firewall-cmd --permanent --add-port=27020/tcp >/dev/null || true
    firewall-cmd --permanent --add-port=27100-27199/tcp >/dev/null || true
    firewall-cmd --reload >/dev/null || true
fi

sleep 1
systemctl --no-pager --lines=5 status "$SERVICE" || true
echo
echo "Installed. From your PC, test with:"
echo "  python server/pdc_cli.py --server <VPS-IP>:27020 ping"
