"""한 관찰자의 수신을 잠시 멈춰 미제출 주변 이동 병합·복귀·최종 정지를 실제 TCP로 검사한다."""
import argparse
import asyncio
import json
from pathlib import Path
import socket
import struct
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from baseline import api
from protocol import CONSTANTS, unpack
from runner import RunState, SCENARIOS, load_scenario
from performance import verify_nearby_stop
from lobby_movement import ObservedPeer


def lobby(snapshot):
    return next(row for row in snapshot['servers'] if row['role'] == 'LobbyServer')


async def exercise(clients, seconds):
    state = RunState(load_scenario(SCENARIOS / 'lobby-movement.json'), clients)
    peers = [ObservedPeer(state, index) for index in range(clients)]
    observer, movers = peers[0], peers[1:]
    paused = False
    samples = []
    try:
        for peer in peers:
            await peer.login(8910)
        channels = {}
        for peer in peers:
            assignments = [struct.unpack('<?i', body) for _, kind, body in peer.history if kind == CONSTANTS['SC_CHANGE_CHANNEL']]
            channels[peer.index] = next((channel for failed, channel in reversed(assignments) if not failed), None)
        assert len(set(channels.values())) == 1 and None not in channels.values(), '같은 채널에 모든 검사 참가자가 있어야 합니다'
        before = lobby(await asyncio.to_thread(api, '/api/state'))
        assert 'coalesced' in before['send_queue'], '새 송신 계측이 필요합니다'
        observer.writer.get_extra_info('socket').setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1024)
        observer.writer.transport.pause_reading()
        paused = True
        begin, pulse, next_sample = time.monotonic(), 0, 0
        while time.monotonic() - begin < seconds:
            await asyncio.gather(*(p.send('CS_MOVE', 4 if pulse % 2 == 0 else 8, 0) for p in movers))
            pulse += 1
            if time.monotonic() - begin >= next_sample:
                row = lobby(await asyncio.to_thread(api, '/api/state'))
                samples.append({'timestamp_ms': row['timestamp_ms'], 'queue': row['send_queue'], 'private_bytes': row['private_bytes']})
                next_sample += 1
            await asyncio.sleep(max(0, begin + pulse * .25 - time.monotonic()))
        after = lobby(await asyncio.to_thread(api, '/api/state'))
        replaced = after['send_queue']['coalesced'] - before['send_queue']['coalesced']
        assert replaced > 0, '실제 송신 적체/병합을 재현하지 못했습니다'
        markers = {p: p.sequence for p in peers}
        await asyncio.gather(*(p.send('CS_MOVE', 0, 0) for p in movers))
        observer.writer.transport.resume_reading()
        paused = False
        for peer in movers:
            await peer.expect('SC_MOVE_PLAYER', markers[peer], lambda body, p=peer: unpack('SC_MOVE_PLAYER', body)[0] == p.player_id and unpack('SC_MOVE_PLAYER', body)[4] == 0)
        deadline = time.monotonic() + 10
        while True:
            try:
                count = verify_nearby_stop(observer, peers, channels)
                assert count == clients - 1
                break
            except AssertionError:
                assert time.monotonic() < deadline, '느린 관찰자 복귀 뒤 최종 상태 수렴 실패'
                await asyncio.sleep(.05)
        return {'passed': True, 'paused_s': seconds, 'clients': clients, 'coalesced_delta': replaced,
                'queued_peak_sampled': max(sample['queue']['count'] for sample in samples),
                'max_socket_queue_peak_sampled': max(sample['queue']['max_socket_count'] for sample in samples),
                'nearby_final_checks': count, 'samples': samples}
    finally:
        if paused:
            observer.writer.transport.resume_reading()
        for peer in peers:
            await peer.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--clients', type=int, default=17)
    parser.add_argument('--seconds', type=float, default=15)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    if not 2 <= args.clients <= 32 or not 1 <= args.seconds <= 30:
        parser.error('clients=2..32, seconds=1..30')
    result = {'passed': False}
    try:
        result.update(asyncio.run(exercise(args.clients, args.seconds)))
    except Exception as error:
        result['error'] = str(error)
        raise
    finally:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding='utf-8')
        print(json.dumps({k: v for k, v in result.items() if k != 'samples'}, ensure_ascii=False))


if __name__ == '__main__':
    main()
