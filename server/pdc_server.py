#!/usr/bin/env python3
"""PDC Pro Tour online server: accounts, lobby directory, TCP relay, stats, leaderboards
and single-elimination online tournaments ("Play It Your Way" rules).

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
MAX_TOURNAMENT_PLAYERS = 8


class Lobby:
    def __init__(self, lobby_id, port, owner, host_xuid, mode=-1, sets=0, legs=0,
                 kind="quick", tournament_id=0, match_id=0):
        self.id = lobby_id
        self.port = port
        self.owner = owner
        self.host_name = owner
        self.host_xuid = host_xuid
        self.mode = mode
        self.sets = sets
        self.legs = legs
        self.kind = kind
        self.tournament_id = tournament_id
        self.match_id = match_id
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

    def config_dict(self):
        return {"mode": self.mode, "sets": self.sets, "legs": self.legs}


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
            CREATE TABLE IF NOT EXISTS tournaments (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                name TEXT NOT NULL,
                host TEXT NOT NULL,
                game_mode INTEGER NOT NULL DEFAULT 1,
                sets INTEGER NOT NULL DEFAULT 1,
                legs INTEGER NOT NULL DEFAULT 3,
                status TEXT NOT NULL DEFAULT 'open',
                champion TEXT,
                created INTEGER NOT NULL
            );
            CREATE TABLE IF NOT EXISTS tournament_players (
                tournament_id INTEGER NOT NULL,
                username TEXT NOT NULL,
                joined INTEGER NOT NULL,
                PRIMARY KEY (tournament_id, username)
            );
            CREATE TABLE IF NOT EXISTS tournament_matches (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                tournament_id INTEGER NOT NULL,
                round INTEGER NOT NULL,
                slot INTEGER NOT NULL,
                p1 TEXT,
                p2 TEXT,
                winner TEXT,
                lobby_id INTEGER NOT NULL DEFAULT 0,
                status TEXT NOT NULL DEFAULT 'pending',
                UNIQUE(tournament_id, round, slot)
            );
            """
        )
        self._migrate()
        self.db.commit()
        self.lobbies = {}
        self.next_lobby = 1
        self.used_ports = set()

    def _migrate(self):
        cols = {r[1] for r in self.db.execute("PRAGMA table_info(accounts)")}
        wanted = {
            "legs_won": "INTEGER NOT NULL DEFAULT 0",
            "legs_played": "INTEGER NOT NULL DEFAULT 0",
            "darts": "INTEGER NOT NULL DEFAULT 0",
            "points": "INTEGER NOT NULL DEFAULT 0",
            "lwat": "INTEGER NOT NULL DEFAULT 0",
            "tournaments_won": "INTEGER NOT NULL DEFAULT 0",
        }
        for name, ddl in wanted.items():
            if name not in cols:
                self.db.execute(f"ALTER TABLE accounts ADD COLUMN {name} {ddl}")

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
        wins = row["wins"]
        losses = row["losses"]
        darts = row["darts"]
        points = row["points"]
        avg = round(points * 3.0 / darts, 2) if darts > 0 else 0.0
        return {
            "name": row["username"],
            "xuid": row["xuid"],
            "wins": wins,
            "losses": losses,
            "matches_won": wins,
            "matches_played": wins + losses,
            "legs_won": row["legs_won"],
            "legs_played": row["legs_played"],
            "darts": darts,
            "points": points,
            "lwat": row["lwat"],
            "three_dart_avg": avg,
            "tournaments_won": row["tournaments_won"],
        }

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
            return self.cmd_leaderboard(req)
        if cmd == "create_tournament":
            return self.cmd_create_tournament(req)
        if cmd == "join_tournament":
            return self.cmd_join_tournament(req)
        if cmd == "list_tournaments":
            return self.cmd_list_tournaments()
        if cmd == "start_tournament":
            return await self.cmd_start_tournament(req)
        if cmd == "tournament_status":
            return self.cmd_tournament_status(req)
        if cmd == "leave_tournament":
            return self.cmd_leave_tournament(req)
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
    @staticmethod
    def _safe_int(value, default=0, lo=-1, hi=1000000):
        try:
            v = int(value)
        except (TypeError, ValueError):
            return default
        return max(lo, min(hi, v))

    def _lobby_config_from_req(self, req, row):
        row_dict = dict(row)
        mode = self._safe_int(req.get("mode"), -1, -1, 18)
        sets = self._safe_int(req.get("sets"), 0, 0, 99)
        legs = self._safe_int(req.get("legs"), 0, 0, 99)
        if mode >= 0 or sets > 0 or legs > 0:
            return mode, sets, legs
        # Environment provided by the launcher through client requests; fall back to
        # server-side stored preferences is not needed: the client sends them on open_lobby.
        return mode, sets, legs

    def _active_tournament_for(self, username):
        return self.db.execute(
            "SELECT t.* FROM tournaments t JOIN tournament_players p "
            "ON p.tournament_id = t.id WHERE p.username = ? COLLATE NOCASE "
            "AND t.status = 'active' ORDER BY t.id DESC LIMIT 1",
            (username,),
        ).fetchone()

    def _current_match_for(self, tournament_id, username):
        return self.db.execute(
            "SELECT * FROM tournament_matches WHERE tournament_id = ? AND winner IS NULL "
            "AND (p1 = ? COLLATE NOCASE OR p2 = ? COLLATE NOCASE) ORDER BY round ASC, slot ASC LIMIT 1",
            (tournament_id, username, username),
        ).fetchone()

    async def cmd_open_lobby(self, req):
        row = self.account_by_token(req.get("token"))
        if not row:
            return {"ok": False, "error": "bad_token"}
        for lobby in list(self.lobbies.values()):
            if lobby.owner.lower() == row["username"].lower():
                await self.close_lobby(lobby)

        kind = "quick"
        tournament_id = 0
        match_id = 0
        mode, sets, legs = self._lobby_config_from_req(req, row)

        tour = self._active_tournament_for(row["username"])
        if tour:
            match = self._current_match_for(tour["id"], row["username"])
            if not match:
                return {"ok": False, "error": "no_tournament_match"}
            if (match["p1"] or "").lower() != row["username"].lower():
                return {"ok": False, "error": "tournament_wait_host",
                        "message": "Opponent creates this match; use Quick Match in game."}
            if not match["p2"]:
                return {"ok": False, "error": "tournament_wait_opponent"}
            kind = "tournament"
            tournament_id = tour["id"]
            match_id = match["id"]
            mode = tour["game_mode"]
            sets = tour["sets"]
            legs = tour["legs"]
            # Reuse an existing open lobby for this tournament match if it is still alive.
            for lobby in self.lobbies.values():
                if not lobby.closed and lobby.match_id == match_id and lobby.kind == "tournament":
                    lobby.last_heartbeat = time.time()
                    return {"ok": True, "lobby_id": lobby.id, "relay_port": lobby.port,
                            "mode": lobby.mode, "sets": lobby.sets, "legs": lobby.legs,
                            "tournament_id": tournament_id, "match_id": match_id}

        port = None
        for p in range(self.args.relay_base, self.args.relay_max):
            if p not in self.used_ports:
                port = p
                break
        if port is None:
            return {"ok": False, "error": "relay_full"}
        lobby = Lobby(self.next_lobby, port, row["username"], row["xuid"], mode=mode, sets=sets,
                      legs=legs, kind=kind, tournament_id=tournament_id, match_id=match_id)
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
        if match_id:
            self.db.execute("UPDATE tournament_matches SET lobby_id = ? WHERE id = ?",
                            (lobby.id, match_id))
            self.db.commit()
        print(f"[lobby {lobby.id}] opened by {row['username']} on relay port {port} "
              f"({kind}, mode={mode}, sets={sets}, legs={legs})", flush=True)
        return {"ok": True, "lobby_id": lobby.id, "relay_port": port, "mode": mode,
                "sets": sets, "legs": legs, "tournament_id": tournament_id, "match_id": match_id}

    async def cmd_find_lobby(self, req):
        row = self.account_by_token(req.get("token"))
        if not row:
            return {"ok": False, "error": "bad_token"}
        now = time.time()
        for lobby in list(self.lobbies.values()):
            if now - lobby.last_heartbeat > HEARTBEAT_TIMEOUT:
                await self.close_lobby(lobby)

        user = row["username"]
        tour = self._active_tournament_for(user)
        if tour:
            match = self._current_match_for(tour["id"], user)
            if not match or not match["p2"]:
                return {"ok": True, "found": False, "reason": "tournament_waiting"}
            if (match["p2"] or "").lower() != user.lower():
                return {"ok": True, "found": False, "reason": "tournament_wait_host"}
            if match["winner"]:
                return {"ok": True, "found": False, "reason": "tournament_completed"}
            # Find the lobby tied to this match (by id or by the host's open tournament lobby).
            lobby = self.lobbies.get(match["lobby_id"]) if match["lobby_id"] else None
            if lobby is None:
                for cand in self.lobbies.values():
                    if (not cand.closed and cand.kind == "tournament"
                            and cand.match_id == match["id"]):
                        lobby = cand
                        break
            if not lobby or lobby.closed:
                return {"ok": True, "found": False, "reason": "tournament_host_not_ready"}
            if lobby.state == "joining" and now - lobby.joining_since < 10.0 \
                    and lobby.host is not None:
                pass
            lobby.state = "joining"
            lobby.joining_since = now
            print(f"[lobby {lobby.id}] {user} matched (tournament {tour['id']} match {match['id']}) "
                  f"-> {lobby.owner} (port {lobby.port})", flush=True)
            return {
                "ok": True, "found": True, "lobby_id": lobby.id, "relay_port": lobby.port,
                "host_name": lobby.host_name, "host_xuid": lobby.host_xuid,
                "mode": lobby.mode, "sets": lobby.sets, "legs": lobby.legs,
                "tournament_id": tour["id"], "match_id": match["id"], "round": match["round"],
            }

        for lobby in list(self.lobbies.values()):
            if lobby.closed or lobby.owner.lower() == user.lower():
                continue
            if lobby.kind != "quick":
                continue  # tournament lobbies are reserved for the paired tournament opponent
            if lobby.state == "joining" and now - lobby.joining_since < 10.0 \
                    and lobby.host is not None:
                continue
            if lobby.state in ("open", "joining"):
                lobby.state = "joining"
                lobby.joining_since = now
                print(f"[lobby {lobby.id}] {user} matched -> {lobby.owner} (port {lobby.port})",
                      flush=True)
                return {
                    "ok": True, "found": True, "lobby_id": lobby.id, "relay_port": lobby.port,
                    "host_name": lobby.host_name, "host_xuid": lobby.host_xuid,
                    "mode": lobby.mode, "sets": lobby.sets, "legs": lobby.legs,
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

    # ----- stats / leaderboard -------------------------------------------
    @staticmethod
    def _stat_int(req, name, cap=100_000_000):
        try:
            v = int(req.get(name, 0))
        except (TypeError, ValueError):
            v = 0
        return max(0, min(cap, v))

    def cmd_submit_result(self, req):
        row = self.account_by_token(req.get("token"))
        if not row:
            return {"ok": False, "error": "bad_token"}
        won = bool(req.get("won"))
        legs_won = self._stat_int(req, "legs_won", 10000)
        legs_played = max(legs_won, self._stat_int(req, "legs_played", 10000))
        darts = self._stat_int(req, "darts", 1_000_000)
        points = self._stat_int(req, "points", 100_000_000)
        lwat = self._stat_int(req, "lwat", 10000)
        col = "wins" if won else "losses"
        self.db.execute(
            f"UPDATE accounts SET {col} = {col} + 1, "
            "legs_won = legs_won + ?, legs_played = legs_played + ?, "
            "darts = darts + ?, points = points + ?, lwat = lwat + ? WHERE id = ?",
            (legs_won, legs_played, darts, points, lwat, row["id"]),
        )
        # Tournament bracket update: first report for a tournament match decides the winner.
        lobby_id = self._stat_int(req, "lobby_id", 1_000_000_000)
        if lobby_id:
            match = self.db.execute(
                "SELECT * FROM tournament_matches WHERE lobby_id = ? AND winner IS NULL LIMIT 1",
                (lobby_id,),
            ).fetchone()
            if match:
                reporter = row["username"]
                p1 = match["p1"] or ""
                p2 = match["p2"] or ""
                if reporter.lower() in (p1.lower(), p2.lower()):
                    winner = reporter if won else (p2 if reporter.lower() == p1.lower() else p1)
                    self.db.execute(
                        "UPDATE tournament_matches SET winner = ?, status = 'done' WHERE id = ?",
                        (winner, match["id"]),
                    )
                    self._progress_tournament(match["tournament_id"])
                    self.db.commit()
                    print(f"[tournament {match['tournament_id']}] match {match['id']} won by "
                          f"{winner}", flush=True)
        self.db.commit()
        row = self.account_by_token(req.get("token"))
        print(f"[stats] {row['username']} {'won' if won else 'lost'} -> "
              f"{row['wins']}W-{row['losses']}L, legs {row['legs_won']}/{row['legs_played']}, "
              f"darts {row['darts']}, points {row['points']}, lwat {row['lwat']}", flush=True)
        return {"ok": True, **self.account_dict(row)}

    def cmd_leaderboard(self, req):
        board = self._safe_int(req.get("board"), -1, -1, 5)
        base = (
            "SELECT username, xuid, wins, losses, legs_won, legs_played, darts, points, lwat, "
            "tournaments_won FROM accounts"
        )
        if board in (3, 5):
            order = " ORDER BY lwat DESC, wins DESC, losses ASC, legs_won DESC"
        elif board == 1:
            order = " ORDER BY wins DESC, losses ASC, legs_won DESC"
        elif board == 2:
            order = " ORDER BY legs_won DESC, wins DESC, losses ASC"
        elif 0 <= board <= 4:
            order = (" ORDER BY (CASE WHEN darts > 0 THEN points * 1.0 / darts ELSE 0 END) DESC, "
                     "wins DESC, losses ASC, legs_won DESC")
        else:
            order = " ORDER BY wins DESC, losses ASC, legs_won DESC"
        rows = self.db.execute(base + order + " LIMIT 100").fetchall()
        out = []
        for r in rows:
            avg = round(r["points"] * 3.0 / r["darts"], 2) if r["darts"] > 0 else 0.0
            out.append({
                "name": r["username"], "xuid": r["xuid"],
                "wins": r["wins"], "losses": r["losses"],
                "matches_won": r["wins"], "matches_played": r["wins"] + r["losses"],
                "legs_won": r["legs_won"], "legs_played": r["legs_played"],
                "darts": r["darts"], "points": r["points"], "lwat": r["lwat"],
                "three_dart_avg": avg, "tournaments_won": r["tournaments_won"],
            })
        return {"ok": True, "board": board, "rows": out}

    # ----- online tournaments ("Play It Your Way") ------------------------
    @staticmethod
    def _seed_order(n):
        if n <= 1:
            return [0]
        prev = Server._seed_order(n // 2)
        out = []
        for s in prev:
            out += [s, n - 1 - s]
        return out

    def cmd_create_tournament(self, req):
        row = self.account_by_token(req.get("token"))
        if not row:
            return {"ok": False, "error": "bad_token"}
        # Leave any older open/active tournament hosted by this account first.
        self.db.execute(
            "UPDATE tournaments SET status = 'cancelled' WHERE host = ? COLLATE NOCASE "
            "AND status IN ('open', 'active')", (row["username"],))
        name = str(req.get("name", "") or f"{row['username']}'s Cup")[:40]
        game_mode = self._safe_int(req.get("game_mode"), 1, 0, 18)
        sets = self._safe_int(req.get("sets"), 1, 1, 9)
        legs = self._safe_int(req.get("legs"), 3, 1, 9)
        cur = self.db.execute(
            "INSERT INTO tournaments (name, host, game_mode, sets, legs, status, created) "
            "VALUES (?, ?, ?, ?, ?, 'open', ?)",
            (name, row["username"], game_mode, sets, legs, int(time.time())),
        )
        tid = cur.lastrowid
        self.db.execute(
            "INSERT OR IGNORE INTO tournament_players (tournament_id, username, joined) "
            "VALUES (?, ?, ?)", (tid, row["username"], int(time.time())))
        self.db.commit()
        print(f"[tournament {tid}] created by {row['username']} mode={game_mode} "
              f"sets={sets} legs={legs}", flush=True)
        return {"ok": True, **self._tournament_dict(tid)}

    def cmd_join_tournament(self, req):
        row = self.account_by_token(req.get("token"))
        if not row:
            return {"ok": False, "error": "bad_token"}
        tid = self._safe_int(req.get("tournament_id"), 0, 0, 1_000_000_000)
        if tid:
            tour = self.db.execute("SELECT * FROM tournaments WHERE id = ?", (tid,)).fetchone()
        else:
            tour = self.db.execute(
                "SELECT * FROM tournaments WHERE status = 'open' ORDER BY id DESC LIMIT 1"
            ).fetchone()
            if not tour:
                return {"ok": False, "error": "no_open_tournament"}
        if not tour:
            return {"ok": False, "error": "no_such_tournament"}
        if tour["status"] != "open":
            return {"ok": False, "error": "tournament_not_open"}
        existing = self.db.execute(
            "SELECT 1 FROM tournament_players WHERE tournament_id = ? AND username = ? COLLATE NOCASE",
            (tour["id"], row["username"]),
        ).fetchone()
        if not existing:
            count = self.db.execute(
                "SELECT COUNT(*) AS c FROM tournament_players WHERE tournament_id = ?",
                (tour["id"],),
            ).fetchone()["c"]
            if count >= MAX_TOURNAMENT_PLAYERS:
                return {"ok": False, "error": "tournament_full"}
            # A player can only be queued in one open tournament at a time.
            self.db.execute(
                "DELETE FROM tournament_players WHERE username = ? COLLATE NOCASE "
                "AND tournament_id IN (SELECT id FROM tournaments WHERE status = 'open' "
                "AND id != ?)", (row["username"], tour["id"]))
            self.db.execute(
                "INSERT INTO tournament_players (tournament_id, username, joined) VALUES (?, ?, ?)",
                (tour["id"], row["username"], int(time.time())),
            )
            self.db.commit()
            print(f"[tournament {tour['id']}] {row['username']} joined", flush=True)
        return {"ok": True, **self._tournament_dict(tour["id"], row["username"])}

    def cmd_list_tournaments(self):
        rows = self.db.execute(
            "SELECT id, name, host, game_mode, sets, legs, status, champion FROM tournaments "
            "WHERE status IN ('open', 'active') ORDER BY id DESC LIMIT 20"
        ).fetchall()
        return {"ok": True, "tournaments": [dict(r) for r in rows]}

    def _create_round_matches(self, tid, round_no, players):
        # players is a list of names/None in bracket slot order; pairs become matches.
        for slot in range(0, len(players), 2):
            p1 = players[slot] if slot < len(players) else None
            p2 = players[slot + 1] if slot + 1 < len(players) else None
            exists = self.db.execute(
                "SELECT 1 FROM tournament_matches WHERE tournament_id = ? AND round = ? AND slot = ?",
                (tid, round_no, slot // 2),
            ).fetchone()
            if exists:
                continue
            self.db.execute(
                "INSERT INTO tournament_matches (tournament_id, round, slot, p1, p2, status) "
                "VALUES (?, ?, ?, ?, ?, 'pending')",
                (tid, round_no, slot // 2, p1, p2),
            )

    def _progress_tournament(self, tid):
        while True:
            tour = self.db.execute("SELECT * FROM tournaments WHERE id = ?", (tid,)).fetchone()
            if not tour or tour["status"] == "completed":
                return
            matches = self.db.execute(
                "SELECT * FROM tournament_matches WHERE tournament_id = ? ORDER BY round, slot",
                (tid,),
            ).fetchall()
            if not matches:
                return
            # Auto-resolve byes / empty matches.
            changed = False
            for m in matches:
                if m["winner"]:
                    continue
                p1, p2 = m["p1"], m["p2"]
                if p1 and not p2:
                    self.db.execute(
                        "UPDATE tournament_matches SET winner = ?, status = 'bye' WHERE id = ?",
                        (p1, m["id"]))
                    changed = True
                elif p2 and not p1:
                    self.db.execute(
                        "UPDATE tournament_matches SET winner = ?, status = 'bye' WHERE id = ?",
                        (p2, m["id"]))
                    changed = True
            if changed:
                continue
            cur_round = max(m["round"] for m in matches)
            round_matches = [m for m in matches if m["round"] == cur_round]
            if any(not m["winner"] for m in round_matches):
                return
            winners = [m["winner"] for m in round_matches]
            if len(winners) == 1:
                self.db.execute(
                    "UPDATE tournaments SET status = 'completed', champion = ? WHERE id = ?",
                    (winners[0], tid))
                self.db.execute(
                    "UPDATE accounts SET tournaments_won = tournaments_won + 1 "
                    "WHERE username = ? COLLATE NOCASE", (winners[0],))
                self.db.commit()
                print(f"[tournament {tid}] completed, champion {winners[0]}", flush=True)
                return
            self._create_round_matches(tid, cur_round + 1, winners)
            self.db.commit()

    async def cmd_start_tournament(self, req):
        row = self.account_by_token(req.get("token"))
        if not row:
            return {"ok": False, "error": "bad_token"}
        tid = self._safe_int(req.get("tournament_id"), 0, 0, 1_000_000_000)
        tour = self.db.execute("SELECT * FROM tournaments WHERE id = ?", (tid,)).fetchone() if tid else None
        if not tour:
            tour = self.db.execute(
                "SELECT * FROM tournaments WHERE host = ? COLLATE NOCASE AND status = 'open' "
                "ORDER BY id DESC LIMIT 1", (row["username"],)).fetchone()
        if not tour:
            return {"ok": False, "error": "no_such_tournament"}
        if tour["host"].lower() != row["username"].lower():
            return {"ok": False, "error": "not_tournament_host"}
        if tour["status"] != "open":
            return {"ok": False, "error": "tournament_not_open"}
        players = [r["username"] for r in self.db.execute(
            "SELECT username FROM tournament_players WHERE tournament_id = ? ORDER BY joined, username",
            (tour["id"],))]
        if len(players) < 2:
            return {"ok": False, "error": "need_two_players"}
        p = 1
        while p < len(players):
            p *= 2
        order = self._seed_order(p)
        slots = [players[idx] if idx < len(players) else None for idx in order]
        self._create_round_matches(tour["id"], 1, slots)
        self.db.execute("UPDATE tournaments SET status = 'active' WHERE id = ?", (tour["id"],))
        self._progress_tournament(tour["id"])
        self.db.commit()
        print(f"[tournament {tour['id']}] started with {len(players)} players", flush=True)
        return {"ok": True, **self._tournament_dict(tour["id"], row["username"])}

    def cmd_leave_tournament(self, req):
        row = self.account_by_token(req.get("token"))
        if not row:
            return {"ok": False, "error": "bad_token"}
        tid = self._safe_int(req.get("tournament_id"), 0, 0, 1_000_000_000)
        tour = self.db.execute(
            "SELECT * FROM tournaments WHERE id = ? AND status = 'open'", (tid,)).fetchone()
        if not tour:
            return {"ok": False, "error": "tournament_not_open"}
        self.db.execute("DELETE FROM tournament_players WHERE tournament_id = ? AND username = ? COLLATE NOCASE",
                        (tid, row["username"]))
        if tour["host"].lower() == row["username"].lower():
            self.db.execute("UPDATE tournaments SET status = 'cancelled' WHERE id = ?", (tid,))
        self.db.commit()
        return {"ok": True}

    def _tournament_dict(self, tid, for_user=None):
        tour = self.db.execute("SELECT * FROM tournaments WHERE id = ?", (tid,)).fetchone()
        if not tour:
            return {}
        players = [r["username"] for r in self.db.execute(
            "SELECT username FROM tournament_players WHERE tournament_id = ? ORDER BY joined, username",
            (tid,))]
        matches = []
        for m in self.db.execute(
                "SELECT * FROM tournament_matches WHERE tournament_id = ? ORDER BY round, slot",
                (tid,)):
            d = dict(m)
            if d["lobby_id"]:
                lob = self.lobbies.get(d["lobby_id"])
                d["lobby_open"] = bool(lob and not lob.closed)
            else:
                d["lobby_open"] = False
            matches.append(d)
        out = {
            "tournament": dict(tour),
            "tournament_id": tour["id"],
            "name": tour["name"],
            "host": tour["host"],
            "game_mode": tour["game_mode"],
            "sets": tour["sets"],
            "legs": tour["legs"],
            "status": tour["status"],
            "champion": tour["champion"],
            "players": players,
            "matches": matches,
        }
        if for_user:
            me = None
            for p in players:
                if p.lower() == for_user.lower():
                    me = p
                    break
            out["you"] = me
            next_match = None
            role = None
            if tour["status"] == "active" and me:
                for d in matches:
                    if d["winner"]:
                        continue
                    if (d["p1"] or "").lower() == me.lower():
                        next_match = d
                        role = "host"
                        break
                    if (d["p2"] or "").lower() == me.lower():
                        next_match = d
                        role = "guest"
                        break
            out["next_match"] = next_match
            out["role"] = role
            if next_match:
                opp = next_match["p2"] if role == "host" else next_match["p1"]
                out["opponent"] = opp
            else:
                out["opponent"] = None
            if tour["status"] == "completed" and me:
                out["champion_you"] = (tour["champion"] or "").lower() == me.lower()
        return out

    def cmd_tournament_status(self, req):
        row = self.account_by_token(req.get("token"))
        if not row:
            return {"ok": False, "error": "bad_token"}
        tid = self._safe_int(req.get("tournament_id"), 0, 0, 1_000_000_000)
        if tid:
            tour = self.db.execute("SELECT * FROM tournaments WHERE id = ?", (tid,)).fetchone()
            if tour and self.db.execute(
                    "SELECT 1 FROM tournament_players WHERE tournament_id = ? AND username = ? COLLATE NOCASE",
                    (tid, row["username"])).fetchone():
                return {"ok": True, **self._tournament_dict(tid, row["username"])}
        tour = self._active_tournament_for(row["username"])
        if not tour:
            tour = self.db.execute(
                "SELECT t.* FROM tournaments t JOIN tournament_players p "
                "ON p.tournament_id = t.id WHERE p.username = ? COLLATE NOCASE "
                "AND t.status = 'open' ORDER BY t.id DESC LIMIT 1", (row["username"],)).fetchone()
        if not tour:
            return {"ok": True, "tournament": None}
        return {"ok": True, **self._tournament_dict(tour["id"], row["username"])}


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
