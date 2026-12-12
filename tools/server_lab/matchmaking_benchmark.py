"""Compare matchmaking queue latency on an already running LOCAL_TEST lobby."""
import argparse
import asyncio
import json
import math
from pathlib import Path
import statistics
import struct
import time

from protocol import CONSTANTS, packet, unpack
from runner import Peer, RunState, SCENARIOS, load_scenario


CLIENTS = 400
BURST_PERIOD_S = 0.125
CYCLES_PER_BURST = 4
WARMUP_BURSTS = 4
MEASURE_BURSTS = 24


class QueuePeer(Peer):
    def __init__(self, state, index):
        super().__init__(state, index, f'Queue{index:03d}'.encode().ljust(10, b'\0'), 5)
        self.queue_replies = asyncio.Queue()
        self.connect_retries = 0

    async def connect(self, port):
        for attempt in range(4):
            try:
                await super().connect(port)
                return
            except OSError as error:
                if getattr(error, 'winerror', None) != 52 or attempt == 3:
                    raise
                # Retry only a failed TCP connect, before sending login or starting the load.
                self.connect_retries += 1
                await asyncio.sleep(.125 * (attempt + 1))

    async def receive(self):
        try:
            while True:
                size, kind = await self.reader.readexactly(2)
                if size < 2:
                    raise ValueError('invalid frame size')
                body = await self.reader.readexactly(size - 2)
                self.sequence += 1
                if kind == CONSTANTS['SC_MATCH_QUEUE']:
                    self.queue_replies.put_nowait((unpack('SC_MATCH_QUEUE', body)[0], time.perf_counter_ns()))
                else:
                    self.history.append((self.sequence, kind, body))
                    self.changed.set()
        except Exception as error:
            self.error = str(error) or type(error).__name__
            self.changed.set()

    async def set_role_wait(self, waiting, role=0):
        await self.send('CS_MATCH_QUEUE', waiting, role)
        reply, _ = await asyncio.wait_for(self.queue_replies.get(), self.timeout)
        assert reply == waiting, (self.index, reply, waiting)


def percentile(samples, probability):
    return sorted(samples)[math.ceil(len(samples) * probability) - 1]


async def snapshot(path, after_sequence=0, minimum_jobs=0):
    async with asyncio.timeout(8):
        while True:
            try:
                row = json.loads(path.read_text(encoding='utf-8'))
            except (FileNotFoundError, PermissionError, json.JSONDecodeError):
                await asyncio.sleep(.05)
                continue
            dispatcher = row['content']['dispatcher']
            assert dispatcher['timing_enabled'] and not row['stopped'], row
            if (row['sequence'] > after_sequence and not dispatcher['global_pending']
                    and dispatcher['global_jobs'] >= minimum_jobs):
                return row
            await asyncio.sleep(.05)


async def bursts(actors, count):
    expected = [0, 1] * CYCLES_PER_BURST
    frames = b''.join(packet('CS_MATCH_QUEUE', waiting, 0) for waiting in expected)
    latencies_ns = {0: [], 1: []}
    intervals_ms = []
    cpu_start = time.process_time_ns()
    first = time.perf_counter()

    async def collect(peer, sent):
        async with asyncio.timeout(peer.timeout):
            for wanted in expected:
                reply, received = await peer.queue_replies.get()
                assert reply == wanted and received >= sent, (peer.index, reply, wanted)
                latencies_ns[reply].append(received - sent)

    previous_start = first
    for index in range(count):
        if index:
            due = previous_start + BURST_PERIOD_S
            while time.perf_counter() < due:
                await asyncio.sleep(max(0.0, due - time.perf_counter()))
        started = time.perf_counter()
        if index:
            intervals_ms.append((started - previous_start) * 1000)
        previous_start = started
        # Rotate the first writer to avoid consistently favoring the same socket.
        start = index % len(actors)
        order = actors[start:] + actors[:start]
        sends = []
        for peer in order:
            assert peer.queue_replies.empty() and peer.error is None, peer.index
            sends.append(time.perf_counter_ns())
            peer.writer.write(frames)
        await asyncio.gather(*(peer.writer.drain() for peer in order))
        await asyncio.gather(*(collect(peer, sent) for peer, sent in zip(order, sends, strict=True)))
        assert time.perf_counter() - started < BURST_PERIOD_S, 'burst did not complete within one period'

    wall = time.perf_counter() - first
    assert all(peer.queue_replies.empty() and peer.error is None for peer in actors)
    return latencies_ns, {
        'seconds': wall,
        'generator_one_core_percent': (time.process_time_ns() - cpu_start) / (wall * 1e7),
        'generator_interval_p50_ms': statistics.median(intervals_ms),
        'generator_interval_p99_ms': percentile(intervals_ms, .99),
    }


async def measure(actors, metrics, depth):
    await bursts(actors, WARMUP_BURSTS)
    latest = await snapshot(metrics)
    before = await snapshot(metrics, latest['sequence'])
    start = before['content']['dispatcher']
    latencies, result = await bursts(actors, MEASURE_BURSTS)
    ordered_replies = MEASURE_BURSTS * len(actors) * CYCLES_PER_BURST * 2
    assert sum(map(len, latencies.values())) == ordered_replies
    after = await snapshot(metrics, before['sequence'], start['global_jobs'] + ordered_replies)
    finish = after['content']['dispatcher']
    assert before['instance'] == after['instance'] and finish['owner_violations'] == 0
    # The relay posts a global job for the peer reply in addition to the client command.
    global_jobs = finish['global_jobs'] - start['global_jobs']
    assert global_jobs >= ordered_replies, (start, finish)
    assert after['jobs_failed'] == before['jobs_failed'] == 0
    all_ms = [item / 1e6 for values in latencies.values() for item in values]
    result.update(
        queue_depth_before_burst=depth,
        ordered_replies=ordered_replies,
        global_jobs=global_jobs,
        rtt_p50_ms=statistics.median(all_ms),
        rtt_p95_ms=percentile(all_ms, .95),
        rtt_p99_ms=percentile(all_ms, .99),
        cancel_rtt_p99_ms=percentile(latencies[0], .99) / 1e6,
        apply_rtt_p99_ms=percentile(latencies[1], .99) / 1e6,
        global_busy_us=(finish['global_busy_us'] - start['global_busy_us']) / ordered_replies,
        global_wait_us=(finish['global_wait_us'] - start['global_wait_us']) / ordered_replies,
        global_busy_us_total=finish['global_busy_us'] - start['global_busy_us'],
        global_wait_us_total=finish['global_wait_us'] - start['global_wait_us'],
        metrics_sequences=[before['sequence'], after['sequence']],
    )
    return result


async def exercise(metrics):
    state = RunState(load_scenario(SCENARIOS / 'lobby-movement.json'), CLIENTS)
    peers = [QueuePeer(state, index) for index in range(CLIENTS)]
    channels = [[] for _ in range(4)]
    try:
        for peer in peers:
            await peer.login(8910)
            failed, channel = struct.unpack('<?i', await peer.expect('SC_CHANGE_CHANNEL'))
            assert not failed and 0 <= channel < len(channels), (failed, channel)
            channels[channel].append(peer)
        assert [len(channel) for channel in channels] == [100] * 4
        actors = [peer for channel in channels for peer in channel[50:54]]

        for peer in actors:
            await peer.set_role_wait(1)
        short = await measure(actors, metrics, len(actors))
        for peer in actors:
            await peer.set_role_wait(0)

        for peer in peers:
            await peer.set_role_wait(1)
        long = await measure(actors, metrics, len(peers))

        boss = peers[-1]
        await boss.send('CS_MATCH_QUEUE', 1, 1)
        slots = [unpack('SC_MATCH', await peer.expect('SC_MATCH'))[0] for peer in (*peers[:3], boss)]
        assert slots == [0, 1, 2, 3] and not any(peer.error for peer in peers), slots
        return {'population': [len(channel) for channel in channels], 'actors': len(actors),
                'setup_connect_retries': sum(peer.connect_retries for peer in peers),
                'period_ms': BURST_PERIOD_S * 1000, 'cycles_per_burst': CYCLES_PER_BURST,
                'warmup_bursts': WARMUP_BURSTS, 'measure_bursts': MEASURE_BURSTS,
                'cases': [short, long], 'slots': slots}
    finally:
        await asyncio.gather(*(peer.close() for peer in peers))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--metrics', type=Path, required=True, help='LobbyServer.json from this run')
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    result = {'passed': False}
    try:
        result.update(asyncio.run(exercise(args.metrics)))
        result['passed'] = True
    except Exception as error:
        result['error'] = str(error) or type(error).__name__
        raise
    finally:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(result, indent=2), encoding='utf-8')
        print(json.dumps(result, ensure_ascii=False))


if __name__ == '__main__':
    main()
