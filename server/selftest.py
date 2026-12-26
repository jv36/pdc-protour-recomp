#!/usr/bin/env python3
"""Quick end-to-end self test of the server control + relay logic (no game needed)."""
import json
import secrets
import socket
import sys
import threading
import time

sys.path.insert(0, __file__.rsplit("\\", 1)[0].rsplit("/", 1)[0])
from pdc_cli import request, derive


def raw_control(server, req):
    return request(server, req)


def main():
    server = sys.argv[1] if len(sys.argv) > 1 else "127.0.0.1:27020"
    u1 = "testa" + secrets.token_hex(2)
    u2 = "testb" + secrets.token_hex(2)
    for user in (u1, u2):
        salt = secrets.token_hex(16)
        r = raw_control(server, {"cmd": "register", "user": user, "salt": salt, "proof": derive("pw", salt)})
        assert r["ok"], r
    r1 = raw_control(server, {"cmd": "auth_salt", "user": u1})
    t1 = raw_control(server, {"cmd": "login", "user": u1, "proof": derive("pw", r1["salt"])})["token"]
    r2 = raw_control(server, {"cmd": "auth_salt", "user": u2})
    t2 = raw_control(server, {"cmd": "login", "user": u2, "proof": derive("pw", r2["salt"])})["token"]

    open_r = raw_control(server, {"cmd": "open_lobby", "token": t1})
    assert open_r["ok"], open_r
    port = open_r["relay_port"]
    print("lobby", open_r)

    host = socket.create_connection(("127.0.0.1", port), timeout=3)
    time.sleep(0.2)
    find_r = raw_control(server, {"cmd": "find_lobby", "token": t2})
    assert find_r.get("found"), find_r
    assert find_r["relay_port"] == port
    print("find", find_r)

    # host sends a greeting while no guest is attached (must be buffered by the relay)
    host.sendall(b"HELLO-FROM-HOST")
    guest = socket.create_connection(("127.0.0.1", port), timeout=3)

    got_host = guest.recv(64)
    assert got_host == b"HELLO-FROM-HOST", got_host
    guest.sendall(b"HELLO-FROM-GUEST")
    got_guest = host.recv(64)
    assert got_guest == b"HELLO-FROM-GUEST", got_guest
    print("relay bidirectional ok")

    # guest disconnects -> host stays; a second guest can attach
    guest.close()
    time.sleep(0.3)
    guest2 = socket.create_connection(("127.0.0.1", port), timeout=3)
    guest2.sendall(b"SECOND-GUEST")
    assert host.recv(64) == b"SECOND-GUEST"
    print("relay guest reconnect ok")

    # result reporting
    r = raw_control(server, {"cmd": "submit_result", "token": t1, "won": True})
    assert r["ok"] and r["wins"] == 1, r
    r = raw_control(server, {"cmd": "submit_result", "token": t2, "won": False})
    assert r["ok"] and r["losses"] == 1, r
    print("stats ok:", r)

    print("PASS")


if __name__ == "__main__":
    main()
