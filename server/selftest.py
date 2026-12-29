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

    # result reporting with real match statistics
    r = raw_control(server, {"cmd": "submit_result", "token": t1, "won": True,
                             "legs_won": 3, "legs_played": 4, "darts": 45, "points": 1200,
                             "lwat": 1})
    assert r["ok"] and r["wins"] == 1 and r["legs_won"] == 3 and r["lwat"] == 1, r
    assert abs(r["three_dart_avg"] - 80.0) < 0.01, r
    r = raw_control(server, {"cmd": "submit_result", "token": t2, "won": False,
                             "legs_won": 1, "legs_played": 4, "darts": 30, "points": 600})
    assert r["ok"] and r["losses"] == 1 and r["matches_played"] == 1, r
    print("stats ok:", r)

    lb = raw_control(server, {"cmd": "leaderboard", "board": 0})
    assert lb["ok"] and len(lb["rows"]) >= 2, lb
    names = [row["name"] for row in lb["rows"]]
    assert names.index(u1) < names.index(u2), lb
    row1 = next(row for row in lb["rows"] if row["name"] == u1)
    assert row1["matches_won"] == 1 and row1["matches_played"] == 1, row1
    print("leaderboard ok:", lb["rows"][:2])

    # online tournament (Play It Your Way): 2-player single elimination
    tr = raw_control(server, {"cmd": "create_tournament", "token": t1, "game_mode": 7,
                              "sets": 1, "legs": 3})
    assert tr["ok"] and tr["status"] == "open", tr
    tid = tr["tournament_id"]
    tr2 = raw_control(server, {"cmd": "join_tournament", "token": t2, "tournament_id": tid})
    assert tr2["ok"] and len(tr2["players"]) == 2, tr2
    tr = raw_control(server, {"cmd": "start_tournament", "token": t1, "tournament_id": tid})
    assert tr["ok"] and tr["status"] == "active", tr
    st1 = raw_control(server, {"cmd": "tournament_status", "token": t1, "tournament_id": tid})
    st2 = raw_control(server, {"cmd": "tournament_status", "token": t2, "tournament_id": tid})
    assert st1["role"] == "host" and st1["opponent"] == u2, st1
    assert st2["role"] == "guest" and st2["opponent"] == u1, st2
    # host opens a tournament lobby carrying its rules
    host_lobby = raw_control(server, {"cmd": "open_lobby", "token": t1})
    assert host_lobby["ok"] and host_lobby["mode"] == 7 and host_lobby["sets"] == 1, host_lobby
    assert host_lobby["legs"] == 3 and host_lobby["match_id"] > 0, host_lobby
    # guest cannot see the tournament lobby until the host tunnel is up? find_lobby works anyway
    found = raw_control(server, {"cmd": "find_lobby", "token": t2})
    assert found.get("found") and found["mode"] == 7 and found["match_id"] == host_lobby["match_id"], found
    # tournament result advances/completes the bracket
    r = raw_control(server, {"cmd": "submit_result", "token": t1, "won": True,
                             "lobby_id": host_lobby["lobby_id"], "legs_won": 1, "legs_played": 1})
    assert r["ok"] and r["tournaments_won"] == 1, r
    st1 = raw_control(server, {"cmd": "tournament_status", "token": t1, "tournament_id": tid})
    assert st1["status"] == "completed" and st1["champion"] == u1 and st1["champion_you"], st1
    print("tournament ok:", st1["name"], "champion", st1["champion"])

    print("PASS")


if __name__ == "__main__":
    main()
