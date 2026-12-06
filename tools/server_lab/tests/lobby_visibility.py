"""정지한 관찰자의 시야 이탈/재진입과 ADD 뒤 좌표 초기화를 실제 TCP에서 검사한다."""
import argparse
import asyncio
import json
import math
import struct
from pathlib import Path
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from protocol import CONSTANTS, unpack
from runner import RunState, SCENARIOS, load_scenario
from lobby_movement import ObservedPeer
from lobby_channels import removals


async def exercise():
    state = RunState(load_scenario(SCENARIOS / 'lobby-movement.json'), 2)
    mover, observer = peers = [ObservedPeer(state, index) for index in range(2)]
    try:
        for peer in peers:
            await peer.login(8910)
        await asyncio.sleep(.15)
        assert mover.player_id in observer.moves and observer.player_id in mover.moves, '정지 이웃의 초기 좌표 누락'
        start = unpack('SC_MOVE_PLAYER', observer.moves[observer.player_id][1])[1:4]
        marks = {peer: peer.sequence for peer in peers}
        # NavMeshData2의 (20,20)→(20,-12) 구간은 통행 가능하다. X축 직선은 벽에 막힌다.
        await mover.send('CS_MOVE', 2, 0)
        deadline = time.monotonic() + 6
        while True:
            position = unpack('SC_MOVE_PLAYER', mover.moves[mover.player_id][1])[1:4]
            if math.dist(start, position) > 32:
                break
            assert time.monotonic() < deadline, ('시야 밖 이동 경로 확보 실패', position)
            await asyncio.sleep(.03)
        await mover.send('CS_MOVE', 0, 0)
        await asyncio.sleep(.15)
        assert mover.player_id in removals(observer, marks[observer]), '정지 관찰자에게 이탈 REMOVE 누락'
        assert observer.player_id in removals(mover, marks[mover]), '이동자에게 이탈 REMOVE 누락'
        marks = {peer: peer.sequence for peer in peers}
        await mover.send('CS_MOVE', 1, 0)
        await observer.expect('SC_ADD_PLAYER', marks[observer])
        await mover.expect('SC_ADD_PLAYER', marks[mover])
        await observer.expect('SC_MOVE_PLAYER', marks[observer], lambda body: unpack('SC_MOVE_PLAYER', body)[0] == mover.player_id)
        await mover.send('CS_MOVE', 0, 0)
        await asyncio.sleep(.15)
        own = unpack('SC_MOVE_PLAYER', mover.moves[mover.player_id][1])
        seen = unpack('SC_MOVE_PLAYER', observer.moves[mover.player_id][1])
        assert own[1:5] == seen[1:5] and seen[4] == 0, '재진입 최종 위치/정지 불일치'
        assert all(peer.error is None for peer in peers)
        # 기존 legacy dummy의 위치 초기화를 이용해 여러 셀을 한 번에 넘어간다.
        # 전용 teleport 패킷/지형 판정 우회는 추가하지 않는다.
        marker = observer.sequence
        for attempt in range(16):
            own_marker = mover.sequence
            mover.writer.write(struct.pack('<BBi', 6, CONSTANTS['CS_DUMMY_CLIENT'], attempt))
            await mover.writer.drain()
            body = await mover.expect('SC_DUMMY_LOGIN_INFO', own_marker)
            _, x, y, z = struct.unpack('<ifff', body)
            if math.dist(start, (x, y, z)) > 90:
                break
        else:
            raise AssertionError('legacy dummy의 다중 셀 이동 위치 확보 실패')
        await observer.expect('SC_REMOVE_PLAYER', marker, lambda body: struct.unpack_from('<i', body)[0] == mover.player_id)
        return {'passed': True, 'cases': ['stationary-neighbor-initial-position', 'symmetric-exit-with-stationary-observer', 'reentry-add-position-final-stop', 'multi-cell-jump-cleans-old-view']}
    finally:
        for peer in peers:
            await peer.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    result = {'passed': False}
    try:
        result.update(asyncio.run(exercise()))
    except Exception as error:
        result['error'] = str(error)
        raise
    finally:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding='utf-8')
        print(json.dumps(result, ensure_ascii=False))


if __name__ == '__main__':
    main()
