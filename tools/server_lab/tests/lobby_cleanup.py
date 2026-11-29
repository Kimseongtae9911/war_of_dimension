"""격리된 LOCAL_TEST 로비에서 단일 이탈과 동시 종료의 I/O 원인을 API로 관측한다."""
import argparse
import asyncio
import json
from pathlib import Path
import struct
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from baseline import api
from protocol import CONSTANTS, unpack
from runner import Peer, RunState, SCENARIOS, load_scenario


def key(row):
    return tuple(row[name] for name in ('code', 'operation', 'origin', 'frame_type', 'teardown', 'service_stopping'))


def difference(before, after):
    left = {key(row): row['count'] for row in before.get('io_error_details', {}).get('counts', [])}
    rows = []
    for row in after['io_error_details']['counts']:
        count = row['count'] - left.get(key(row), 0)
        if count:
            rows.append(dict(row, count=count))
    return rows


async def snapshot():
    state = await asyncio.to_thread(api, '/api/state')
    row = next(server for server in state['servers'] if server['role'] == 'LobbyServer')
    assert row['status'] == 'live' and 'io_error_details' in row, '원인별 계측이 있는 실행 중 서버가 필요합니다'
    return row


async def quiet():
    deadline = time.monotonic() + 20
    sequences = set()
    while time.monotonic() < deadline:
        row = await snapshot()
        dispatch = row['admission']['dispatcher']
        clean = row['send_queue']['count'] == row['jobs_queued'] == row['jobs_running'] == dispatch['inbox_pending'] == 0
        if clean:
            sequences.add(row['sequence'])
            if len(sequences) >= 3:
                return row
        else:
            sequences.clear()
        await asyncio.sleep(.15)
    raise TimeoutError('원인 계측 실행의 송신/작업 큐 정리 timeout')


async def exercise(mode):
    clients = 8 if mode == 'one-leave' else 128
    state = RunState(load_scenario(SCENARIOS / 'lobby-movement.json'), clients)
    peers = [Peer(state, index, f'Clean{index:04}'.encode().ljust(10, b'\0'), 8) for index in range(clients)]
    marks = []
    try:
        for peer in peers:
            await peer.login(8910)
        for peer in peers:
            marker = peer.sequence
            await peer.send('CS_MOVE', 0, 0)
            await peer.expect('SC_MOVE_PLAYER', marker, lambda body: unpack('SC_MOVE_PLAYER', body)[0] == peer.player_id)
        before = await quiet()
        assert before['io_error_details']['overflow'] == 0
        marks.append({'phase': 'before-close', 'recorded_ms': int(time.time() * 1000), 'snapshot': before})
        for peer in peers:
            peer._cleanup_marker = peer.sequence
        close_ms = int(time.time() * 1000)
        if mode == 'one-leave':
            departed = peers[0]
            departed_id = departed.player_id
            await departed.close()
            for peer in peers[1:]:
                await peer.expect('SC_REMOVE_PLAYER', peer._cleanup_marker, lambda body: struct.unpack_from('<i', body)[0] == departed_id)
            removed = clients - 1
        else:
            await asyncio.gather(*(peer.close() for peer in peers))
            removed = None
        after = await quiet()
        marks.append({'phase': 'after-close', 'recorded_ms': int(time.time() * 1000), 'snapshot': after})
        delta = difference(before, after)
        errors = after['io_errors'] - before['io_errors']
        assert sum(row['count'] for row in delta) == errors and after['io_error_details']['overflow'] == 0
        assert after['jobs_failed'] == 0 and after['admission']['dispatcher']['owner_violations'] == 0
        return {'ok': True, 'mode': mode, 'clients': clients, 'close_started_ms': close_ms,
                'live_observers_removed': removed, 'io_errors_delta': errors, 'counts': delta, 'snapshots': marks,
                'remove_packet_type': CONSTANTS['SC_REMOVE_PLAYER']}
    finally:
        await asyncio.gather(*(peer.close() for peer in peers))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--mode', choices=['one-leave', 'bulk-close'], required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    result = {'ok': False, 'mode': args.mode}
    try:
        result = asyncio.run(exercise(args.mode))
    except Exception as error:
        result['error'] = str(error) or type(error).__name__
        raise
    finally:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(result, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
        print(json.dumps({name: value for name, value in result.items() if name != 'snapshots'}, ensure_ascii=False))


if __name__ == '__main__':
    main()
