#!/usr/bin/env python3
"""Tiny command-line client for the PDC online server (also handy for testing).

Usage:
  python pdc_cli.py --server 127.0.0.1:27020 ping
  python pdc_cli.py --server 127.0.0.1:27020 register <user> <password>
  python pdc_cli.py --server 127.0.0.1:27020 login <user> <password>
  python pdc_cli.py --server 127.0.0.1:27020 leaderboard
"""
import argparse
import hashlib
import json
import secrets
import socket
import sys

ITERATIONS = 120000


def request(server, req, timeout=4.0):
    host, _, port = server.rpartition(":")
    if not host:
        host, port = server, "27020"
    with socket.create_connection((host, int(port)), timeout=timeout) as s:
        s.sendall((json.dumps(req, separators=(",", ":")) + "\n").encode())
        data = b""
        while not data.endswith(b"\n"):
            chunk = s.recv(65536)
            if not chunk:
                break
            data += chunk
    return json.loads(data.decode("utf-8", "replace") or "{}")


def derive(password: str, salt_hex: str) -> str:
    return hashlib.pbkdf2_hmac("sha256", password.encode(), bytes.fromhex(salt_hex), ITERATIONS).hex()


def register(server, user, password):
    salt = secrets.token_hex(16)
    proof = derive(password, salt)
    return request(server, {"cmd": "register", "user": user, "salt": salt, "proof": proof})


def login(server, user, password):
    r = request(server, {"cmd": "auth_salt", "user": user})
    if not r.get("ok"):
        return r
    return request(server, {"cmd": "login", "user": user, "proof": derive(password, r["salt"])})


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--server", default="127.0.0.1:27020")
    ap.add_argument("cmd", choices=["ping", "register", "login", "leaderboard"])
    ap.add_argument("args", nargs="*")
    a = ap.parse_args()
    if a.cmd == "ping":
        r = request(a.server, {"cmd": "ping"})
    elif a.cmd == "register":
        r = register(a.server, a.args[0], a.args[1])
    elif a.cmd == "login":
        r = login(a.server, a.args[0], a.args[1])
    else:
        r = request(a.server, {"cmd": "leaderboard"})
    print(json.dumps(r, indent=2))
    sys.exit(0 if r.get("ok") else 1)


if __name__ == "__main__":
    main()
