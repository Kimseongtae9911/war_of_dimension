"""Run the Redis match ledger against two lobbies, a game and a disposable Redis."""

import argparse
import asyncio
import contextlib
import json
from pathlib import Path
import re
import runpy
import subprocess
import tempfile
import time
import uuid

peer = runpy.run_path(str(Path(__file__).with_name("Test-ServerPeer.py")))


def docker(*arguments):
    return subprocess.check_output(["docker", *arguments], text=True, timeout=30).strip()


async def redis_request(reader):
    line = await reader.readline()
    if not line:
        raise EOFError
    assert line.startswith(b"*"), line
    raw = [line]
    values = []
    for _ in range(int(line[1:])):
        size = await reader.readline()
        assert size.startswith(b"$"), size
        value = await reader.readexactly(int(size[1:]) + 2)
        raw.extend((size, value))
        values.append(value[:-2])
    return b"".join(raw), values[7]


class RedisProxy:
    def __init__(self, port):
        self.port = port
        self.blocked = True
        self.drop = None
        self.loading = {b"load", b"create", b"commit", b"admit", b"close"}
        self.retried = set()
        self.injected = set()
        self.dropped = asyncio.Event()
        self.sockets = set()

    def disconnect(self):
        self.blocked = True
        for writer in self.sockets:
            writer.close()

    async def handle(self, reader, writer):
        upstream = None
        self.sockets.add(writer)
        try:
            if self.blocked:
                return
            response, upstream = await asyncio.open_connection("127.0.0.1", self.port)
            self.sockets.add(upstream)
            while True:
                request, operation = await redis_request(reader)
                if operation in self.loading:
                    self.loading.remove(operation)
                    self.injected.add(operation)
                    writer.write(b"-LOADING Redis is loading the dataset in memory\r\n")
                    await writer.drain()
                    return
                if operation in self.injected:
                    self.retried.add(operation)
                upstream.write(request)
                await upstream.drain()
                header = await response.readuntil(b"\r\n")
                assert header.startswith(b"$"), header
                body = await response.readexactly(int(header[1:]) + 2)
                if operation == self.drop:
                    assert body == b"A\r\n", (operation, body)
                    self.drop = None
                    self.disconnect()
                    self.dropped.set()
                    return
                writer.write(header + body)
                await writer.drain()
        except (EOFError, OSError):
            pass
        finally:
            self.sockets.discard(writer)
            writer.close()
            if upstream:
                self.sockets.discard(upstream)
                upstream.close()


async def verify(configuration, work, container, redis_port, measure=False):
    lobby_a, lobby_b, peer_a, peer_b, match_port, game_port, proxy_port, match_internal = peer["next_ports"](8)
    prefix = "wod:{redis-regression}:"
    redis = lambda *args: docker("exec", container, "redis-cli", "--raw", *args)
    deadline = time.monotonic() + 15
    while True:
        try:
            if redis("PING") == "PONG":
                break
        except subprocess.CalledProcessError:
            if time.monotonic() >= deadline:
                raise
        await asyncio.sleep(0.1)
    assert redis("SET", prefix + "schema", "1:test-epoch", "NX") == "OK"
    proxy = RedisProxy(redis_port)
    relay = await asyncio.start_server(proxy.handle, "127.0.0.1", proxy_port)
    match_wire = peer["Proxy"](match_internal)
    match_relay = await asyncio.start_server(match_wire.handle, "127.0.0.1", match_port)
    common = {"WOD_MATCH_PORT": str(match_port), "WOD_MATCH_LEGACY": "0", "WOD_PEER_STATE": str(work / "state")}
    configs = [
        ("MatchServer", {"WOD_MATCH_PORT": str(match_internal), "WOD_PEER_INSTANCE": str(match_port),
                         "WOD_REDIS_PORT": str(proxy_port), "WOD_REDIS_POOL": "redis-regression", "WOD_REDIS_EPOCH": "test-epoch"}),
        ("LobbyServer", {"WOD_LOBBY_PORT": str(lobby_a), "WOD_PEER_PORT": str(peer_a)}),
        ("LobbyServer", {"WOD_LOBBY_PORT": str(lobby_b), "WOD_PEER_PORT": str(peer_b)}),
        ("GameServer", {"WOD_GAME_PORT": str(game_port), "WOD_LOBBY_PEERS": f"{peer_a},{peer_b}"}),
    ]
    servers, clients = [], []

    def start(index, suffix=""):
        module, env = configs[index]
        return peer["Server"](module, configuration, work, str(index) + suffix, {**common, **env})

    async def login(port, name):
        reader, writer = await asyncio.open_connection("127.0.0.1", port)
        clients.append(writer)
        encoded = name.encode().ljust(10, b"\0")
        writer.write(peer["user_packet"](1, encoded + bytes(10)))
        await peer["expect_client"](reader, 1)
        return encoded, reader, writer

    async def request(client, join, role, expected):
        client[2].write(bytes([4, 43, join, role]))
        assert await peer["expect_client"](client[1], 61) == bytes([expected])

    try:
        for index in range(4):
            servers.append(start(index))
        await peer["wait_until"](lambda: all(lobby.contains("Peer ready game=") for lobby in servers[1:3]), 15)
        assert not any(lobby.contains("Peer ready match=") for lobby in servers[1:3])
        proxy.blocked = False
        await peer["wait_until"](lambda: all(lobby.contains("Peer ready match=") for lobby in servers[1:3]), 15)
        group = [await login(lobby_a if i < 2 else lobby_b, f"Redis{i}") for i in range(4)]
        for client in group[:3]:
            await request(client, 1, 0, 1)
        proxy.drop = b"create"
        await request(group[3], 1, 1, 1)
        await asyncio.wait_for(proxy.dropped.wait(), 15)
        assert proxy.retried == {b"load", b"create"}
        assert not servers[0].contains("requires reconciliation")
        game_id = redis("HKEYS", prefix + "matches")
        assert re.fullmatch(r"[0-9a-f]{32}", game_id), game_id
        assert redis("HLEN", prefix + "accounts") == "4"
        await peer["no_transfer"](group)
        assert not match_wire.selected("lobby", 50)

        proxy.drop = b"admit"
        proxy.dropped.clear()
        proxy.blocked = False
        await asyncio.wait_for(proxy.dropped.wait(), 15)
        assert redis("HKEYS", prefix + "matches") == game_id
        await peer["no_transfer"](group)
        servers[0].process.kill()
        servers[0].process.wait(timeout=5)
        proxy.blocked = False
        servers[0] = start(0, "-restored")
        participants = await peer["admitted_group"](group, game_port, clients)
        await peer["load_match"](participants)
        log = servers[3].log.read_text(encoding="utf-8", errors="replace")
        seats = re.findall(r"Match admission id=(\S+) slot=(\d+) seat=(\d+) name=(Redis\d)", log)
        assert len(seats) == 4 and {match for match, _, _, _ in seats} == {game_id}, seats
        assert len({slot for _, slot, _, _ in seats}) == 1
        assert {seat for _, _, seat, _ in seats} == {"0", "1", "2", "3"}
        duplicate = await login(lobby_b, "Redis0")
        await request(duplicate, 1, 0, 0)

        proxy.disconnect()
        await asyncio.to_thread(docker, "restart", "-t", "3", container)
        proxy.port = int(docker("port", container, "6379/tcp").rsplit(":", 1)[1])
        assert redis("HKEYS", prefix + "matches") == game_id
        for _, writer in participants:
            writer.close()
        await asyncio.gather(*(writer.wait_closed() for _, writer in participants), return_exceptions=True)
        await peer["wait_until"](lambda: bytes.fromhex(game_id) in match_wire.selected("game", 59), 15)
        assert redis("HLEN", prefix + "accounts") == "4"
        assert not match_wire.selected("lobby", 60)
        assert not servers[0].contains(f"Match closed id={game_id}")
        proxy.blocked = False
        await peer["wait_until"](lambda: servers[0].contains(f"Match closed id={game_id}"), 20)
        assert redis("HLEN", prefix + "accounts") == "0"
        assert redis("HLEN", prefix + "matches") == "0"
        assert redis("EXISTS", prefix + "closed:" + game_id) == "1"
        assert proxy.retried == {b"load", b"create", b"commit", b"admit", b"close"}
        await request(duplicate, 1, 0, 1)
        await request(duplicate, 0, 0, 0)

        crew = [await login(lobby_a if i < 2 else lobby_b, f"Crash{i}") for i in range(4)]
        for client in crew[:3]:
            await request(client, 1, 0, 1)
        if measure:
            started = time.perf_counter()
        await request(crew[3], 1, 1, 1)
        second = await peer["admitted_group"](crew, game_port, clients)
        timing = {"join_to_fourth_game_login_single_sample_ms": round((time.perf_counter() - started) * 1000, 1)} if measure else {}
        await peer["load_match"](second)
        crashed_id = redis("HKEYS", prefix + "matches")
        assert crashed_id != game_id and re.fullmatch(r"[0-9a-f]{32}", crashed_id)
        servers[3].process.kill()
        servers[3].process.wait(timeout=5)
        servers[3] = start(3, "-new-boot")
        await peer["wait_until"](lambda: all(lobby.contains("Peer ready game=", 2) for lobby in servers[1:3]), 15)
        replaced = await login(lobby_b, "Crash0")
        await request(replaced, 1, 0, 0)
        assert redis("HKEYS", prefix + "matches") == crashed_id
        assert redis("HLEN", prefix + "accounts") == "4"

        assert redis("RENAME", prefix + "matches", prefix + "matches-fixture") == "OK"
        assert redis("SET", prefix + "matches", "invalid-type") == "OK"
        reservations = len(match_wire.selected("lobby", 50))
        blocked = [await login(lobby_a if i < 2 else lobby_b, f"Block{i}") for i in range(4)]
        for index, client in enumerate(blocked):
            await request(client, 1, index == 3, 1)
        await peer["wait_until"](lambda: servers[0].contains("Redis match ledger requires reconciliation"), 10)
        await peer["no_transfer"](blocked)
        assert len(match_wire.selected("lobby", 50)) == reservations
        assert redis("HLEN", prefix + "accounts") == "4"
        # Keep both hash sizes intact but change just one owner. Startup must fail before Ready.
        servers[0].stop()
        assert redis("RENAME", prefix + "matches-fixture", prefix + "matches") == "OK"
        assert redis("HGET", prefix + "accounts", "crash3") == crashed_id
        wrong = "0" * 32
        assert redis("HSET", prefix + "accounts", "crash3", wrong) == "0"
        assert redis("HLEN", prefix + "accounts") == "4"
        servers[0] = start(0, "-wrong-owner")
        await peer["wait_until"](lambda: servers[0].contains("Redis match ledger requires reconciliation"), 10)
        assert not servers[0].contains("Redis match ledger loaded")
        assert redis("HGET", prefix + "accounts", "crash3") == wrong
        assert redis("HKEYS", prefix + "matches") == crashed_id
        assert len(match_wire.selected("lobby", 50)) == reservations
        return {
            "players_by_lobby": [2, 2], "players_loaded": 4, "same_match": game_id,
            "lost_create_reply_retried": True, "lost_admit_reply_held_tickets": True,
            "matcher_restart_recovered_tickets_from_game": True, "redis_restart_kept_claims": True,
            "closure_waited_for_redis": True, "account_requeued_after_close": True,
            "new_game_boot_did_not_take_over": True, **timing,
            "loading_retried_all_operations": True, "wrong_owner_rejected_on_load": True,
            "invalid_ledger_blocked_new_reservation": True,
        }
    finally:
        proxy.disconnect()
        for writer in clients:
            writer.close()
        await asyncio.gather(*(writer.wait_closed() for writer in clients), return_exceptions=True)
        relay.close()
        await relay.wait_closed()
        match_relay.close()
        await match_wire.close()
        await match_relay.wait_closed()
        for server in reversed(servers):
            server.stop()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--configuration", default="Release", choices=("Debug", "Release"))
    parser.add_argument("--measure", action="store_true", help="Include the optional admission timing sample")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    args.output.parent.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="redis-match-", dir=args.output.resolve().parent))
    container = "wod-redis-test-" + uuid.uuid4().hex[:12]
    with contextlib.ExitStack() as cleanup:
        docker("run", "--pull", "never", "--detach", "--name", container, "-p", "127.0.0.1::6379", "redis:7.4-alpine",
               "redis-server", "--appendonly", "yes", "--appendfsync", "always", "--maxmemory-policy", "noeviction")
        cleanup.callback(docker, "rm", "-fv", container)
        port = int(docker("port", container, "6379/tcp").rsplit(":", 1)[1])
        result = asyncio.run(verify(args.configuration, work, container, port, args.measure))
    result_json = json.dumps(result, indent=2)
    args.output.write_text(result_json + "\n", encoding="utf-8")
    print(result_json)


if __name__ == "__main__":
    main()
