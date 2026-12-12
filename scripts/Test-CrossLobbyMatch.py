"""Exercise cross-lobby matchmaking through the real client listeners and game admission."""
import argparse
import asyncio
import contextlib
import json
from pathlib import Path
import re
import runpy
import tempfile
import struct

support = runpy.run_path(str(Path(__file__).with_name("Test-ServerPeerTls.py")))
peer = support["PEER"]


async def verify(configuration, work, pins, outcome_game=None):
    lobby_a, lobby_b, peer_a, peer_b, match_port, game_port = peer["next_ports"](6)
    base = {"WOD_MATCH_PORT": str(match_port), "WOD_MATCH_LEGACY": "0",
            "WOD_PEER_STATE": str(work / "state")}
    names = ["match", "A", "B", "game"]
    identities = ["4:101", "1:201", "1:202", "2:301"]
    listen_ports = [match_port, peer_a, peer_b, None]
    topology = [[1, 2, 3], [0, 3], [0, 3], [0, 1, 2]]
    targets = [[], [0], [0], [0, 1, 2]]
    envs = [{}, {"WOD_LOBBY_PORT": str(lobby_a), "WOD_PEER_PORT": str(peer_a)},
            {"WOD_LOBBY_PORT": str(lobby_b), "WOD_PEER_PORT": str(peer_b)},
            {"WOD_GAME_PORT": str(game_port), "WOD_LOBBY_PEERS": f"{peer_a},{peer_b}"}]
    if outcome_game:
        envs[3]["WOD_MATCH_OUTCOME_FIXTURE"] = "H"
    for i, env in enumerate(envs):
        env.update(base)
        if pins:
            env.update(WOD_PEER_INSTANCE=identities[i].split(":")[1],
                       WOD_PEER_PUBLIC_ADDRESS="127.0.0.1" if i else "",
                       WOD_PEER_CERT_SHA256=pins[i],
                       WOD_PEER_LISTEN=f"127.0.0.1:{listen_ports[i]}" if listen_ports[i] else "",
                       WOD_PEER_ALLOWED=",".join(f"{identities[j]}@{pins[j]}" for j in topology[i]),
                       WOD_PEER_TARGETS=",".join(f"{identities[j]}@127.0.0.1:{listen_ports[j]}" for j in targets[i]))
    modules = ["MatchServer", "LobbyServer", "LobbyServer", "GameServer"]
    servers, clients = [], []
    def start(i, suffix=""):
        return peer["Server"](modules[i], configuration, work, names[i]+suffix, envs[i], outcome_game if i == 3 else None)

    async def login(port, name):
        stream, writer = await asyncio.open_connection("127.0.0.1", port)
        clients.append(writer)
        encoded = name.encode().ljust(10, b"\0")
        writer.write(peer["user_packet"](1, encoded + bytes(10)))
        await peer["expect_client"](stream, 1)
        return encoded, stream, writer

    async def request(client, join, role, expected):
        _, stream, writer = client
        writer.write(bytes([4, 43, join, role]))
        assert await peer["expect_client"](stream, 61) == bytes([expected])

    proxy = listener = None
    drops = []
    hold_registration = False
    spare_port = peer["next_ports"](1)[0] if not pins and not outcome_game else None
    spare_state = 1
    advertised = set()
    if not pins:
        internal = peer["next_ports"](1)[0]
        envs[0].update(WOD_MATCH_PORT=str(internal), WOD_PEER_INSTANCE=str(match_port))
        proxy = peer["Proxy"](internal)
        listener = await asyncio.start_server(proxy.handle, "127.0.0.1", match_port)
        def drop_ack(direction, kind, body):
            if direction == "game" and kind == 5 and spare_port:
                sequence, state, slots, address, port = peer["STATUS"].unpack(body)
                if port == spare_port and state == 1:
                    advertised.add(spare_state)
                    return peer["STATUS"].pack(sequence, spare_state, 0, address, port)
            if direction == "game" and kind == 17 and body[16] == 1:
                if hold_registration:
                    return "drop"
                if not drops:
                    drops.append(body[:16].hex())
                    return "drop"
        proxy.drop = drop_ack
    try:
        for i in range(4):
            servers.append(start(i))
        await peer["wait_until"](lambda: all(s.contains("Peer ready match=") and s.contains("Peer ready game=") for s in servers[1:3]), 25)
        if spare_port:
            # Instance 1 is first in placement order. This real game advertises no free slots.
            spare_env = dict(envs[3], WOD_GAME_PORT=str(spare_port), WOD_PEER_INSTANCE="1")
            servers.append(peer["Server"]("GameServer", configuration, work, "spare", spare_env))
            await peer["wait_until"](lambda: 1 in advertised)
        group = [await login(lobby_a if i<2 else lobby_b, f"Cross{i}") for i in range(4)]
        await request(group[0], 1, 0, 1)
        duplicate = await login(lobby_b, "Cross0")
        await request(duplicate, 1, 0, 0)
        await request(group[1], 1, 0, 1)
        burst = (0, 1) * 4
        group[1][2].write(b"".join(bytes([4,43,flag,0]) for flag in burst))
        for flag in burst:
            assert await peer["expect_client"](group[1][1], 61) == bytes([flag])
        await request(group[2], 1, 0, 1)
        await peer["no_transfer"](group[:3])
        servers[0].stop()
        servers[0] = start(0, "-restart")
        await peer["wait_until"](lambda: all(s.contains("Peer ready match=",2) for s in servers[1:3]), 15)
        if proxy and not outcome_game:
            # Hold all reservation ACKs so cancellation wins before allocation is decided.
            hold_registration = True
            await request(group[3], 1, 1, 1)
            await peer["wait_until"](lambda: bool(proxy.selected("game", 17)))
            await request(group[3], 0, 1, 0)
            await peer["no_transfer"](group)
            # Restart after the game reserved a slot but before the matcher saw its ACK.
            prior_reservations = set(proxy.selected("lobby", 50))
            await request(group[3], 1, 1, 1)
            await peer["wait_until"](lambda: bool(set(proxy.selected("lobby", 50)) - prior_reservations))
            interrupted = next(iter(set(proxy.selected("lobby", 50)) - prior_reservations))[:16]
            await peer["wait_until"](lambda: any(body[:16] == interrupted and body[16] == 1 for body in proxy.selected("game", 17)))
            servers[0].process.kill()
            servers[0].process.wait(timeout=5)
            # Switch the first-choice game from full to draining for the replacement placement.
            spare_state = 2
            hold_registration = False
            drops.clear()
            servers[0] = start(0, "-reserved")
            await peer["wait_until"](lambda: 2 in advertised and any(body[:16] == interrupted and body[16] == 4 for body in proxy.selected("game", 17)), 20)
        else:
            await request(group[3], 1, 1, 1)
        if proxy:
            await peer["wait_until"](lambda: bool(drops) and sum(body[:16].hex() == drops[0] for body in proxy.selected("lobby", 50)) >= 2)
            attempts = [body for body in proxy.selected("lobby", 50) if body[:16].hex() == drops[0]]
            assert len(attempts) >= 2 and all(body == attempts[0] for body in attempts)
        tickets = set()
        async def ticket(name, value):
            assert value not in tickets
            if not tickets:
                await support["rejected_admission"]("127.0.0.1", game_port, name, b"")
                await support["rejected_admission"]("127.0.0.1", game_port, name, bytes([value[0] ^ 1]) + value[1:])
            tickets.add(value)
        participants = await peer["admitted_group"](group, game_port, clients, check_ticket=ticket)
        await peer["load_match"](participants)
        log = servers[3].log.read_text(encoding="utf-8", errors="replace")
        seats = re.findall(r"Match admission id=(\S+) slot=(\d+) seat=(\d+) name=(Cross\d)",log)
        assert sorted((seat,name) for _,_,seat,name in seats) == [(str(i),f"Cross{i}") for i in range(4)], seats
        assert len({(match,slot) for match,slot,_,_ in seats}) == 1, seats
        if spare_port:
            assert not servers[4].contains("Match admission id=")
            assert seats[0][0] != interrupted.hex()
        if outcome_game:
            for _, _, lobby_socket in group:
                lobby_socket.close()
            await peer["wait_until"](lambda: servers[1].contains("Cross1 Disconnect") and servers[2].contains("Cross3 Disconnect"))
            for i, (stream, writer) in enumerate(participants):
                end = await peer["expect_client"](stream, 6, timeout=20)
                assert end[:-5].rstrip(b"\0") == b"127.0.0.1"
                assert struct.unpack("<HhB",end[-5:]) == (lobby_a if i<2 else lobby_b, 0, i<3)
                writer.close()
                await login(struct.unpack_from("<H", end, len(end)-5)[0], f"Cross{i}")
            receipts = list((work / "state").rglob("*.reward"))
            assert len(receipts) == 1 and receipts[0].name == seats[0][0]+".reward"
            assert peer["REWARD_HEAD"].unpack_from(receipts[0].read_bytes())[1] == lobby_a
            return {"profile":"controlled game outcome", "returned_to_origin":4, "settlement_receipts":1, "match_id":seats[0][0]}
        servers[0].stop()
        servers[0] = start(0, "-active")
        await peer["wait_until"](lambda: servers[0].contains("Match registered id="+seats[0][0]), 15)
        await request(duplicate, 1, 0, 0)
        for _, writer in participants:
            writer.close()
        await peer["wait_until"](lambda: servers[0].contains("Match closed id="+seats[0][0]), 20)
        await request(duplicate, 1, 0, 1)
        await request(duplicate, 0, 0, 0)
        if spare_port:
            # Suppress Assignment until the actual game closes the unclaimed reservation.
            proxy.drop = lambda direction, kind, body: "drop" if direction == "lobby" and kind == 51 else drop_ack(direction, kind, body)
            previous = len(proxy.selected("lobby", 51))
            expired = [await login(lobby_a if i < 2 else lobby_b, f"Expire{i}") for i in range(4)]
            for i, client in enumerate(expired):
                await request(client, 1, int(i == 3), 1)
            await peer["wait_until"](lambda: len(proxy.selected("lobby", 51)) >= previous + 4)
            expired_id = proxy.selected("lobby", 51)[previous][16:32]
            await peer["wait_until"](lambda: servers[0].contains("Match closed id=" + expired_id.hex()), 45)
            assert not any(body[16:32] == expired_id for body in proxy.selected("game", 52))
            for _, reader, _ in expired:
                assert await peer["expect_client"](reader, 61) == bytes([0])
            proxy.drop = drop_ack
            # The first join must succeed, even if an old cancel crossed the release.
            expired[1][2].write(bytes([4, 43, 0, 0]))
            for client in expired:
                await request(client, 1, 0, 1)
                await request(client, 0, 0, 0)
        return {"expired_assignment_rejoin": True if spare_port else None, "reserved_restart": True if spare_port else None, "full_and_draining_game_skipped": True if spare_port else None, "reservation_cancelled_before_commit": True if proxy else None, "lost_registration_ack_retried": True if drops else None, "close_released_account": True, "profile": "mTLS" if pins else "loopback", "lobby_players": [2,2], "match_id": seats[0][0],
                "game_slot": int(seats[0][1]), "admissions": len(seats), "unique_tickets": len(tickets),
                "all_players_loaded": True, "invalid_tickets_rejected": True, "cancel_rejoin": True, "duplicate_rejected": True,
                "queued_restart": True, "active_restart": True}
    finally:
        for writer in clients:
            writer.close()
        await asyncio.gather(*(w.wait_closed() for w in clients),return_exceptions=True)
        try:
            for server in reversed(servers):
                server.stop()
        finally:
            if listener:
                listener.close()
                await listener.wait_closed()
                await proxy.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--configuration", default="Release", choices=("Debug", "Release"))
    parser.add_argument("--outcome-game", type=Path, help="Game_Server.exe built with WodMatchOutcomeFixture=true")
    parser.add_argument("--openssl", type=Path, help="Also exercise mutually authenticated TLS")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    args.output.parent.mkdir(parents=True,exist_ok=True)
    with contextlib.ExitStack() as cleanup:
        root = Path(tempfile.mkdtemp(prefix="cross-lobby-",dir=args.output.resolve().parent))
        results = [asyncio.run(verify(args.configuration, root, None))]
        if args.openssl:
            work = root / "tls"
            work.mkdir()
            keys = Path(cleanup.enter_context(tempfile.TemporaryDirectory(dir=work)))
            pins = [support["create_certificate"](args.openssl.resolve(strict=True), keys, n, True, cleanup)[0]
                    for n in ("match","lobby-a","lobby-b","game")]
            results.append(asyncio.run(verify(args.configuration, work, pins)))
        if args.outcome_game:
            work = root / "outcome"
            work.mkdir()
            results.append(asyncio.run(verify(args.configuration, work, None, args.outcome_game.resolve(strict=True))))
    data = json.dumps(results, indent=2)
    args.output.write_text(data+"\n",encoding="utf-8")
    print(data)

if __name__ == "__main__":
    main()
