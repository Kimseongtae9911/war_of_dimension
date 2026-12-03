"""Verify the deployed Schannel peer listener on a non-loopback IPv4 address."""

import argparse
import asyncio
import contextlib
import hashlib
import ipaddress
import json
import os
from pathlib import Path
import runpy
import secrets
import ssl
import subprocess
import tempfile
import time
import uuid


PEER = runpy.run_path(str(Path(__file__).with_name("Test-ServerPeer.py")))
Server = PEER["Server"]
next_ports = PEER["next_ports"]
lobby_group = PEER["lobby_group"]
admitted_group = PEER["admitted_group"]
wait_until = PEER["wait_until"]
packet = PEER["packet"]
peer_frame = PEER["peer_frame"]
client_frame = PEER["client_frame"]
user_packet = PEER["user_packet"]
HELLO, HELLO_ACK, STATUS = (PEER[name] for name in ("HELLO", "HELLO_ACK", "STATUS"))


def powershell(command, **environment):
    process_environment = {**os.environ, **environment}
    process_environment.pop("PSModulePath", None)
    subprocess.run(
        ["pwsh.exe", "-NoProfile", "-NonInteractive", "-Command", "$ErrorActionPreference='Stop'; " + command],
        env=process_environment, check=True,
        stdout=subprocess.DEVNULL, creationflags=subprocess.CREATE_NO_WINDOW,
    )


def create_certificate(openssl, work, name, install, cleanup):
    crt, key, pfx = (work / f"{name}.{suffix}" for suffix in ("crt", "key", "pfx"))
    subprocess.run(
        [str(openssl), "req", "-new", "-newkey", "rsa:2048", "-nodes", "-x509", "-days", "1", "-sha256",
         "-subj", f"/CN=wod-peer-test-{uuid.uuid4().hex}-{name}", "-addext", "basicConstraints=critical,CA:FALSE",
         "-addext", "extendedKeyUsage=serverAuth,clientAuth", "-addext", "keyUsage=digitalSignature,keyEncipherment",
         "-out", str(crt), "-keyout", str(key)],
        cwd=work, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        creationflags=subprocess.CREATE_NO_WINDOW,
    )
    der = ssl.PEM_cert_to_DER_cert(crt.read_text(encoding="ascii"))
    pin = hashlib.sha256(der).hexdigest()
    if install:
        password = secrets.token_hex(32)
        subprocess.run(
            [str(openssl), "pkcs12", "-export", "-in", str(crt), "-inkey", str(key), "-out", str(pfx),
             "-password", "env:WOD_TEST_PFX_PASSWORD"],
            env={**os.environ, "WOD_TEST_PFX_PASSWORD": password}, check=True,
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            creationflags=subprocess.CREATE_NO_WINDOW,
        )
        # Remove only the ephemeral certificate and key created by this test.
        cleanup.callback(powershell,
                         "if (Test-Path -LiteralPath $env:WOD_TEST_CERT_PATH) "
                         "{ Remove-Item -LiteralPath $env:WOD_TEST_CERT_PATH -DeleteKey }",
                         WOD_TEST_CERT_PATH="Cert:\\CurrentUser\\My\\" + hashlib.sha1(der).hexdigest())
        powershell("Import-PfxCertificate -FilePath $env:WOD_TEST_PFX_PATH -CertStoreLocation Cert:\\CurrentUser\\My "
                   "-Password (ConvertTo-SecureString $env:WOD_TEST_PFX_PASSWORD -AsPlainText -Force) | Out-Null",
                   WOD_TEST_PFX_PATH=str(pfx), WOD_TEST_PFX_PASSWORD=password)
    return pin, crt, key


def tls_context(certificate):
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    # Check the exact configured leaf fingerprint before sending any peer frames.
    context.check_hostname = False
    context.verify_mode = ssl.CERT_NONE
    context.minimum_version = context.maximum_version = ssl.TLSVersion.TLSv1_2
    if certificate:
        _, crt, key = certificate
        context.load_cert_chain(crt, key)
    return context


async def connect_tls(host, port, certificate, expected_pin):
    reader, writer = await asyncio.open_connection(host, port, ssl=tls_context(certificate),
                                                   server_hostname="", ssl_handshake_timeout=3)
    session = writer.get_extra_info("ssl_object")
    try:
        assert session.version() == "TLSv1.2"
        assert hashlib.sha256(session.getpeercert(binary_form=True)).hexdigest() == expected_pin
    except BaseException:
        writer.close()
        raise
    return reader, writer


async def expect_eof(reader):
    try:
        assert await asyncio.wait_for(reader.read(1), timeout=4) == b""
    except (ConnectionResetError, ssl.SSLError):
        pass


async def assert_no_certificate_acceptance(host, port, certificate, pin):
    try:
        reader, writer = await connect_tls(host, port, certificate, pin)
    except (ConnectionResetError, ssl.SSLError):
        return
    try:
        await expect_eof(reader)
    finally:
        writer.close()


async def observer_connection(host, port, certificate, pin, role=3, instance=201, version=2, reject=False):
    reader, writer = await connect_tls(host, port, certificate, pin)
    try:
        kind, payload = await asyncio.wait_for(peer_frame(reader), timeout=4)
        lobby_role, lobby_instance, lobby_boot, db_mode, min_version, max_version = HELLO.unpack(payload)
        assert (kind, lobby_role, lobby_instance, db_mode, min_version, max_version) == (1, 1, 101, 0, 2, 2)
        boot = uuid.uuid4().bytes
        writer.write(packet(1, HELLO.pack(role, instance, boot, 0, version, version)))
        if reject:
            await expect_eof(reader)
            writer.close()
            return None
        writer.write(packet(4, HELLO_ACK.pack(lobby_boot, 2)))
        data = packet(5, STATUS.pack(1, 1, 0, b"", 0))
        writer.write(data[:3])
        await writer.drain()
        await asyncio.sleep(0.01)
        writer.write(data[3:])
        assert await asyncio.wait_for(peer_frame(reader), timeout=4) == (4, HELLO_ACK.pack(boot, 2))
        kind, payload = await asyncio.wait_for(peer_frame(reader), timeout=4)
        assert kind == 5 and STATUS.unpack(payload)[1] == 1
        return reader, writer
    except BaseException:
        writer.close()
        raise


async def rejected_admission(host, port, name, ticket):
    reader, writer = await asyncio.open_connection(host, port)
    try:
        writer.write(user_packet(44, name + ticket) if ticket else user_packet(1, name + bytes(10)))
        await writer.drain()
        async with asyncio.timeout(4):
            while True:
                message, _ = await client_frame(reader)
                assert message != 1, "old or incorrect admission unexpectedly reached a game"
    except (asyncio.IncompleteReadError, ConnectionResetError):
        pass
    finally:
        writer.close()
        await writer.wait_closed()


async def verify(configuration, work, host, lobby_cert, game_cert, observer_cert, foreign_cert):
    lobby_port, game_port, peer_port = next_ports(3, host)
    base = {"WOD_MATCH_LEGACY": "1", "WOD_LOOPBACK_ONLY": "0", "WOD_PEER_STATE": str(work / "state"), "WOD_PEER_PUBLIC_ADDRESS": host}
    lobby_env = {**base, "WOD_LOBBY_PORT": str(lobby_port), "WOD_PEER_INSTANCE": "101",
                 "WOD_PEER_LISTEN": f"{host}:{peer_port}", "WOD_PEER_TARGETS": "",
                 "WOD_PEER_CERT_SHA256": lobby_cert[0],
                 "WOD_PEER_ALLOWED": f"2:201@{game_cert[0]},3:201@{observer_cert[0]}"}
    game_env = {**base, "WOD_GAME_PORT": str(game_port), "WOD_PEER_INSTANCE": "201",
                "WOD_PEER_TARGETS": f"1:101@{host}:{peer_port}", "WOD_PEER_LISTEN": "",
                "WOD_PEER_CERT_SHA256": game_cert[0], "WOD_PEER_ALLOWED": f"1:101@{lobby_cert[0]}"}
    clients, servers, cases = [], [], []
    try:
        lobby = Server("LobbyServer", configuration, work, "tls-lobby", lobby_env)
        servers.append(lobby)
        await wait_until(lambda: lobby.contains("Server Initialize Finish"))

        plain_reader, plain_writer = await asyncio.open_connection(host, peer_port)
        clients.append(plain_writer)
        plain_writer.write(packet(1, HELLO.pack(2, 201, uuid.uuid4().bytes, 0, 2, 2)))
        await expect_eof(plain_reader)
        cases.append({"case": "plaintext-rejected-by-tls-listener"})

        await assert_no_certificate_acceptance(host, peer_port, None, lobby_cert[0])
        await assert_no_certificate_acceptance(host, peer_port, foreign_cert, lobby_cert[0])
        cases.extend([{"case": "missing-client-certificate-rejected"}, {"case": "unknown-leaf-pin-rejected"}])

        assert await observer_connection(host, peer_port, observer_cert, lobby_cert[0], role=2, reject=True) is None
        assert await observer_connection(host, peer_port, observer_cert, lobby_cert[0], version=255, reject=True) is None
        cases.extend([{"case": "certificate-is-bound-to-role-and-instance"}, {"case": "incompatible-version-rejected-after-tls"}])

        _, observer = await observer_connection(host, peer_port, observer_cert, lobby_cert[0])
        clients.append(observer)
        cases.append({"case": "additional-role-authenticated-and-status-received", "role": 3, "instance": 201})
        assert await observer_connection(host, peer_port, observer_cert, lobby_cert[0], reject=True) is None
        cases.append({"case": "duplicate-role-and-instance-rejected"})

        game = Server("GameServer", configuration, work, "tls-game", game_env)
        servers.append(game)
        await wait_until(lambda: lobby.contains("Peer ready game=201") and game.contains("Peer ready lobby=101"))
        group = await lobby_group(lobby_port, "TLS", clients, host)
        old_tickets = {}

        async def initial_ticket(name, ticket):
            if not old_tickets:
                await rejected_admission(host, game_port, name, b"")
                await rejected_admission(host, game_port, name, secrets.token_bytes(16))
            old_tickets[name] = ticket

        first_game = await admitted_group(group, game_port, clients, host, initial_ticket)
        cases.append({"case": "non-loopback-mtls-with-independent-identity-and-client-port", "players": 4})
        first_player = next(iter(old_tickets))
        await rejected_admission(host, game_port, first_player, old_tickets[first_player])
        cases.append({"case": "missing-incorrect-and-consumed-admission-tickets-rejected"})
        for _, writer in first_game:
            writer.close()
        await asyncio.gather(*(writer.wait_closed() for _, writer in first_game))

        await asyncio.to_thread(lobby.stop)
        await wait_until(lambda: game.contains("Peer down lobby=101"))
        started = time.perf_counter()
        lobby = Server("LobbyServer", configuration, work, "tls-lobby-restarted", lobby_env)
        servers.append(lobby)
        await wait_until(lambda: lobby.contains("Peer ready game=201") and game.contains("Peer ready lobby=101", 2))
        recovery = round((time.perf_counter() - started) * 1000, 1)
        group = await lobby_group(lobby_port, "TLS", clients, host)

        async def fresh_ticket(name, ticket):
            assert ticket != old_tickets[name]
            await rejected_admission(host, game_port, name, old_tickets[name])

        await admitted_group(group, game_port, clients, host, fresh_ticket)
        cases.append({"case": "restart-reauthenticates-and-restores-allocation", "recovery_ms": recovery, "players": 4})
        cases.append({"case": "previous-reservation-tickets-rejected-for-four-reused-names", "players": 4})
        return cases
    finally:
        for writer in clients:
            writer.close()
        for server in reversed(servers):
            await asyncio.to_thread(server.stop)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--configuration", default="Release", choices=("Debug", "Release"))
    parser.add_argument("--host", required=True, type=ipaddress.IPv4Address)
    parser.add_argument("--openssl", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if args.host.is_loopback or args.host.is_unspecified:
        parser.error("--host must be an assigned non-loopback interface")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    work = args.output.resolve().parent / ("peer-tls-" + uuid.uuid4().hex[:8])
    work.mkdir()
    with contextlib.ExitStack() as cleanup:
        keys = Path(cleanup.enter_context(tempfile.TemporaryDirectory(prefix="keys-", dir=work)))
        certificates = [create_certificate(args.openssl.resolve(strict=True), keys, name, install, cleanup)
                        for name, install in (("lobby", True), ("game", True), ("observer", False), ("foreign", False))]
        results = asyncio.run(verify(args.configuration, work, str(args.host), *certificates),
                              loop_factory=asyncio.SelectorEventLoop)
    args.output.write_text(json.dumps({"ok": True, "tls": "TLS 1.2", "separate_hosts": False, "cases": results}, indent=2) + "\n",
                           encoding="utf-8")
    print(f"Server peer TLS regression: PASS ({len(results)} cases)")


if __name__ == "__main__":
    main()
