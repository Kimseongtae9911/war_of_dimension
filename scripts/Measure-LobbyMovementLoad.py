"""보존한 Release 실행 파일을 교대 배치해 로비 이동 부하를 동일 입력으로 비교한다."""
import argparse
import collections
import hashlib
import json
import math
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools/server_lab'))
from baseline import one_run, write
from performance import expected_nearby_checks

EXECUTABLES = {'Lobby_Server.exe': ROOT / 'artifacts/bin/Release/LobbyServer/Lobby_Server.exe',
               'Game_Server.exe': ROOT / 'artifacts/bin/Release/GameServer/Game_Server.exe'}

LATENCY_LIMITS_US = {'packet_job_wait_us': 16384, 'lobby_movement_gap_us': 32768, 'send_wait_us': 16384}


def latency_gate(row):
    """실행별 p99 bucket 상한으로 판정하며 누락·빈 표본·overflow를 통과시키지 않는다."""
    metrics = row.get('servers', {}).get('LobbyServer', {})
    checks = {}
    for name, limit in LATENCY_LIMITS_US.items():
        histogram = metrics.get(name) or {}
        value = histogram.get('p99_us_upper')
        valid = (type(value) in (int, float) and math.isfinite(value) and value >= 0
                 and type(histogram.get('samples')) is int and histogram['samples'] > 0
                 and histogram.get('overflow') == 0)
        checks[name] = {'p99_us_upper': value, 'limit_us': limit, 'valid': valid, 'passed': valid and value <= limit}
    return {'passed': all(check['passed'] for check in checks.values()), 'checks': checks}


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def ensure_stopped():
    if any((ROOT / '.runtime' / name).exists() for name in ('server-lab.json', 'processes.json')):
        raise RuntimeError('기존 실행을 먼저 종료해야 합니다')


def capture(output, stage):
    ensure_stopped()
    output.mkdir(parents=True, exist_ok=False)
    sources = set()
    sources.update(ROOT / name for name in ('Directory.Build.props', 'Directory.Build.targets'))
    for folder in ('Server/Lobby_Server', 'Server/ServerCore', 'Shared/Protocol'):
        sources.update(p for p in (ROOT / folder).rglob('*') if p.suffix in ('.h', '.cpp', '.vcxproj', '.json'))
    for pattern in ('tools/server_lab/*.py', 'tools/server_lab/scenarios/*.json', 'scripts/*.ps1', 'scripts/Measure-LobbyMovementLoad.py'):
        sources.update(ROOT.glob(pattern))
    assets = [p for folder in ('Server/Lobby_Server/Resource', 'Server/Game_Server/Resource') for p in (ROOT / folder).rglob('*') if p.is_file()]
    sources.update((ROOT / 'Server/Game_Server').glob('*.h'))
    sources.update((ROOT / 'tools/server_lab/native').glob('*.*'))
    for path in sources:
        target = output / 'source-snapshot' / path.relative_to(ROOT)
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(path, target)
    decoder = ROOT / 'artifacts/bin/Release/ServerLabDecoder/ServerLabDecoder.dll'
    if decoder.exists():
        shutil.copy2(decoder, output / decoder.name)
    for name, path in EXECUTABLES.items():
        shutil.copy2(path, output / name)
    write(output / 'manifest.json', {'stage': stage, 'commit': subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=ROOT, text=True).strip(),
          'hashes': {str(p.relative_to(ROOT)): sha(p) for p in sources},
          'assets': {str(p.relative_to(ROOT)): sha(p) for p in assets}, 'executables': {name: sha(path) for name, path in EXECUTABLES.items()}})
    (output / 'working.diff').write_bytes(subprocess.check_output(['git', 'diff', 'HEAD', '--binary'], cwd=ROOT))


def compare(args):
    ensure_stopped()
    args.output.mkdir(parents=True, exist_ok=False)
    manifests = {stage: json.loads((folder / 'manifest.json').read_text(encoding='utf-8')) for stage, folder in [('before', args.before), ('after', args.after)]}
    if args.metrics_comparison and manifests['before']['executables'] != manifests['after']['executables']:
        raise ValueError('계측 비용 비교에는 동일 실행 파일을 사용해야 합니다')
    if manifests['before']['assets'] != manifests['after']['assets']:
        raise ValueError('전후 서버 입력 데이터 hash 불일치')
    for name, value in manifests['after']['hashes'].items():
        if sha(ROOT / name) != value:
            raise ValueError('후속 snapshot 이후 소스 변경: ' + name)
    tool_paths = [*sorted((ROOT / 'tools/server_lab').glob('*.py')), *sorted((ROOT / 'tools/server_lab/scenarios').glob('*.json')), Path(__file__)]
    decoder = ROOT / 'artifacts/bin/Release/ServerLabDecoder/ServerLabDecoder.dll'
    if decoder.exists():
        tool_paths.append(decoder)
    tool_paths.extend((ROOT / 'tools/server_lab/native').glob('*.*'))
    tool_hashes = {str(p.relative_to(ROOT)): sha(p) for p in tool_paths}
    for p in tool_paths:
        dest = args.output / 'tool-snapshot' / p.relative_to(ROOT)
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(p, dest)
    write(args.output / 'metadata.json', {'arguments': vars(args) | {'before': str(args.before), 'after': str(args.after), 'output': str(args.output)},
          'manifests': manifests, 'tool_hashes': tool_hashes, 'python': sys.version, 'platform': platform.platform(),
          'logical_processors': os.cpu_count(), 'conditions': 'Release LOCAL_TEST DB off; workers=4; 5s warmup/20s measure/250ms inputs; headless; restart every run'})
    env_names = ('WOD_LOBBY_WORKERS', 'WOD_LOBBY_CHANNELS', 'WOD_LOBBY_CHANNEL_CAPACITY', 'WOD_LAB_HEADLESS', 'WOD_TICK_PROFILE')
    previous = {key: os.environ.get(key) for key in env_names}
    records, stop_reason = [], None
    try:
        os.environ.update(WOD_LOBBY_WORKERS='4', WOD_LAB_HEADLESS='1', WOD_TICK_PROFILE='1' if args.profile else '0')
        for distribution in args.distributions:
            channels, capacity = map(int, distribution.split('x'))
            clients = channels * capacity
            os.environ.update(WOD_LOBBY_CHANNELS=str(channels), WOD_LOBBY_CHANNEL_CAPACITY=str(capacity))
            for repeat in range(1, args.repeats + 1):
                stages = ('after',) if args.after_only else (('before', 'after') if repeat % 2 else ('after', 'before'))
                for stage in stages:
                    ensure_stopped()
                    folder = args.before if stage == 'before' else args.after
                    for name, path in EXECUTABLES.items():
                        if sha(folder / name) != manifests[stage]['executables'][name]:
                            raise ValueError('측정용 실행 파일 hash 변경')
                        shutil.copy2(folder / name, path)
                    output = args.output / f'{distribution}-{repeat:02d}-{stage}'
                    print('START', output.name, flush=True)
                    metrics_enabled = not args.disable_metrics and not (args.metrics_comparison and stage == 'before')
                    row = one_run(output, 'perf-lobby-load' if metrics_enabled else 'perf-lobby', clients, repeat, metrics_enabled)
                    row.update(stage=stage, distribution=distribution, repeat=repeat)
                    if row.get('run_id'):
                        result = json.loads((output / 'lab/runs' / (row['run_id'] + '.json')).read_text(encoding='utf-8'))
                        population = dict(collections.Counter(p.get('lobby_channel') for p in result['peers']))
                        row['native_move_decoder'] = all(p.get('native_move_decoder', False) for p in result['peers'])
                        row['channel_population'] = population
                        row['population_ok'] = population == {index: capacity for index in range(channels)}
                        if not row['population_ok']:
                            row.update(ok=False, population_error=True)
                        row['nearby_stop_checks'] = sum(p.get('nearby_stop_checks', 0) for p in result['peers'])
                        row['expected_nearby_checks'] = expected_nearby_checks(result['peers']) if metrics_enabled and result['status'] == 'passed' else None
                        row['settlement'] = result.get('settlement')
                        phases = {p['phase']: p['timestamp_ms'] for p in result['phases']}
                        rows = [r for s in result['samples'] if phases.get('measure', 0) <= s['timestamp_ms'] <= phases.get('verify', 0) for r in s['servers'] if r['role'] == 'LobbyServer']
                        if rows and metrics_enabled:
                            first, last = rows[0], rows[-1]
                            row['owner_violations'] = last['admission']['dispatcher']['owner_violations']
                            row['max_parallel'] = last['admission']['dispatcher']['max_parallel']
                            if last['admission']['logic_workers'] != 4 or last['admission']['channel_capacity'] != capacity or last['admission']['dispatcher']['channel_count'] != channels:
                                row.update(ok=False, settings_error=True)
                            row['network_delta'] = {key: last['send_queue'].get(key, 0) - first['send_queue'].get(key, 0)
                                                    for key in ('submissions', 'submit_locks', 'coalesced') if key in first['send_queue'] and key in last['send_queue']}
                            if 'visibility' in first.get('admission', {}) and 'visibility' in last.get('admission', {}):
                                row['visibility_delta'] = {key: last['admission']['visibility'][key] - first['admission']['visibility'][key]
                                                           for key in ('batches', 'players', 'cell_queries', 'candidates', 'pair_checks')}
                            row['io_errors_last_sample'] = last['io_errors']
                            row['profile_delta'] = {key: {field: last['tick_profile']['stages'][key][field] - first['tick_profile']['stages'][key][field]
                                                         for field in ('calls', 'wall_ns', 'cycles', 'work')} for key in first['tick_profile']['stages']}
                            if row['owner_violations'] or not row.get('settlement') or row['settlement']['status'] != 'passed':
                                row['ok'] = False
                            if row['nearby_stop_checks'] != row['expected_nearby_checks']:
                                row.update(ok=False, nearby_population_error=True)
                    final_path = output / 'lab/metrics/LobbyServer.json'
                    if final_path.exists():
                        final = json.loads(final_path.read_text(encoding='utf-8'))
                        row['final_core'] = {key: final[key] for key in ('io_errors', 'pending_io', 'sockets', 'leased', 'jobs_failed', 'stopped')}
                    lag = row.get('generator_lag_ms') or {}
                    row['generator_limit'] = (lag.get('p99') is not None and lag['p99'] > 250) or (row.get('observer_cpu_core_percent') is not None and row['observer_cpu_core_percent'] >= 90)
                    if args.latency_gates:
                        row['latency_gate'] = latency_gate(row)
                    records.append(row)
                    write(output / 'report.json', row)
                    for name, expected in manifests['after']['hashes'].items():
                        if sha(ROOT / name) != expected:
                            raise RuntimeError('측정 중 소스 변경: ' + name)
                    if any(sha(ROOT / name) != expected for name, expected in tool_hashes.items()):
                        raise RuntimeError('측정 중 도구 변경')
                    write(args.output / 'summary.json', {'runs': records, 'stop_reason': stop_reason})
                    print(json.dumps({key: row.get(key) for key in ('stage', 'distribution', 'repeat', 'ok', 'error', 'generator_limit', 'nearby_stop_checks')}), flush=True)
                    if not row['ok'] or row['generator_limit'] or (args.latency_gates and not row['latency_gate']['passed']):
                        stop_reason = ('functional-or-shutdown-failure' if not row['ok'] else
                                       'generator-limit' if row['generator_limit'] else 'latency-limit')
                        break
                if stop_reason or any(not row['ok'] for row in records[-2:]):
                    stop_reason = stop_reason or 'functional-or-shutdown-failure'
                    break
            if stop_reason:
                break
    finally:
        ensure_stopped()
        for name, path in EXECUTABLES.items():
            shutil.copy2(args.after / name, path)
        for key, value in previous.items():
            if value is None:
                os.environ.pop(key, None)
            else:
                os.environ[key] = value
        write(args.output / 'summary.json', {'runs': records, 'stop_reason': stop_reason})
    return 1 if stop_reason else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_subparsers(dest='mode', required=True)
    grab = modes.add_parser('capture')
    grab.add_argument('--stage', choices=['before', 'after'], required=True)
    grab.add_argument('--output', type=Path, required=True)
    run = modes.add_parser('compare')
    for name in ('before', 'after', 'output'):
        run.add_argument('--' + name, type=Path, required=True)
    run.add_argument('--distributions', nargs='+', default=['4x32', '4x64', '1x128'])
    run.add_argument('--repeats', type=int, default=5)
    run.add_argument('--profile', action='store_true')
    run.add_argument('--disable-metrics', action='store_true')
    run.add_argument('--after-only', action='store_true', help='확정 버전의 채널 확장 측정; 전후 비교와 구분')
    run.add_argument('--metrics-comparison', action='store_true', help='같은 EXE의 before 계측 OFF / after ON; 입력은 동일하고 종료 검사는 구분')
    run.add_argument('--latency-gates', action='store_true', help='기존 입력/이동/송신 p99 기준 미달·누락 시 반복과 증원 중단')
    args = parser.parse_args()
    args.output = args.output.resolve()
    if args.mode == 'capture':
        capture(args.output, args.stage)
        return 0
    args.before, args.after = args.before.resolve(), args.after.resolve()
    if args.metrics_comparison and (args.disable_metrics or args.after_only):
        parser.error('metrics-comparison은 disable-metrics/after-only와 함께 사용할 수 없습니다')
    if args.latency_gates and (args.disable_metrics or args.metrics_comparison):
        parser.error('latency-gates에는 모든 실행의 계측이 필요합니다')
    if not 1 <= args.repeats <= 20 or any(len(d.split('x')) != 2 or not all(n.isdigit() and 1 <= int(n) <= 3000 for n in d.split('x')) or int(d.split('x')[0]) * int(d.split('x')[1]) > 3000 for d in args.distributions):
        parser.error('repeats=1..20, 분포는 채널x정원이며 합계<=3000')
    return compare(args)


if __name__ == '__main__':
    raise SystemExit(main())
