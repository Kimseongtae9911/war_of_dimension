import copy
import importlib.util
from pathlib import Path
import unittest

spec = importlib.util.spec_from_file_location('movement_measurement', Path(__file__).resolve().parents[3] / 'scripts/Measure-LobbyMovementLoad.py')
measurement = importlib.util.module_from_spec(spec)
spec.loader.exec_module(measurement)


class ScaleGates(unittest.TestCase):
    def setUp(self):
        self.row = {'servers': {'LobbyServer': {
            name: {'samples': 100, 'p99_us_upper': limit, 'overflow': 0}
            for name, limit in measurement.LATENCY_LIMITS_US.items()}}}

    def test_inclusive_limits_and_one_slow_metric(self):
        self.assertTrue(measurement.latency_gate(self.row)['passed'])
        self.row['servers']['LobbyServer']['send_wait_us']['p99_us_upper'] *= 2
        gate = measurement.latency_gate(self.row)
        self.assertFalse(gate['passed'])
        self.assertTrue(gate['checks']['packet_job_wait_us']['passed'])

    def test_absent_empty_overflow_and_invalid_values_fail_closed(self):
        self.assertFalse(measurement.latency_gate({})['passed'])
        for field, bad in [('samples', 0), ('overflow', 1), ('p99_us_upper', None),
                           ('p99_us_upper', float('nan')), ('p99_us_upper', -1), ('p99_us_upper', True)]:
            with self.subTest(field=field, value=bad):
                row = copy.deepcopy(self.row)
                row['servers']['LobbyServer']['send_wait_us'][field] = bad
                self.assertFalse(measurement.latency_gate(row)['passed'])


if __name__ == '__main__':
    unittest.main()
