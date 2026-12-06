import copy
import json
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from performance import expected_nearby_checks, verify_nearby_stop
from protocol import packet
from runner import load_scenario, SCENARIOS


class LobbyLoad(unittest.TestCase):
    def test_expected_nearby_uses_actual_positions(self):
        rows = [{'lobby_channel': channel, 'x': x, 'y': 0, 'z': 0} for channel, x in [(0, 0), (0, 20), (0, 40), (1, 0)]]
        self.assertEqual(expected_nearby_checks(rows), 4)
        rows[0]['x'] = float('nan')
        with self.assertRaises(ValueError):
            expected_nearby_checks(rows)

    def test_nearby_contract(self):
        def body(player, x, direction=0):
            return (1, packet('SC_MOVE_PLAYER', player, x, 0, 0, direction, 1)[2:])
        first = SimpleNamespace(index=0, player_id=0, moves={0: body(0, 0), 1: body(1, 2)})
        second = SimpleNamespace(index=1, player_id=1, moves={1: body(1, 2)})
        peers, channels = [first, second], {0: 0, 1: 0}
        self.assertEqual(verify_nearby_stop(first, peers, channels), 1)
        first.moves[1] = body(1, 1)
        with self.assertRaises(AssertionError):
            verify_nearby_stop(first, peers, channels)
        first.moves[1] = body(1, 2, 1)
        with self.assertRaises(AssertionError):
            verify_nearby_stop(first, peers, channels)
        del first.moves[1]
        with self.assertRaises(AssertionError):
            verify_nearby_stop(first, peers, channels)
        self.assertEqual(verify_nearby_stop(first, peers, {0: 0, 1: 1}), 0)
        second.moves[1] = body(1, 31)
        self.assertEqual(verify_nearby_stop(first, peers, channels), 0)
        with self.assertRaises(AssertionError):
            verify_nearby_stop(first, peers, {0: None, 1: None})

    def test_scenario_requires_settlement_and_boolean(self):
        data = load_scenario(SCENARIOS / 'perf-lobby-load.json')
        for bad in (1, 'true'):
            copy_data = copy.deepcopy(data)
            copy_data['performance']['verify_nearby'] = bad
            with tempfile.TemporaryDirectory() as folder:
                path = Path(folder) / 'scenario.json'
                path.write_text(json.dumps(copy_data), encoding='utf-8')
                with self.assertRaises(ValueError):
                    load_scenario(path)
        del data['performance']['settle_s']
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / 'scenario.json'
            path.write_text(json.dumps(data), encoding='utf-8')
            with self.assertRaises(ValueError):
                load_scenario(path)


if __name__ == '__main__':
    unittest.main()
