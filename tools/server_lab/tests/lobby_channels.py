"""실행 중인 LOCAL_TEST 로비의 기본 정원4·다중 채널 수명/시야/입력/매칭 회귀.

시작/종료와 worker 설정은 호출자가 소유한다. 제품 프로토콜을 바꾸지 않는다.
"""
import argparse
import asyncio
import json
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from protocol import CONSTANTS, TYPES, packet, unpack
from runner import RunState, SCENARIOS, load_scenario
from lobby_movement import ObservedPeer


def removals(peer, after):
    return [struct.unpack_from('<i', body)[0] for sequence, kind, body in peer.history
            if sequence > after and kind == CONSTANTS['SC_REMOVE_PLAYER']]


async def channel(peer, destination, success=True):
    marker = peer.sequence
    peer.writer.write(struct.pack('<BBh', 4, CONSTANTS['CS_CHANGE_CHANNEL'], destination))
    await peer.writer.drain()
    body = await peer.expect('SC_CHANGE_CHANNEL', marker)
    failed, actual = struct.unpack('<?i', body)
    assert failed != success, (destination, failed, actual)
    if success:
        assert actual == destination, (actual, destination)
        peer.player_id = unpack('SC_LOGIN_INFO', await peer.expect('SC_LOGIN_INFO', marker))[0]
    return marker


async def exercise():
    state = RunState(load_scenario(SCENARIOS / 'lobby-movement.json'), 8)
    peers = []
    rows = []

    async def login():
        peer = ObservedPeer(state, len(peers))
        peers.append(peer)
        await peer.login(8910)
        return peer

    try:
        for _ in range(8):
            await login()
        for index, peer in enumerate(peers):
            assigned = await peer.expect('SC_CHANGE_CHANNEL')
            assert struct.unpack('<?i', assigned) == (False, index // 4)

        await channel(peers[0], -1, False)
        await channel(peers[0], 32767, False)
        await channel(peers[0], 1, False)
        await channel(peers[0], 0)
        rows.append({'case': 'negative-upper-full-same-channel', 'passed': True})

        # GetView가 빌린 참조일 때도 회전/외형 방송은 소유 채널의 이웃에게만 전달되어야 한다.
        assert TYPES['CS_ROTATE_PACKET']['size'] == struct.calcsize('<BB6f')
        assert TYPES['CS_CUSTOMIZE_PACKET']['size'] == struct.calcsize('<BB56s')
        for group in (0, 1):
            sender = peers[group * 4]
            same = peers[group * 4:(group + 1) * 4]
            outside = [peer for peer in peers if peer not in same]
            model = unpack('SC_LOGIN_INFO', await sender.expect('SC_LOGIN_INFO'))[4]
            marks = {peer: peer.sequence for peer in peers}
            basis = (0., 0., 1., 1., 0., 0.)
            sender.writer.write(packet('CS_MOVE', 2, 0)
                                + struct.pack('<BB6f', 26, CONSTANTS['CS_ROTATE'], *basis)
                                + struct.pack('<BB56s', 58, CONSTANTS['CS_CUSTOMIZE'], model)
                                + packet('CS_MOVE', 0, 0))
            await sender.writer.drain()
            for peer in same:
                if peer is not sender:
                    body = await peer.expect('SC_ROTATE_PLAYER', marks[peer])
                    assert unpack('SC_ROTATE_PLAYER', body) == (sender.player_id, *basis)
                body = await peer.expect('SC_MODEL_CUSTOMIZE', marks[peer])
                assert body == struct.pack('<i56s', sender.player_id, model)
            for peer in outside:
                # 대상 방송이 끝난 뒤 후속 ACK까지 읽어 관찰 대기 시간에 의존하지 않는다.
                marker = peer.sequence
                await peer.send('CS_MOVE', 0, 0)
                await peer.expect('SC_MOVE_PLAYER', marker, lambda body: unpack('SC_MOVE_PLAYER', body)[0] == peer.player_id)
                assert not any(seq > marks[peer] and kind in (CONSTANTS['SC_ROTATE_PLAYER'], CONSTANTS['SC_MODEL_CUSTOMIZE'])
                               for seq, kind, _ in peer.history), '다른 채널에 시야 방송 유출'
        rows.append({'case': 'borrowed-view-rotation-customize-channel-isolation', 'channels': 2, 'recipients_each': 4})

        waiting, neighbor = peers[0], peers[1]
        marker = neighbor.sequence
        await waiting.send('CS_MATCH', True, 0, 0)
        ack = waiting.sequence
        await waiting.send('CS_MOVE', 0, 0)
        await waiting.expect('SC_MOVE_PLAYER', ack, lambda body: unpack('SC_MOVE_PLAYER', body)[0] == waiting.player_id)
        await neighbor.expect('SC_MOVE_PLAYER', marker, lambda body: unpack('SC_MOVE_PLAYER', body)[0] == waiting.player_id)
        assert waiting.player_id not in removals(neighbor, marker), '매칭 대기자를 로비 시야에서 제거함'
        await waiting.send('CS_MATCH', False, 0, 0)
        ack = waiting.sequence
        await waiting.send('CS_MOVE', 0, 0)
        await waiting.expect('SC_MOVE_PLAYER', ack, lambda body: unpack('SC_MOVE_PLAYER', body)[0] == waiting.player_id)
        rows.append({'case': 'matching-wait-retains-lobby-visibility', 'passed': True})

        observer, departed = peers[0], peers[3]
        await observer.expect('SC_ADD_PLAYER')
        marker, old = observer.sequence, departed.player_id
        await departed.close()
        await observer.expect('SC_REMOVE_PLAYER', marker, lambda data: struct.unpack_from('<i', data)[0] == old)
        assert all(0 <= value < 4 for value in removals(observer, marker))
        rows.append({'case': 'disconnect-removes-frozen-id', 'id': old})

        mover, old_observer = peers[4], peers[5]
        marker, own_marker, old = old_observer.sequence, mover.sequence, mover.player_id
        await channel(mover, 0)
        await old_observer.expect('SC_REMOVE_PLAYER', marker, lambda data: struct.unpack_from('<i', data)[0] == old)
        assert old not in removals(mover, own_marker), '이동한 본인에게 출발 제거 전송'
        await mover.send('CS_MOVE', 1, 0)
        for target in [2, 0] * 6:
            await channel(mover, target)
            marker = mover.sequence
            await mover.send('CS_MOVE', 2, 0)
            await mover.expect('SC_MOVE_PLAYER', marker, lambda data: unpack('SC_MOVE_PLAYER', data)[4] == 2)
        marker = mover.sequence
        await mover.send('CS_MOVE', 0, 0)
        await mover.expect('SC_MOVE_PLAYER', marker, lambda data: unpack('SC_MOVE_PLAYER', data)[4] == 0)
        await asyncio.sleep(.08)
        assert unpack('SC_MOVE_PLAYER', mover.moves[mover.player_id][1])[4] == 0
        rows.append({'case': 'moving-transfer-reroutes-timer-and-stop', 'transfers': 13})

        for peer in (peers[0], peers[4], peers[5]):
            marker = len(peer.observations)
            peer.writer.write(b''.join(packet('CS_MOVE', value, 0) for value in [1, 0] * 100))
            await peer.writer.drain()
            deadline = asyncio.get_running_loop().time() + 4
            while sum(data[0] == peer.player_id for _, data in peer.observations[marker:]) < 200:
                assert asyncio.get_running_loop().time() < deadline, 'FIFO 응답 누락'
                await asyncio.sleep(.005)
            values = [data[4] for _, data in peer.observations[marker:] if data[0] == peer.player_id]
            assert values[:200] == [1, 0] * 100, ('입력 FIFO 손상', peer.index, len(values), values[:20])
        rows.append({'case': 'three-peers-two-channels-200-inputs', 'passed': True})

        active = [peer for peer in peers if peer is not departed]
        markers = {peer.index: peer.sequence for peer in active}
        message = 'global-check'.encode('utf-16-le').ljust(60, b'\0')
        payload = struct.pack('<i10s60sB', mover.player_id, mover.name, message, 0)
        mover.writer.write(bytes([len(payload) + 2, CONSTANTS['CS_CHAT']]) + payload)
        await mover.writer.drain()
        for peer in active:
            await peer.expect('SC_CHAT', markers[peer.index])
        rows.append({'case': 'global-chat-reaches-active-channels', 'recipients': len(active)})

        # DB 없는 선택 기능 요청 뒤에도 정상 이동 응답이 이어져야 한다.
        mover.writer.write(struct.pack('<BBi', 6, CONSTANTS['CS_SHOP'], 0))
        mover.writer.write(bytes([2, CONSTANTS['CS_OPEN_BLOCKCHAIN']]))
        await mover.writer.drain()
        marker = mover.sequence
        await mover.send('CS_MOVE', 0, 0)
        await mover.expect('SC_MOVE_PLAYER', marker)
        rows.append({'case': 'database-disabled-feature-does-not-crash', 'passed': True})

        for peer in peers:
            await peer.close()
        await asyncio.sleep(.15)
        async def queue(peer, waiting, role=0):
            marker = peer.sequence
            await peer.send('CS_MATCH_QUEUE', waiting, role)
            body = await peer.expect('SC_MATCH_QUEUE', marker)
            assert unpack('SC_MATCH_QUEUE', body) == (waiting,), (waiting, body)

        abandoned = await login()
        await queue(abandoned, 1, 1)
        # 같은 채널에서 제거 통지를 받은 뒤 새 요청을 시작해 서버 정리까지 기다린다.
        observer = await login()
        marker = observer.sequence
        await abandoned.close()
        await observer.expect('SC_REMOVE_PLAYER', marker, lambda body: struct.unpack('<i', body)[0] == abandoned.player_id)
        await observer.close()
        group = [await login() for _ in range(5)]
        for index, peer in enumerate(group):
            await channel(peer, index + 2)

        first, legacy_hero, second, third, boss = group
        cycles = 32
        marker = first.sequence
        # TCP 프레임 합쳐서 보내기. 마지막 요청은 한 바이트 뒤에서 분할한다.
        data = (packet('CS_MATCH_QUEUE', 1, 0) + packet('CS_MATCH_QUEUE', 0, 0)) * cycles
        final = packet('CS_MATCH_QUEUE', 1, 0)
        first.writer.write(data + final[:1])
        await first.writer.drain()
        expected = [1, 0] * cycles
        deadline = asyncio.get_running_loop().time() + 4
        while True:
            actual = [unpack('SC_MATCH_QUEUE', body)[0] for seq, kind, body in first.history
                      if seq > marker and kind == CONSTANTS['SC_MATCH_QUEUE']]
            if len(actual) >= len(expected):
                break
            assert asyncio.get_running_loop().time() < deadline, ('queue replies missing', len(actual))
            await asyncio.sleep(.005)
        assert actual == expected, actual
        last = next(seq for seq, kind, _ in reversed(first.history) if seq > marker and kind == CONSTANTS['SC_MATCH_QUEUE'])
        first.writer.write(final[1:])
        await first.writer.drain()
        body = await first.expect('SC_MATCH_QUEUE', last)
        assert unpack('SC_MATCH_QUEUE', body) == (1,), (last, body)
        actual.append(1)
        rows.append({'case': 'repeated-queue-toggle-with-split-frame', 'cycles': cycles, 'ordered_replies': len(actual)})

        # 이전 클라이언트는 기존 요청과 기존 응답만 받는다.
        marker = legacy_hero.sequence
        await legacy_hero.send('CS_MATCH', True, 0, 0xffffffff)
        await legacy_hero.send('CS_MOVE', 0, 0)
        await legacy_hero.expect('SC_MOVE_PLAYER', marker)
        await queue(second, 1)
        await queue(third, 1)
        await queue(second, 1)
        await channel(first, 7, False)
        await queue(first, 0)
        await queue(first, 0)
        await channel(first, 7)
        await queue(first, 1)

        # 게임 서버 ACK 뒤 이동이 안내된 세션의 취소는 매치를 되돌리지 않는다.
        boss_marker = boss.sequence
        await queue(boss, 1, 1)
        selected = (legacy_hero, second, third, boss)
        slots = [unpack('SC_MATCH', await peer.expect('SC_MATCH'))[0] for peer in selected]
        assert slots == [0, 1, 2, 3], slots
        await boss.send('CS_MATCH_QUEUE', 0, 1)

        marker = first.sequence
        await first.send('CS_MOVE', 0, 0)
        await first.expect('SC_MOVE_PLAYER', marker)
        assert all(peer.error is None for peer in group)
        assert not any(kind == CONSTANTS['SC_MATCH_PLAYER'] for _, kind, _ in first.history)
        assert not any(kind == CONSTANTS['SC_MATCH_QUEUE'] for _, kind, _ in legacy_hero.history)
        assert [unpack('SC_MATCH_QUEUE', body)[0] for seq, kind, body in boss.history
                if seq > boss_marker and kind == CONSTANTS['SC_MATCH_QUEUE']] == [1]
        rows.append({'case': 'cross-channel-fifo-legacy-cancel-and-match-wins', 'slots': slots, 'rejoined_stays_waiting': True})

        a, b, c, next_boss = [await login() for _ in range(4)]
        await queue(first, 1, 1)
        await queue(a, 1)
        await queue(b, 1)
        await queue(first, 1, 0)
        await queue(c, 1)
        await next_boss.send('CS_MATCH_QUEUE', 1, 1)
        slots = [unpack('SC_MATCH', await peer.expect('SC_MATCH'))[0] for peer in (a, b, first, next_boss)]
        assert slots == [0, 1, 2, 3], slots

        # 역할을 바꾼 뒤 취소 요청의 역할 필드가 달라도 현재 노드를 제거한다.
        await queue(c, 1, 1)
        await queue(c, 0, 0)
        await queue(c, 0, 1)
        rows.append({'case': 'role-changes-keep-destination-fifo-and-indexed-cancel', 'slots': slots, 'passed': True})

        for name, fields in (
            ('CS_MATCH', (True, 255, 0)),
            ('CS_MATCH_QUEUE', (1, 255)),
            ('CS_MATCH_QUEUE', (2, 0)),
        ):
            bad = await login()
            await bad.send(name, *fields)
            deadline = asyncio.get_running_loop().time() + 3
            while bad.error is None:
                assert asyncio.get_running_loop().time() < deadline, ('invalid match request accepted', name, fields)
                await asyncio.sleep(.005)
            await bad.close()
        rows.append({'case': 'invalid-match-requests-rejected', 'cases': 3})

        legacy = await login()
        marker = legacy.sequence
        legacy.writer.write(struct.pack('<BBi', 6, CONSTANTS['CS_DUMMY_CLIENT'], 0))
        await legacy.writer.drain()
        await legacy.expect('SC_DUMMY_LOGIN_INFO', marker)
        marker = await channel(legacy, 2)
        await legacy.expect('SC_MOVE_PLAYER', marker, lambda data: unpack('SC_MOVE_PLAYER', data)[0] == 8 + legacy.player_id)
        rows.append({'case': 'channel-transfer-preserves-legacy-dummy-policy', 'passed': True})
        return rows
    finally:
        for peer in peers:
            await peer.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    result = {'passed': False, 'requires': 'LOCAL_TEST; capacity=4; at least 8 channels; DB off'}
    try:
        result['cases'] = asyncio.run(exercise())
        result['passed'] = True
    except Exception as error:
        result['error'] = str(error) or type(error).__name__
        raise
    finally:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding='utf-8')
        print(json.dumps(result, ensure_ascii=False))


if __name__ == '__main__':
    main()
