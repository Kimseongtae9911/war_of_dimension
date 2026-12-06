import math
from pathlib import Path
import sys
import unittest
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from native_moves import NativeMoves, DLL_PATH
from protocol import packet, unpack

@unittest.skipUnless(DLL_PATH.exists(), 'Build-ServerLabDecoder.ps1 required')
class NativeMoveTests(unittest.TestCase):
    def test_frames_boundaries_order_and_own_path(self):
        moves = NativeMoves()
        payload = b''.join(packet('SC_MOVE_PLAYER', i % 4, i * 1.0, 3, 0, 1, i) for i in range(71))
        # 임의 TCP 분할 후 재결합: 모든 frame의 sequence와 최신 body를 Python 기준과 대조.
        pending, seq, offset, position, count, distance = bytearray(), 0, 0, None, 0, 0
        for byte in payload:
            pending.append(byte)
            result = moves.feed(pending, 0, seq, 0, True, position)
            if result.count:
                seq += result.count
                del pending[:result.count * 27]
                count += result.own_count
                distance += result.distance
                if result.own_count:
                    position = result.measure_x, result.measure_z
        self.assertEqual(seq, 71)
        self.assertEqual(len(pending), 0)
        self.assertEqual(count, 18)
        self.assertEqual(distance, 68)
        for player in range(4):
            last = max(i for i in range(71) if i % 4 == player)
            self.assertEqual(moves[player], (last + 1, payload[last * 27 + 2:(last + 1) * 27]))
        result = moves.feed(bytearray(payload), 0, 100, 0, False, None)
        self.assertEqual(result.count, 32)
        self.assertEqual(result.own_count, 0)
        moves.clear()
        self.assertEqual(len(moves), 0)
        moves.feed(bytearray(payload[:27]), 0, 0, 0, False, None)
        self.assertEqual(list(moves), [0])
        self.assertEqual(moves[0][0], 1)

    def test_control_stop_nonfinite_and_fallback(self):
        moves = NativeMoves()
        data = bytearray(packet('SC_MOVE_PLAYER', 2, 1, 3, 0, 1, 1) + packet('SC_MOVE_PLAYER', 2, 4, 3, 0, 0, 2))
        result = moves.feed(data, 0, 0, 2, True, (0, 0))
        self.assertEqual((result.own_count, result.measure_x, result.x, result.direction), (1, 1, 4, 0))
        self.assertEqual(unpack('SC_MOVE_PLAYER', moves[2][1])[4], 0)
        self.assertEqual(moves.feed(bytearray([2, 255]), 0, 2, 2, False, None).count, 0)
        for x in (math.inf, -math.inf, math.nan):
            with self.assertRaises(ValueError):
                moves.feed(bytearray(packet('SC_MOVE_PLAYER', 0, x, 3, 0, 1, 0)), 0, 0, 0, True, None)
        self.assertEqual(moves.feed(bytearray(packet('SC_MOVE_PLAYER', -1, 0, 3, 0, 1, 0)), 0, 0, 0, True, None).count, 0)
        moves[-1] = (10, packet('SC_MOVE_PLAYER', -1, 0, 3, 0, 1, 0)[2:])
        self.assertEqual(moves[-1][0], 10)
        moves.clear()
        self.assertEqual(len(moves), 0)

if __name__ == '__main__':
    unittest.main()
