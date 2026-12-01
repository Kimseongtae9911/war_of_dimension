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
HELLO = struct.Struct("<BH16sB")
ROSTER_ACK = struct.Struct("<16sBH")
ROSTER_HEAD = struct.Struct("<16sQQB")
REWARD_HEAD = struct.Struct("<16sHqB")
REWARD_PLAYER = struct.Struct("<10sh")


def packet(kind, payload=b""):
    return HEADER.pack(HEADER.size + len(payload), 1, kind) + payload


async def peer_frame(stream):
    size, version, kind = HEADER.unpack(await stream.readexactly(HEADER.size))
    assert version == 1 and HEADER.size <= size <= 1024
    return kind, await stream.readexactly(size - HEADER.size)


async def client_frame(stream):
    size, kind = await stream.readexactly(2)
    return kind, await stream.readexactly(size - 2)


async def wait_until(predicate, timeout=12):
    async with asyncio.timeout(timeout):
        while not predicate():
            await asyncio.sleep(0.025)


async def expect_client(reader, kind):
    async with asyncio.timeout(8):
        while True:
            current, body = await client_frame(reader)
            if current == kind:
                return body


def next_ports(count):
    with contextlib.ExitStack() as stack:
        listeners = [stack.enter_context(socket.socket()) for _ in range(count)]
        for listener in listeners:
            listener.bind(("127.0.0.1", 0))
        return [listener.getsockname()[1] for listener in listeners]


class Server:
    def __init__(self, module, configuration, work, name, env):
        executable = ROOT / "artifacts" / "bin" / configuration / module / (
            "Lobby_Server.exe" if module == "LobbyServer" else "Game_Server.exe")
        directory = ROOT / "Server" / executable.stem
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
        assert proc.returncode == 0 and "ServerCore stop pending=0 sockets=0 leased=0" in log, (self.log, log[-1600:])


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
        for first, second in tuple(self.connections):
            first.close()
            second.close()
        await asyncio.gather(*self.handlers)


async def lobby_group(port, prefix, clients):
    group = []
    for index in range(4):
        name = f"{prefix}{index}".encode().ljust(10, b"\0")
        reader, writer = await asyncio.open_connection("127.0.0.1", port)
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


async def admitted_group(group, port, clients):
    for index, (name, reader, _) in enumerate(group):
        slot, address, endpoint = struct.unpack("<i22sH", await expect_client(reader, 5))
        assert (slot, address.rstrip(b"\0"), endpoint) == (index, b"127.0.0.1", port)
        game_reader, game_writer = await asyncio.open_connection("127.0.0.1", endpoint)
        clients.append(game_writer)
        game_writer.write(bytes([22, 1]) + name + bytes(10))
        await expect_client(game_reader, 1)


async def roster_reply(reader, writer):
    async with asyncio.timeout(4):
        while True:
            kind, body = await peer_frame(reader)
            if kind == 2:
                writer.write(packet(3))
            elif kind == 17:
                return ROSTER_ACK.unpack(body)


def roster_template(observed_roster):
    kernel = ctypes.windll.kernel32
    kernel.GetTickCount64.restype = ctypes.c_ulonglong
    player_size, remainder = divmod(len(observed_roster) - ROSTER_HEAD.size, 4)
    assert remainder == 0 and player_size > 10

    return kernel.GetTickCount64, player_size


async def roster_reuse(reader, writer, observed_roster):
    tick_count, player_size = roster_template(observed_roster)
    base_slot = None
    for _ in range(251):
        identity = uuid.uuid4().bytes
        now = tick_count()
        request = ROSTER_HEAD.pack(identity, now + 4000, now + 5000, 1) + b"REUSE".ljust(10, b"\0") + bytes(4 * player_size - 10)
        writer.write(packet(16, request))
        response, status, slot = await roster_reply(reader, writer)
        if base_slot is None:
            base_slot = slot
        assert (response, status, slot) == (identity, 1, base_slot)
        writer.write(packet(18, struct.pack("<16sQ", identity, now + 4000)))
        assert await roster_reply(reader, writer) == (identity, 4, 65535)


async def partial_admission_reuse(reader, writer, observed_roster, game_port, clients):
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
                assert await roster_reply(reader, writer) == (identity, 4, 65535)
                await asyncio.sleep(0.02)

    async def request_slot(admission_ms):
        identity = uuid.uuid4().bytes
        now = tick_count()
        request = ROSTER_HEAD.pack(identity, now + admission_ms - 500, now + admission_ms, 15) + players
        writer.write(packet(16, request))
        response, status, slot = await roster_reply(reader, writer)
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
                ack = await roster_reply(reader, writer)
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

    def user_packet(kind, fields):
        return bytes([len(fields) + 2, kind]) + fields

    slot = None
    start = time.perf_counter()
    for _ in range(251):
        identity, request, reserved = await reserve()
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
    identity, request, reserved = await reserve()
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

    return {"case": "partial-admission-slot-reuse", "slot": slot, "disconnect_cycles": 251,
            "remaining_clients_closed": 1, "expiry_cases": 1, "next_match_loaded": 4, "disconnect_cycles_ms": elapsed_ms}


async def run(configuration, work):
    lobby_port, lobby2_port, game_port, game2_port, peer_port, peer2_port = next_ports(6)
    base_env = {"WOD_PEER_STATE": str(work / "state")}
    a, b = Proxy(peer_port), Proxy(peer2_port)
    a.blocked = True
    first = await asyncio.start_server(a.handle, "127.0.0.1", 0)
    second = await asyncio.start_server(b.handle, "127.0.0.1", 0)
    fake_ready = asyncio.Future()

    async def fake_lobby(reader, writer):
        if fake_ready.done():
            writer.close()
            return
        assert (await peer_frame(reader))[0] == 1
        writer.write(packet(1, HELLO.pack(1, fake.sockets[0].getsockname()[1], uuid.uuid4().bytes, 0)))
        fake_ready.set_result((reader, writer))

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
        reader, fake_writer = await asyncio.wait_for(fake_ready, timeout=10)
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

        await roster_reuse(reader, fake_writer, a.selected("lobby", 16)[0])
        results.append({"case": "unused-slot-reused", "reservations": 251})
        results.append(await partial_admission_reuse(reader, fake_writer, a.selected("lobby", 16)[0], game_port, clients))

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

        game.stop()
        await wait_until(lambda: lobby2.contains(f"Peer down game={game_port}"))
        group = await lobby_group(lobby2_port, "FALL", clients)
        await admitted_group(group, game2_port, clients)
        results.append({"case": "new-match-routed-to-remaining-game", "players": 4})

        return results
    finally:
        for writer in clients:
            writer.close()
        for listener in (first, second, fake):
            listener.close()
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
    args = parser.parse_args()
    work = args.output.resolve().parent / ("peer-verification-" + uuid.uuid4().hex[:8])
    work.mkdir(parents=True)
    cases = asyncio.run(run(args.configuration, work), loop_factory=asyncio.SelectorEventLoop)
    args.output.write_text(json.dumps({"ok": True, "cases": cases}, indent=2) + "\n", encoding="utf-8")
    print(f"Server peer regression: PASS ({len(cases)} cases)")


if __name__ == "__main__":
    main()
