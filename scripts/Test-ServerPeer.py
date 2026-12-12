"""Loopback server peer regression with framed fault injection."""
import argparse
import asyncio
import contextlib
import ctypes
import json
import os
from pathlib import Path
import socket
import struct
import subprocess
import time
import uuid


ROOT = Path(__file__).resolve().parents[1]
HEADER = struct.Struct("<HBB")
HELLO = struct.Struct("<BH16sBBB")
HELLO_ACK = struct.Struct("<16sB")
STATUS = struct.Struct("<QBH16sH")
ROSTER_ACK = struct.Struct("<16sBH")
ROSTER_HEAD = struct.Struct("<16sQQB")
REWARD_HEAD = struct.Struct("<16sHqB")
REWARD_PLAYER = struct.Struct("<10sh")


def packet(kind, payload=b""):
    return HEADER.pack(HEADER.size + len(payload), 1, kind) + payload


async def peer_frame(stream):
    size, version, kind = HEADER.unpack(await stream.readexactly(HEADER.size))
    assert version == 1 and HEADER.size <= size <= 16384
    return kind, await stream.readexactly(size - HEADER.size)


async def client_frame(stream):
    size, kind = await stream.readexactly(2)
    return kind, await stream.readexactly(size - 2)


async def wait_until(predicate, timeout=12):
    async with asyncio.timeout(timeout):
        while not predicate():
            await asyncio.sleep(0.025)


async def expect_client(reader, kind, timeout=8):
    async with asyncio.timeout(timeout):
        while True:
            current, body = await client_frame(reader)
            if current == kind:
                return body


def next_ports(count, host="127.0.0.1"):
    with contextlib.ExitStack() as stack:
        listeners = [stack.enter_context(socket.socket()) for _ in range(count)]
        for listener in listeners:
            listener.bind((host, 0))
        return [listener.getsockname()[1] for listener in listeners]


class Server:
    def __init__(self, module, configuration, work, name, env, executable=None):
        if executable is None:
            executable = ROOT / "artifacts" / "bin" / configuration / module / (
                {"LobbyServer": "Lobby_Server.exe", "GameServer": "Game_Server.exe", "MatchServer": "Match_Server.exe"}[module])
        directory = ROOT / "Server" / executable.stem
        self.module = module
        self.log = work / f"{name}.err.log"
        with self.log.open("wb") as error:
            self.process = subprocess.Popen(
                [str(executable)], cwd=directory, env={**os.environ, "WOD_LOOPBACK_ONLY": "1", **env},
                stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=error,
                creationflags=subprocess.CREATE_NO_WINDOW,
            )

    def contains(self, text, count=1):
        log = self.log.read_text(encoding="utf-8", errors="replace")
        if self.process.poll() is not None:
            raise AssertionError(f"{self.log.name} exited: {self.process.returncode}\n{log[-1600:]}")
        return log.count(text) >= count

    def stop(self):
        proc = self.process
        if proc.poll() is None:
            kernel = ctypes.windll.kernel32
            kernel.OpenEventW.restype = ctypes.c_void_p
            kernel.SetEvent.argtypes = [ctypes.c_void_p]
            kernel.CloseHandle.argtypes = [ctypes.c_void_p]
            handle = kernel.OpenEventW(2, False, f"Local\\Wod.Server.Stop.{proc.pid}")
            if handle:
                kernel.SetEvent(handle)
                kernel.CloseHandle(handle)
            try:
                proc.wait(timeout=15)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=5)
                raise
        log = self.log.read_text(encoding="utf-8", errors="replace")
        assert proc.returncode == 0 and (self.module == "MatchServer" or "ServerCore stop pending=0 sockets=0 leased=0" in log), (self.log, log[-1600:])


class Proxy:
    def __init__(self, port):
        self.target = port
        self.records = []
        self.drop = None
        self.blocked = False
        self.connections = set()
        self.handlers = set()

    async def handle(self, left_reader, left_writer):
        handler = asyncio.current_task()
        self.handlers.add(handler)
        right_writer = None
        tasks = set()
        try:
            if self.blocked:
                return
            right_reader, right_writer = await asyncio.open_connection("127.0.0.1", self.target)
            self.connections.add((left_writer, right_writer))

            async def copy(reader, writer, direction):
                while True:
                    kind, body = await peer_frame(reader)
                    self.records.append((direction, kind, body))
                    action = self.drop(direction, kind, body) if self.drop else None
                    if action == "cut":
                        self.blocked = True
                        return
                    if action == "drop":
                        continue
                    if isinstance(action, bytes):
                        body = action
                    data = packet(kind, body)
                    # Verify that the receiving peer also handles split headers and bodies.
                    writer.write(data[:2])
                    await writer.drain()
                    await asyncio.sleep(0)
                    writer.write(data[2:])
                    await writer.drain()

            tasks = {asyncio.create_task(copy(left_reader, right_writer, "game")),
                     asyncio.create_task(copy(right_reader, left_writer, "lobby"))}
            await asyncio.wait(tasks, return_when=asyncio.FIRST_COMPLETED)
        except (OSError, asyncio.IncompleteReadError):
            pass
        finally:
            self.connections.discard((left_writer, right_writer))
            left_writer.close()
            if right_writer:
                right_writer.close()
            for task in tasks:
                task.cancel()
            await asyncio.gather(*tasks, return_exceptions=True)
            self.handlers.discard(handler)

    def selected(self, direction, kind):
        return [body for side, message, body in self.records if side == direction and message == kind]

    async def close(self):
        self.blocked = True
        handlers = tuple(self.handlers)
        for first, second in tuple(self.connections):
            first.close()
            second.close()
        for handler in handlers:
            handler.cancel()
        await asyncio.gather(*handlers, return_exceptions=True)


async def lobby_group(port, prefix, clients, host="127.0.0.1"):
    group = []
    for index in range(4):
        name = f"{prefix}{index}".encode().ljust(10, b"\0")
        reader, writer = await asyncio.open_connection(host, port)
        clients.append(writer)
        writer.write(bytes([22, 1]) + name + bytes(10))
        await expect_client(reader, 1)
        group.append((name, reader, writer))
    for index, (_, reader, writer) in enumerate(group):
        writer.write(bytes([4, 43, 1, index == 3]))
        assert await expect_client(reader, 61) == b"\1"
    return group


async def no_transfer(group):
    async def catch_transfer(reader):
        try:
            async with asyncio.timeout(0.16):
                while True:
                    kind, _ = await client_frame(reader)
                    assert kind != 5, "client moved before roster ACK"
        except TimeoutError:
            pass
    await asyncio.gather(*(catch_transfer(reader) for _, reader, _ in group))


async def admitted_group(group, port, clients, host="127.0.0.1", check_ticket=None):
    participants = []
    for index, (name, reader, _) in enumerate(group):
        transfer = await expect_client(reader, 5)
        base = struct.Struct("<i22sH")
        assert len(transfer) in (base.size, base.size + 16)
        slot, address, endpoint = base.unpack_from(transfer)
        assert (slot, address.rstrip(b"\0"), endpoint) == (index, host.encode(), port)
        ticket = transfer[base.size:]
        if check_ticket:
            assert len(ticket) == 16 and any(ticket)
            await check_ticket(name, ticket)
        game_reader, game_writer = await asyncio.open_connection(host, endpoint)
        clients.append(game_writer)
        game_writer.write(user_packet(44, name + ticket) if ticket else user_packet(1, name + bytes(10)))
        await expect_client(game_reader, 1)
        participants.append((game_reader, game_writer))
    return participants


def user_packet(kind, fields):
    return bytes([len(fields) + 2, kind]) + fields


async def load_match(participants):
    for stream, _ in participants:
        assert await expect_client(stream, 13)

    jobs = (0, 1, 3, 4)
    for index, (_, connection) in enumerate(participants):
        connection.write(user_packet(11, struct.pack("<ih", index, jobs[index])))
    for stream, _ in participants:
        received = {}
        for _ in jobs:
            index, job = struct.unpack("<ih", await expect_client(stream, 15))
            received[index] = job
        assert received == dict(enumerate(jobs)), received

    for index, (_, connection) in enumerate(participants):
        connection.write(user_packet(10, struct.pack("<i?", index, True)))
    for stream, _ in participants:
        assert await expect_client(stream, 16) == b""
    for index, (_, connection) in enumerate(participants):
        connection.write(user_packet(8, struct.pack("<i", index)))
    for stream, _ in participants:
        assert await expect_client(stream, 9)
        assert await expect_client(stream, 11)


async def roster_reply(acks):
    return await asyncio.wait_for(acks.get(), timeout=4)


def roster_template(observed_roster):
    player_size, remainder = divmod(len(observed_roster) - ROSTER_HEAD.size, 4)
    assert remainder == 0 and player_size > 10

    return lambda: time.time_ns() // 1_000_000, player_size


async def roster_reuse(acks, writer, observed_roster):
    tick_count, player_size = roster_template(observed_roster)
    base_slot = None
    for _ in range(251):
        identity = uuid.uuid4().bytes
        now = tick_count()
        request = ROSTER_HEAD.pack(identity, now + 4000, now + 5000, 1) + b"REUSE".ljust(10, b"\0") + bytes(4 * player_size - 10)
        writer.write(packet(16, request))
        response, status, slot = await roster_reply(acks)
        if base_slot is None:
            base_slot = slot
        assert (response, status, slot) == (identity, 1, base_slot)
        writer.write(packet(18, struct.pack("<16sQ", identity, now + 4000)))
        assert await roster_reply(acks) == (identity, 4, 65535)


async def partial_admission_reuse(acks, writer, observed_roster, game_port, clients):
    tick_count, player_size = roster_template(observed_roster)
    names = [f"REUSE{i}".encode().ljust(10, b"\0") for i in range(4)]
    players = b"".join(name + bytes(player_size - 10) for name in names)

    async def reserve(admission_ms=5000, expected_slot=None):
        async with asyncio.timeout(4):
            while True:
                identity, request, slot = await request_slot(admission_ms)
                if expected_slot is None or slot == expected_slot:
                    return identity, request, slot

                _, register_until, _, _ = ROSTER_HEAD.unpack_from(request)
                writer.write(packet(18, struct.pack("<16sQ", identity, register_until)))
                assert await roster_reply(acks) == (identity, 4, 65535)
                await asyncio.sleep(0.02)

    async def request_slot(admission_ms):
        identity = uuid.uuid4().bytes
        now = tick_count()
        request = ROSTER_HEAD.pack(identity, now + admission_ms - 500, now + admission_ms, 15) + players
        writer.write(packet(16, request))
        response, status, slot = await roster_reply(acks)
        assert (response, status) == (identity, 1), (status, slot)
        return identity, request, slot

    async def login(index):
        stream, connection = await asyncio.open_connection("127.0.0.1", game_port)
        clients.append(connection)
        connection.write(bytes([22, 1]) + names[index] + bytes(10))
        await expect_client(stream, 1)
        return stream, connection

    async def await_cancelled(identity, request, slot):
        async with asyncio.timeout(4):
            while True:
                writer.write(packet(16, request))
                ack = await roster_reply(acks)
                if ack == (identity, 4, 65535):
                    return
                assert ack == (identity, 1, slot), ack
                await asyncio.sleep(0.01)

    async def expect_closed(stream):
        try:
            await asyncio.wait_for(stream.read(), timeout=4)
            assert stream.at_eof()
        except ConnectionResetError:
            pass

    slot = None
    start = time.perf_counter()
    for _ in range(251):
        identity, request, reserved = await reserve(expected_slot=slot)
        if slot is None:
            slot = reserved
        assert slot == reserved, (slot, reserved)
        _, departed = await login(0)
        departed.write(user_packet(11, struct.pack("<ih", 0, 2)))
        await departed.drain()
        departed.close()
        await departed.wait_closed()
        await await_cancelled(identity, request, slot)

    elapsed_ms = round((time.perf_counter() - start) * 1000, 1)
    identity, request, reserved = await reserve(expected_slot=slot)
    assert reserved == slot
    _, departed = await login(0)
    survivor, _ = await login(1)
    departed.close()
    await departed.wait_closed()
    await await_cancelled(identity, request, slot)
    await expect_closed(survivor)

    await reserve(admission_ms=2000, expected_slot=slot)
    expiring_reader, _ = await login(0)
    await expect_closed(expiring_reader)

    await reserve(expected_slot=slot)
    participants = [await login(index) for index in range(4)]
    await load_match(participants)

    partial = {"case": "partial-admission-slot-reuse", "slot": slot, "disconnect_cycles": 251,
               "remaining_clients_closed": 1, "expiry_cases": 1, "next_match_loaded": 4, "disconnect_cycles_ms": elapsed_ms}

    async def close_group(group):
        for _, connection in group:
            connection.close()
        await asyncio.gather(*(connection.wait_closed() for _, connection in group))

    # A match in play survives one hero leaving. Losing its boss returns the remaining
    # heroes to the lobby. Keep one connection open to exercise the closure deadline.
    await close_group(participants[:1])

    async def expect_game_continues(stream):
        async with asyncio.timeout(4):
            while True:
                kind, body = await client_frame(stream)
                assert kind != 6, "one departing hero ended the active match"
                if kind == 13:
                    phase, seconds = struct.unpack("<bh", body)
                    if phase == 1 and seconds >= 2:
                        return

    await asyncio.gather(*(expect_game_continues(stream) for stream, _ in participants[1:]))
    await close_group(participants[3:])
    for stream, _ in participants[1:3]:
        end = await expect_client(stream, 6)
        assert end[:-5].rstrip(b"\0") == b"127.0.0.1", end
        assert struct.unpack("<HhB", end[-5:]) == (writer.get_extra_info("sockname")[1], 0, 0), end
    await close_group(participants[1:2])
    forced_at = time.perf_counter()
    await expect_closed(participants[2][0])
    forced_ms = round((time.perf_counter() - forced_at) * 1000, 1)

    # Repeated, fully confirmed 4-person rooms exit before ready. The first room
    # also keeps survivors connected long enough to verify their return packet.
    start = time.perf_counter()
    for cycle in range(251):
        identity, request, _ = await reserve(expected_slot=slot)
        participants = [await login(index) for index in range(4)]
        if cycle == 0:
            await close_group(participants[:1])
            for stream, _ in participants[1:]:
                assert (await expect_client(stream, 6))[-1] == 0
            await close_group(participants[1:])
        else:
            await close_group(participants)
        await await_cancelled(identity, request, slot)

    complete = {"case": "fully-admitted-slot-reuse", "slot": slot, "fully_admitted_cycles": 251,
                "active_survivors_notified": 2, "forced_close_ms": forced_ms,
                "fully_admitted_cycles_ms": round((time.perf_counter() - start) * 1000, 1)}

    identity, request, _ = await reserve(expected_slot=slot)
    participants = [await login(index) for index in range(4)]
    await asyncio.sleep(0.7)
    await close_group(participants)
    await await_cancelled(identity, request, slot)

    identity, request, _ = await reserve(expected_slot=slot)
    participants = [await login(index) for index in range(4)]
    ready_at = time.perf_counter()
    for stream, _ in participants:
        assert await expect_client(stream, 13)
    fresh_ready_ms = round((time.perf_counter() - ready_at) * 1000, 1)
    assert fresh_ready_ms >= 750, fresh_ready_ms
    complete["new_generation_ready_ms"] = fresh_ready_ms
    await close_group(participants)
    await await_cancelled(identity, request, slot)

    async def connect_and_close():
        stream, connection = await asyncio.open_connection("127.0.0.1", game_port)
        try:
            assert await expect_client(stream, 60)
        finally:
            connection.close()
            await connection.wait_closed()

    start = time.perf_counter()
    # The previous accept pool supplied only 2,000 sockets for the entire process.
    for _ in range(70):
        await asyncio.gather(*(connect_and_close() for _ in range(30)))
    await reserve(expected_slot=slot)
    participants = [await login(index) for index in range(4)]
    for stream, _ in participants:
        assert await expect_client(stream, 13)
    await close_group(participants)

    transport = {"case": "accept-socket-and-client-id-reuse", "connections": 2100,
                 "fresh_roster_admitted": 4, "elapsed_ms": round((time.perf_counter() - start) * 1000, 1)}
    return partial, complete, transport


async def verify_outcome(configuration, work, executable, hero_won):
    lobby_port, game_port, peer_port = next_ports(3)
    proxy = Proxy(peer_port)
    listener = await asyncio.start_server(proxy.handle, "127.0.0.1", 0)
    state = work / ("hero" if hero_won else "boss")
    state.mkdir()
    clients, servers = [], []
    env = {"WOD_MATCH_LEGACY": "1", "WOD_PEER_STATE": str(state / "state")}
    try:
        lobby = Server("LobbyServer", configuration, state, "lobby",
                       {**env, "WOD_LOBBY_PORT": str(lobby_port), "WOD_PEER_PORT": str(peer_port)})
        servers.append(lobby)
        game = Server("GameServer", configuration, state, "game",
                      {**env, "WOD_GAME_PORT": str(game_port), "WOD_MATCH_OUTCOME_FIXTURE": "H" if hero_won else "B",
                       "WOD_LOBBY_PEERS": str(listener.sockets[0].getsockname()[1])}, executable)
        servers.append(game)
        await wait_until(lambda: lobby.contains(f"Peer ready game={game_port}"))
        group = await lobby_group(lobby_port, "END", clients)
        participants = await admitted_group(group, game_port, clients)
        for _, _, connection in group:
            connection.close()
        await load_match(participants)
        roster = ROSTER_ACK.unpack(proxy.selected("game", 17)[0])
        identity, status, slot = roster
        assert status == 1

        proxy.blocked = True
        for game_link, lobby_link in tuple(proxy.connections):
            game_link.close()
            lobby_link.close()
        await wait_until(lambda: game.contains(f"Peer down lobby={lobby_port}"))
        for stream, _ in participants:
            assert await expect_client(stream, 54) == bytes([not hero_won])
        assert not proxy.selected("game", 32)

        proxy.drop = lambda side, kind, _: "cut" if side == "lobby" and kind == 33 else None
        proxy.blocked = False
        await wait_until(lambda: proxy.blocked)
        receipts = state / "state" / f"lobby-local-{lobby_port}"
        receipt = receipts / f"{identity.hex()}.reward"
        first_sent = proxy.selected("game", 32)
        assert len(first_sent) == 1 and receipt.read_bytes() == first_sent[0]
        original_write = receipt.stat().st_mtime_ns
        sent = first_sent[0]
        assert REWARD_HEAD.unpack_from(sent)[:2] == (identity, lobby_port)
        earned = list(REWARD_PLAYER.iter_unpack(sent[REWARD_HEAD.size:]))
        expected_earnings = [20, 20, 20, 10] if hero_won else [10, 10, 10, 20]
        assert earned == list(zip((name for name, _, _ in group), expected_earnings))

        proxy.drop = None
        proxy.blocked = False
        started = time.perf_counter()
        await wait_until(lambda: proxy.selected("lobby", 33).count(identity) == 2)
        recovery_ms = round((time.perf_counter() - started) * 1000, 1)
        assert proxy.selected("game", 32) == [sent, sent]
        assert receipt.stat().st_mtime_ns == original_write

        for index, (stream, connection) in enumerate(participants):
            end = await expect_client(stream, 6, timeout=15)
            assert end[:-5].rstrip(b"\0") == b"127.0.0.1"
            assert struct.unpack("<HhB", end[-5:]) == (lobby_port, 0, hero_won if index < 3 else not hero_won)
            connection.close()
            await connection.wait_closed()
        await wait_until(lambda: game.contains("Disconnect", 4))
        assert proxy.selected("game", 32) == [sent, sent]
        assert list(receipts.glob("*.reward")) == [receipt]

        reopened = await lobby_group(lobby_port, "END", clients)
        await admitted_group(reopened, game_port, clients)
        next_identity, next_status, next_slot = ROSTER_ACK.unpack(proxy.selected("game", 17)[-1])
        assert (next_status, next_slot) == (1, slot) and next_identity != identity
        assert not (state / "state" / f"game-local-{game_port}").exists()

        return {"case": "hero-wins" if hero_won else "boss-wins", "clients_returned": 4, "slot_reused": slot,
                "tokens": expected_earnings, "winner_determined_while_peer_down": True, "reward_transmissions": 2,
                "receipts": 1, "ack_recovery_ms": recovery_ms}
    finally:
        for connection in clients:
            connection.close()
        listener.close()
        await proxy.close()
        await listener.wait_closed()
        for server in reversed(servers):
            server.stop()


async def outcome_cases(configuration, work, executable):
    results = []
    for hero_won in (True, False):
        results.append(await verify_outcome(configuration, work, executable, hero_won))
    return results


async def run(configuration, work):
    lobby_port, lobby2_port, game_port, game2_port, peer_port, peer2_port = next_ports(6)
    base_env = {"WOD_MATCH_LEGACY": "1", "WOD_PEER_STATE": str(work / "state")}
    a, b = Proxy(peer_port), Proxy(peer2_port)
    a.blocked = True
    first = await asyncio.start_server(a.handle, "127.0.0.1", 0)
    second = await asyncio.start_server(b.handle, "127.0.0.1", 0)
    fake_ready = asyncio.Future()
    fake_refresh = []

    async def fake_lobby(reader, writer):
        if fake_ready.done():
            writer.close()
            return
        kind, received = await peer_frame(reader)
        assert kind == 1
        role, _, game_boot, db_mode, min_version, max_version = HELLO.unpack(received)
        assert role == 2 and db_mode == 0 and min_version <= 2 <= max_version
        port = fake.sockets[0].getsockname()[1]
        boot = uuid.uuid4().bytes
        writer.write(packet(1, HELLO.pack(1, port, boot, 0, 2, 2)) +
                     packet(4, HELLO_ACK.pack(game_boot, 2)) +
                     packet(5, STATUS.pack(1, 1, 0, b"127.0.0.1", port)))
        assert await peer_frame(reader) == (4, HELLO_ACK.pack(boot, 2))
        acks = asyncio.Queue()
        fake_ready.set_result((acks, writer))

        async def refresh_status():
            sequence = 2
            while not writer.is_closing():
                await asyncio.sleep(1)
                if writer.is_closing():
                    return
                writer.write(packet(5, STATUS.pack(sequence, 1, 0, b"127.0.0.1", port)))
                sequence += 1

        fake_refresh.append(asyncio.create_task(refresh_status()))
        try:
            while True:
                kind, body = await peer_frame(reader)
                if kind == 2:
                    writer.write(packet(3, body))
                elif kind == 17:
                    acks.put_nowait(ROSTER_ACK.unpack(body))
        except (OSError, asyncio.IncompleteReadError):
            pass
        finally:
            writer.close()

    fake = await asyncio.start_server(fake_lobby, "127.0.0.1", 0)
    targets = ",".join(str(server.sockets[0].getsockname()[1]) for server in (first, second))
    processes, clients, results = [], [], []

    def start(module, name, env):
        server = Server(module, configuration, work, name, {**base_env, **env})
        processes.append(server)
        return server

    try:
        game = start("GameServer", "game1", {"WOD_GAME_PORT": str(game_port),
                     "WOD_LOBBY_PEERS": f"{targets},{fake.sockets[0].getsockname()[1]}"})
        acks, fake_writer = await asyncio.wait_for(fake_ready, timeout=10)
        clients.append(fake_writer)
        assert not game.contains(f"Peer ready lobby={lobby_port}")
        assert not (work / "state" / f"game-local-{game_port}").exists()
        lobby = start("LobbyServer", "lobby1", {"WOD_LOBBY_PORT": str(lobby_port), "WOD_PEER_PORT": str(peer_port)})
        await wait_until(lambda: lobby.contains("Server Initialize Finish"))
        results.append({"case": "game-starts-without-lobby", "new_game_outbox_created": False})

        group = await lobby_group(lobby_port, "ACK", clients)
        await no_transfer(group)
        assert not a.records and not lobby.contains("Peer ready game=")
        results.append({"case": "queue-remains-available-with-no-ready-game"})

        a.drop = lambda side, kind, _: "drop" if side == "game" and kind == 5 else None
        a.blocked = False
        await wait_until(lambda: a.selected("game", 4) and a.selected("game", 5))
        await no_transfer(group)
        assert not a.selected("lobby", 16)
        results.append({"case": "handshake-without-status-does-not-enable-matchmaking"})

        def no_capacity(side, kind, payload):
            if side == "game" and kind == 5:
                sequence, state, _, address, port = STATUS.unpack(payload)
                return STATUS.pack(sequence, state, 0, address, port)
            return None

        a.drop = no_capacity
        await wait_until(lambda: lobby.contains(f"Peer ready game={game_port}"))
        await no_transfer(group)
        assert not a.selected("lobby", 16)
        results.append({"case": "ready-server-with-zero-slots-does-not-receive-rosters"})

        a.drop = lambda side, kind, body: "cut" if side == "game" and kind == 17 and body[16] == 1 else None
        a.blocked = False
        await wait_until(lambda: a.blocked)
        dropped = a.selected("game", 17)[-1]
        await no_transfer(group)
        disconnected_at = time.perf_counter()
        a.drop, a.blocked = None, False
        await admitted_group(group, game_port, clients)
        assert a.selected("game", 17).count(dropped) >= 2
        results.append({"case": "lost-roster-ack-reconnect-is-idempotent", "recovery_ms": round((time.perf_counter() - disconnected_at) * 1000, 1)})

        a.drop = lambda side, kind, _: "drop" if side == "game" and kind == 5 else None
        pongs_before = len(a.selected("game", 3))
        stale_at = time.perf_counter()
        await wait_until(lambda: lobby.contains(f"Peer not ready game={game_port}"))
        stale_ms = round((time.perf_counter() - stale_at) * 1000, 1)
        assert len(a.selected("game", 3)) > pongs_before
        rosters_before = len(a.selected("lobby", 16))
        stale_group = await lobby_group(lobby_port, "OLD", clients)
        await no_transfer(stale_group)
        assert len(a.selected("lobby", 16)) == rosters_before
        a.drop = None
        await admitted_group(stale_group, game_port, clients)
        results.append({"case": "status-expires-while-ping-remains-healthy", "observed_ms": stale_ms})

        readiness_before = game.log.read_text(encoding="utf-8", errors="replace").count(f"Peer ready lobby={lobby_port}")
        a.drop = lambda side, kind, _: "drop" if side == "lobby" and kind == 3 else None
        lost_at = time.perf_counter()
        await wait_until(lambda: game.contains(f"Peer down lobby={lobby_port}", 2))
        lost_ms = round((time.perf_counter() - lost_at) * 1000, 1)
        a.drop = None
        await wait_until(lambda: game.contains(f"Peer ready lobby={lobby_port}", readiness_before + 1))
        results.append({"case": "missing-pong-disconnects-and-reauthenticates", "observed_ms": lost_ms})

        a.drop = lambda side, kind, body: "drop" if side == "game" and kind == 17 and body[16] == 1 else None
        positives = len(a.selected("game", 17))
        group = await lobby_group(lobby_port, "CXL", clients)
        await wait_until(lambda: len(a.selected("game", 17)) > positives)
        _, boss_reader, boss_writer = group[-1]
        boss_writer.write(bytes([4, 43, 0, 1]))
        assert await expect_client(boss_reader, 61) == b"\0"
        await wait_until(lambda: any(body[16] == 4 for body in a.selected("game", 17)))
        await no_transfer(group)
        a.drop = None
        results.append({"case": "cancel-before-roster-ack"})

        await roster_reuse(acks, fake_writer, a.selected("lobby", 16)[0])
        results.append({"case": "unused-slot-reused", "reservations": 251})
        results.extend(await partial_admission_reuse(acks, fake_writer, a.selected("lobby", 16)[0], game_port, clients))

        lobby2_env = {"WOD_LOBBY_PORT": str(lobby2_port), "WOD_PEER_PORT": str(peer2_port)}
        lobby2 = start("LobbyServer", "lobby2", lobby2_env)
        identity = uuid.uuid4().bytes
        body = REWARD_HEAD.pack(identity, lobby2_port, int(time.time()), 15) + b"".join(
            REWARD_PLAYER.pack(f"PAY{i}".encode().ljust(10, b"\0"), 10 + i) for i in range(4))
        outbox = work / "state" / f"game-local-{game2_port}"
        outbox.mkdir(parents=True)
        pending = outbox / f"{identity.hex()}.reward"
        pending.write_bytes(body)
        receipt = work / "state" / f"lobby-local-{lobby2_port}" / pending.name
        b.drop = lambda side, kind, _: "drop" if side == "lobby" and kind == 33 else None
        game2_env = {"WOD_GAME_PORT": str(game2_port), "WOD_LOBBY_PEERS": targets}
        game2 = start("GameServer", "game2", game2_env)
        await wait_until(lambda: all(server.contains(f"Peer ready game={port}") for server in (lobby, lobby2) for port in (game_port, game2_port)))
        results.append({"case": "two-lobbies-two-games", "links": 4})
        await wait_until(lambda: b.selected("lobby", 33).count(identity) >= 2)
        assert pending.read_bytes() == body and receipt.read_bytes() == body
        receipt_time = receipt.stat().st_mtime_ns
        lobby2.stop()
        await wait_until(lambda: game2.contains(f"Peer down lobby={lobby2_port}"))
        assert pending.read_bytes() == body
        lobby2 = start("LobbyServer", "lobby2-restarted", lobby2_env)
        await wait_until(lambda: b.selected("lobby", 33).count(identity) >= 3)
        game2.stop()
        b.drop = None
        game2 = start("GameServer", "game2-restarted", game2_env)
        await wait_until(lambda: not pending.exists())
        assert receipt.read_bytes() == body and receipt.stat().st_mtime_ns == receipt_time
        assert len(list(receipt.parent.glob("*.reward"))) == 1
        results.append({"case": "legacy-reward-restart-and-ack-loss", "receipts": 1, "replayed_acks": b.selected("lobby", 33).count(identity)})

        game2.stop()
        stalled = []
        for number in range(1, 33):
            reward_id = number.to_bytes(16, "big")
            path = outbox / f"{reward_id.hex()}.reward"
            path.write_bytes(REWARD_HEAD.pack(reward_id, lobby2_port, int(time.time()), 15) + body[REWARD_HEAD.size:])
            stalled.append(path)
        healthy_id = b"\xff" * 16
        healthy = outbox / f"{healthy_id.hex()}.reward"
        healthy.write_bytes(REWARD_HEAD.pack(healthy_id, lobby_port, int(time.time()), 15) + body[REWARD_HEAD.size:])
        b.drop = lambda side, kind, _: "drop" if side == "lobby" and kind == 33 else None
        a.blocked = True
        start("GameServer", "game2-reward-backlog", game2_env)
        await wait_until(lambda: {bytes.fromhex(path.stem) for path in stalled} <= set(b.selected("lobby", 33)))
        assert healthy.exists()
        a.blocked = False
        await wait_until(lambda: not healthy.exists())
        assert all(path.exists() for path in stalled)
        assert (work / "state" / f"lobby-local-{lobby_port}" / healthy.name).exists()
        b.drop = None
        await wait_until(lambda: not any(path.exists() for path in stalled))
        results.append({"case": "reward-backlog-does-not-starve-other-lobby", "blocked_rewards": len(stalled)})

        stopping = asyncio.create_task(asyncio.to_thread(game.stop))
        try:
            await wait_until(lambda: lobby2.contains(f"Peer draining game={game_port}"))
            group = await lobby_group(lobby2_port, "FALL", clients)
            await admitted_group(group, game2_port, clients)
        finally:
            await stopping
        await wait_until(lambda: lobby2.contains(f"Peer down game={game_port}"))
        results.append({"case": "new-match-routed-to-remaining-game-during-drain", "players": 4})

        return results
    finally:
        for writer in clients:
            writer.close()
        for listener in (first, second, fake):
            listener.close()
        for task in fake_refresh:
            task.cancel()
        await asyncio.gather(*fake_refresh, return_exceptions=True)
        errors = []
        try:
            await asyncio.wait_for(asyncio.gather(a.close(), b.close()), timeout=5)
            await asyncio.wait_for(asyncio.gather(*(listener.wait_closed() for listener in (first, second, fake))), timeout=5)
        except TimeoutError as error:
            errors.append(error)
        for server in reversed(processes):
            try:
                server.stop()
            except (AssertionError, subprocess.TimeoutExpired) as error:
                errors.append(error)
        if errors:
            raise ExceptionGroup("Server cleanup failed", errors)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--configuration", choices=("Release", "Debug"), default="Release")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--outcome-game", type=Path, help="Run both outcome cases with the separate Game_Server fixture executable.")
    args = parser.parse_args()
    work = args.output.resolve().parent / ("peer-verification-" + uuid.uuid4().hex[:8])
    work.mkdir(parents=True)
    if args.outcome_game:
        verification = outcome_cases(args.configuration, work, args.outcome_game.resolve(strict=True))
    else:
        verification = run(args.configuration, work)
    cases = asyncio.run(verification, loop_factory=asyncio.SelectorEventLoop)
    args.output.write_text(json.dumps({"ok": True, "cases": cases}, indent=2) + "\n", encoding="utf-8")
    print(f"Server peer regression: PASS ({len(cases)} cases)")


if __name__ == "__main__":
    main()
