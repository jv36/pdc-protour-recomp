# PDC Pro Tour online server

Single-file Python 3 (stdlib only: `asyncio` + `sqlite3`) server for accounts, lobby
directory, TCP relay for the game's peer stream, and W/L stats.

## Run locally (development)

```bash
python server/pdc_server.py --host 127.0.0.1 --port 27020 \
  --relay-base 27100 --relay-max 27200 --db server/pdc_server.db
```

The launcher's **Server** field defaults to `127.0.0.1:27020` (set it to `<vps-ip>:27020`
for online play). Quick checks:

```bash
python server/pdc_cli.py --server 127.0.0.1:27020 ping
python server/pdc_cli.py --server 127.0.0.1:27020 register <name> <password>
python server/pdc_cli.py --server 127.0.0.1:27020 leaderboard
python server/selftest.py 127.0.0.1:27020      # protocol + relay self test
```

## Run on a VPS (systemd)

Requirements: any small Linux VPS with `python3` (>= 3.9) and `systemd`; open inbound TCP
**27020** (control) and **27100–27199** (relay ports; one port per open lobby, 100
concurrent lobbies by default).

From the repo copy on the VPS (or copy `server/` over with `scp -r server user@vps:/tmp/pdc-server`):

```bash
cd /tmp/pdc-server            # directory containing pdc_server.py and deploy/
sudo bash deploy/install.sh
```

`install.sh` creates a `pdc` system user, installs the server to `/opt/pdc-server`, the DB to
`/var/lib/pdc-server/pdc.db`, installs + enables `pdc-server.service`, and opens the firewall
with `ufw`/`firewalld` if present. Also open the same ports in your cloud provider's firewall /
security group (e.g. Oracle/Hetzner/AWS) if you use one.

Verify from your PC:

```bash
python server/pdc_cli.py --server <VPS-IP>:27020 ping
```

Service management / logs / backup:

```bash
sudo systemctl status pdc-server
sudo journalctl -u pdc-server -f
sudo cp /var/lib/pdc-server/pdc.db /root/pdc-backup-$(date +%F).db   # backups (accounts + W/L)
```

Update after pulling a new server version:

```bash
sudo install -m 644 server/pdc_server.py /opt/pdc-server/pdc_server.py
sudo systemctl restart pdc-server
```

Tuning: `--relay-base`/`--relay-max` change the relay port range (keep the firewall range in
sync); `--port` changes the control port.
