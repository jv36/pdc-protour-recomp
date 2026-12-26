#!/usr/bin/env python3
"""PDC Pro Tour online server: accounts, lobby directory, TCP relay and W/L stats.

Single-process asyncio + SQLite. Two kinds of TCP listeners:
  * control port (default 27020): newline-delimited JSON requests (accounts/lobbies/stats)
  * relay ports (default range 27100..27199): one asyncio TCP server per open lobby; the
    host's tunnel connects first, then the joiner's redirected title connection; bytes are
    forwarded transparently in both directions.

Run:  python pdc_server.py --host 0.0.0.0 --port 27020 --relay-base 27100 --relay-max 27200
"""
import argparse
import asyncio
import json
import re
import secrets
import sqlite3
import time

USER_RE = re.compile(r"^[A-Za-z0-9_]{3,15}$")
HEARTBEAT_TIMEOUT = 6.0


class Lobby:
    def __init__(self, lobby_id, port, owner, host_xuid):
        self.id = lobby_id
        self.port = port
        self.owner = owner
        self.host_name = owner
        self.host_xuid = host_xuid
        self.state = "waiting_host"  # waiting_host -> open -> joining -> paired (-> open)
        self.server = None
        self.host = None             # (StreamReader, StreamWriter)
        self.guest = None            # (StreamReader, StreamWriter)
        self.closed = False
        self.joining_since = 0.0
        self.last_heartbeat = time.time()

    def writers(self):
        out = []
        for pair in (self.host, self.guest):
            if pair:
                out.append(pair[1])
        return out


class Server:
    def __init__(self, args):
        self.args = args
        self.db = sqlite3.connect(args.db)
        self.db.row_factory = sqlite3.Row
        self.db.execute("PRAGMA journal_mode=WAL")
        self.db.executescript(
            """
            CREATE TABLE IF NOT EXISTS accounts (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                username TEXT NOT NULL UNIQUE COLLATE NOCASE,
                salt TEXT NOT NULL,
                proof TEXT NOT NULL,
                xuid TEXT NOT NULL,
                wins INTEGER NOT NULL DEFAULT 0,
                losses INTEGER NOT NULL DEFAULT 0,
                created INTEGER NOT NULL
            );
            CREATE TABLE IF NOT EXISTS sessions (
                token TEXT PRIMARY KEY,
                username TEXT NOT NULL,
                created INTEGER NOT NULL
            );
            """
        )
        self.db.commit()
        self.lobbies = {}
        self.next_lobby = 1
        self.used_ports = set()

    # ----- accounts -------------------------------------------------------
    def account_by_token(self, token):
        if not token:
            return None
        return self.db.execute(
            "SELECT a.* FROM sessions s JOIN accounts a ON a.username = s.username WHERE s.token = ?",
            (token,),
        ).fetchone()

    @staticmethod
    def account_dict(row):
        return {"name": row["username"], "xuid": row["xuid"], "wins": row["wins"], "losses": row["losses"]}

    async def handle_request(self, req):
        cmd = req.get("cmd", "")
        if cmd == "ping":
            return {"ok": True, "pong": True}
        if cmd == "register":
            return self.cmd_register(req)
        if cmd == "auth_salt":
            return self.cmd_auth_salt(req)
        if cmd == "login":
            return self.cmd_login(req)
        if cmd == "token_login":
            return self.cmd_token_login(req)
        if cmd == "open_lobby":
            return await self.cmd_open_lobby(req)
        if cmd == "find_lobby":
            return await self.cmd_find_lobby(req)
        if cmd == "heartbeat":
            return self.cmd_heartbeat(req)
        if cmd == "close_lobby":
            return await self.cmd_close_lobby(req)
        if cmd == "submit_result":
            return self.cmd_submit_result(req)
        if cmd == "leaderboard":
            return self.cmd_leaderboard()
        return {"ok": False, "error": "unknown_cmd"}

    def cmd_register(self, req):
        user = str(req.get("user", ""))
        salt = str(req.get("salt", ""))
        proof = str(req.get("proof", ""))
        if not USER_RE.match(user):
            return {"ok": False, "error": "bad_username"}
        if len(salt) < 16 or len(proof) < 32:
            return {"ok": False, "error": "bad_auth"}
        if self.db.execute("SELECT 1 FROM accounts WHERE username = ?", (user,)).fetchone():
            return {"ok": False, "error": "name_taken"}
        xuid = secrets.token_hex(8).upper()
        while xuid == "0000000000000000":
            xuid = secrets.token_hex(8).upper()
        self.db.execute(
            "INSERT INTO accounts (username, salt, proof, xuid, created) VALUES (?, ?, ?, ?, ?)",
            (user, salt, proof, xuid, int(time.time())),
        )
        self.db.commit()
        row = self.db.execute("SELECT * FROM accounts WHERE username = ?", (user,)).fetchone()
        print(f"[account] registered {row['username']} xuid={row['xuid']}", flush=True)
        return {"ok": True, **self.account_dict(row)}

    def cmd_auth_salt(self, req):
        user = str(req.get("user", ""))
        row = self.db.execute("SELECT salt FROM accounts WHERE username = ?", (user,)).fetchone()
        if not row:
            return {"ok": False, "error": "no_such_user"}
        return {"ok": True, "salt": row["salt"]}

    def cmd_login(self, req):
        user = str(req.get("user", ""))
        proof = str(req.get("proof", ""))
        row = self.db.execute("SELECT * FROM accounts WHERE username = ?", (user,)).fetchone()
        if not row or not secrets.compare_digest(row["proof"], proof):
            return {"ok": False, "error": "bad_credentials"}
        token = secrets.token_hex(16)
        self.db.execute(
            "INSERT INTO sessions (token, username, created) VALUES (?, ?, ?)",
            (token, row["username"], int(time.time())),
        )
        self.db.commit()
        return {"ok": True, "token": token, **self.account_dict(row)}

    def cmd_token_login(self, req):
        row = self.account_by_token(str(req.get("token", "")))
        if not row:
            return {"ok": False, "error": "bad_token"}
        return {"ok": True, **self.account_dict(row)}

    # ----- lobbies / matchmaking -----------------------------------------
    async def cmd_open_lobby(self, req):
        row = self.account_by_token(req.get("token"))
        if not row:
            return {"ok": False, "error": "bad_token"}
        for lobby in list(self.lobbies.values()):
            if lobby.owner.lower() == row["username"].lower():
                await self.close_lobby(lobby)
        port = None
        for p in range(self.args.relay_base, self.args.relay_max):
            if p not in self.used_ports:
                port = p
                break
        if port is None:
            return {"ok": False, "error": "relay_full"}
        lobby = Lobby(self.next_lobby, port, row["username"], row["xuid"])
        self.next_lobby += 1
        self.used_ports.add(port)
        try:
            lobby.server = await asyncio.start_server(
                lambda r, w, lob=lobby: self.handle_relay_connect(lob, r, w),
                host="0.0.0.0", port=port,
            )
        except OSError:
            self.used_ports.discard(port)
            return {"ok": False, "error": "relay_bind_failed"}
        self.lobbies[lobby.id] = lobby
        print(f"[lobby {lobby.id}] opened by {row['username']} on relay port {port}", flush=True)
        return {"ok": True, "lobby_id": lobby.id, "relay_port": port}

    async def cmd_find_lobby(self, req):
        row = self.account_by_token(req.get("token"))
        if not row:
            return {"ok": False, "error": "bad_token"}
        now = time.time()
        # drop stale lobbies whose host stopped heartbeating
        for lobby in list(self.lobbies.values()):
            if now - lobby.last_heartbeat > HEARTBEAT_TIMEOUT:
                await self.close_lobby(lobby)
        for lobby in list(self.lobbies.values()):
            if lobby.closed or lobby.owner.lower() == row["username"].lower():
                continue
            if lobby.state == "joining" and now - lobby.joining_since < 10.0:
                continue
            if lobby.state in ("open", "joining"):
                lobby.state = "joining"
                lobby.joining_since = now
                print(f"[lobby {lobby.id}] {row['username']} matched -> {lobby.owner} (port {lobby.port})", flush=True)
                return {
                    "ok": True, "found": True, "lobby_id": lobby.id, "relay_port": lobby.port,
                    "host_name": lobby.host_name, "host_xuid": lobby.host_xuid,
                }
        return {"ok": True, "found": False}

    def cmd_heartbeat(self, req):
        row = self.account_by_token(req.get("token"))
        if not row:
            return {"ok": False, "error": "bad_token"}
        for lobby in self.lobbies.values():
            if lobby.owner.lower() == row["username"].lower():
                lobby.last_heartbeat = time.time()
                return {"ok": True, "lobby_id": lobby.id}
        return {"ok": True, "lobby_id": 0}

    async def cmd_close_lobby(self, req):
        row = self.account_by_token(req.get("token"))
        if not row:
            return {"ok": False, "error": "bad_token"}
        for lobby in list(self.lobbies.values()):
            if lobby.owner.lower() == row["username"].lower():
                await self.close_lobby(lobby)
        return {"ok": True}

    async def close_lobby(self, lobby):
        if lobby.closed:
            return
        lobby.closed = True
        self.lobbies.pop(lobby.id, None)
        self.used_ports.discard(lobby.port)
        if lobby.server:
            lobby.server.close()
        for w in lobby.writers():
            try:
                w.close()
            except Exception:
                pass
        lobby.host = None
        lobby.guest = None
        if lobby.server:
            try:
                await asyncio.wait_for(lobby.server.wait_closed(), 1.0)
            except Exception:
                pass
        print(f"[lobby {lobby.id}] closed (port {lobby.port})", flush=True)

    # ----- relay ----------------------------------------------------------
    async def handle_relay_connect(self, lobby, reader, writer):
        if lobby.closed:
            writer.close()
            return
        peer = writer.get_extra_info("peername")
        if lobby.host is None:
            # Host tunnel (the host hook bridges this to its local 127.0.0.1:27010 listener).
            lobby.host = (reader, writer)
            lobby.state = "open"
            lobby.last_heartbeat = time.time()
            print(f"[lobby {lobby.id}] host tunnel connected from {peer}", flush=True)
            return
        if lobby.guest is not None:
            writer.close()
            return
        lobby.guest = (reader, writer)
        lobby.state = "paired"
        print(f"[lobby {lobby.id}] guest connected from {peer}", flush=True)
        host_reader, host_writer = lobby.host
        t_host = asyncio.create_task(pipe("host", host_reader, writer))
        t_guest = asyncio.create_task(pipe("guest", reader, host_writer))
        done, pending = await asyncio.wait({t_host, t_guest}, return_when=asyncio.FIRST_COMPLETED)
        for t in pending:
            t.cancel()
        host_dead = False
        for t in done:
            try:
                label, kind = t.result()
            except Exception:
                continue
            if label == "host":
                host_dead = True       # host tunnel stopped reading/closed
            elif kind == "error":
                host_dead = True       # could not write to host writer
        try:
            writer.close()
        except Exception:
            pass
        if lobby.guest and lobby.guest[1] is writer:
            lobby.guest = None
        if host_dead or lobby.closed:
            await self.close_lobby(lobby)
        else:
            lobby.state = "open"
            lobby.last_heartbeat = time.time()
            print(f"[lobby {lobby.id}] guest disconnected; waiting for next guest", flush=True)

    # ----- stats ----------------------------------------------------------
    def cmd_submit_result(self, req):
        row = self.account_by_token(req.get("token"))
        if not row:
            return {"ok": False, "error": "bad_token"}
        won = bool(req.get("won"))
        col = "wins" if won else "losses"
        self.db.execute(f"UPDATE accounts SET {col} = {col} + 1 WHERE id = ?", (row["id"],))
        self.db.commit()
        row = self.account_by_token(req.get("token"))
        print(f"[stats] {row['username']} {'won' if won else 'lost'} -> {row['wins']}W-{row['losses']}L", flush=True)
        return {"ok": True, **self.account_dict(row)}

    def cmd_leaderboard(self):
        rows = self.db.execute(
            "SELECT username, xuid, wins, losses FROM accounts ORDER BY wins DESC, losses ASC LIMIT 50"
        ).fetchall()
        return {"ok": True, "rows": [
            {"name": r["username"], "xuid": r["xuid"], "wins": r["wins"], "losses": r["losses"]}
            for r in rows
        ]}


async def pipe(label, reader, writer):
    """Copy bytes from reader to writer. Returns (label, 'eof'|'error')."""
    try:
        while True:
            data = await reader.read(65536)
            if not data:
                return (label, "eof")
            writer.write(data)
            await writer.drain()
    except Exception:
        return (label, "error")


async def handle_control(server, reader, writer):
    try:
        while True:
            line = await reader.readline()
            if not line:
                break
            try:
                req = json.loads(line.decode("utf-8", "replace"))
            except Exception:
                req = {}
            resp = await server.handle_request(req)
            writer.write((json.dumps(resp, separators=(",", ":")) + "\n").encode())
            await writer.drain()
    except Exception:
        pass
    finally:
        try:
            writer.close()
        except Exception:
            pass


async def prune_loop(srv):
    """Close lobbies whose host stopped heartbeating (host process exited / lost connection)."""
    while True:
        await asyncio.sleep(2.0)
        now = time.time()
        for lobby in list(srv.lobbies.values()):
            if now - lobby.last_heartbeat > HEARTBEAT_TIMEOUT:
                await srv.close_lobby(lobby)


async def main_async(args):
    srv = Server(args)
    tcp = await asyncio.start_server(lambda r, w: handle_control(srv, r, w), host=args.host, port=args.port)
    print(f"PDC server listening: control {args.host}:{args.port}, relay ports "
          f"{args.relay_base}..{args.relay_max - 1}, db {args.db}", flush=True)
    pruner = asyncio.create_task(prune_loop(srv))
    async with tcp:
        await tcp.serve_forever()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="0.0.0.0")
    ap.add_argument("--port", type=int, default=27020)
    ap.add_argument("--relay-base", type=int, default=27100)
    ap.add_argument("--relay-max", type=int, default=27200)
    ap.add_argument("--db", default="pdc_server.db")
    args = ap.parse_args()
    try:
        asyncio.run(main_async(args))
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
