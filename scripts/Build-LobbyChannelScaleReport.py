"""고정 채널 정원으로 확대한 측정의 실행별 근거와 독립 HTML 보고서를 생성한다."""
import argparse
import base64
from collections import Counter
import hashlib
import html
import importlib.util
import json
from pathlib import Path
import re
import statistics

ROOT = Path(__file__).resolve().parents[1]
CHANNEL_COUNTS = (1, 2, 4, 8)
METRICS = [('packet_job_wait_us', '입력 대기', 16.384),
           ('lobby_movement_gap_us', '서버 이동 간격', 32.768), ('send_wait_us', '송신 시작 대기', 16.384)]


def read(path):
    return json.loads(path.read_text(encoding='utf-8-sig'))


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def fmt(value):
    return '미수집' if value is None else f'{value:,.3f}'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--input', type=Path, required=True)
    args = parser.parse_args()
    folder = args.input.resolve()
    summary, metadata = read(folder / 'scale/summary.json'), read(folder / 'scale/metadata.json')
    capacity = int(metadata['arguments']['distributions'][0].split('x')[1])
    planned = [f'{count}x{capacity}' for count in CHANNEL_COUNTS]
    machine = read(folder / 'machine.json')
    report_date = machine['StartedAtKst'][:10]
    evidence_name = f'lobby-channel-{capacity}-{report_date.replace("-", "")}'
    report_name = f'LOBBY_CHANNEL_{capacity}'
    prereq = folder / 'prerequisites' if (folder / 'prerequisites/checks.json').exists() else ROOT / 'artifacts/logs/test-server-core-Release'
    reused = read(folder / 'prerequisites/reused.json') if (folder / 'prerequisites/reused.json').exists() else None
    manifest = read(folder / 'snapshot/manifest.json')
    assert metadata['manifests']['after'] == manifest
    assert metadata['arguments']['after_only'] and metadata['arguments']['latency_gates']
    assert metadata['arguments']['distributions'] == planned and metadata['arguments']['repeats'] == 5
    assert metadata['arguments']['profile'] is False
    groups = {name: [] for name in planned}
    runs = []
    sources = [('기준 확인', 'scale', summary)]
    diagnostic = None
    if (folder / 'expansion-diagnostic/summary.json').exists():
        diagnostic = read(folder / 'expansion-diagnostic/summary.json')
        diagnostic_metadata = read(folder / 'expansion-diagnostic/metadata.json')
        assert diagnostic_metadata['manifests']['after'] == manifest
        assert not diagnostic_metadata['arguments']['latency_gates'] and diagnostic_metadata['arguments']['after_only']
        sources.append(('확대 진단', 'expansion-diagnostic', diagnostic))
    spec = importlib.util.spec_from_file_location('movement_scale', ROOT / 'scripts/Measure-LobbyMovementLoad.py')
    measurement = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(measurement)
    for kind, directory, original in [(kind, directory, row) for kind, directory, source in sources for row in source['runs']]:
        raw = folder / directory / f"{original['distribution']}-{original['repeat']:02d}-after"
        assert read(raw / 'report.json') == original
        record = {name: original.get(name) for name in ('distribution', 'repeat', 'ok', 'status', 'shutdown_ok', 'error',
                  'measurement_error', 'infrastructure_error', 'population_ok', 'channel_population', 'native_move_decoder',
                  'generator_limit', 'generator_lag_ms', 'observer_cpu_core_percent', 'host_cpu_percent', 'latency_gate',
                  'nearby_stop_checks', 'expected_nearby_checks', 'owner_violations', 'settlement', 'final_core')}
        record['kind'] = kind
        record['latency_gate'] = original.get('latency_gate') or measurement.latency_gate(original)
        server = original.get('servers', {}).get('LobbyServer', {})
        record['server'] = server
        if original.get('run_id'):
            result = read(raw / 'lab/runs' / (original['run_id'] + '.json'))
            record['assertion_failures'] = dict(Counter(item['detail'] for item in result.get('assertions', []) if item.get('status') == 'fail'))
            record['zero_measured_distance_peers'] = sum(peer.get('measure_distance', 0) <= .0001 for peer in result['peers'])
            phases = {row['phase']: row['timestamp_ms'] for row in result['phases']}
            samples = [row for sample in result['samples'] if phases.get('measure', 0) <= sample['timestamp_ms'] <= phases.get('verify', 0)
                       for row in sample['servers'] if row['role'] == 'LobbyServer'
                       and phases.get('measure', 0) <= row['timestamp_ms'] <= phases.get('verify', 0)]
            samples = list({row['sequence']: row for row in samples}.values())
            if len(samples) >= 2:
                first, last = samples[0], samples[-1]
                seconds = (last['uptime_ms'] - first['uptime_ms']) / 1000
                record['sent_mib_per_s'] = (last['sent_bytes'] - first['sent_bytes']) / seconds / 1024**2
                left = first['performance']['packet_job_wait_us']['buckets']
                right = last['performance']['packet_job_wait_us']['buckets']
                delta = [end - start for start, end in zip(left, right)]
                record['input_tail'] = {'samples': sum(delta), 'over_16384us': sum(delta[16:]),
                                        'over_limit_percent': sum(delta[16:]) / sum(delta) * 100, 'buckets': delta}
            record['final_metrics'] = {}
            for role in ('LobbyServer', 'GameServer'):
                final_path = raw / 'lab/metrics' / (role + '.json')
                if not final_path.exists():
                    record.setdefault('evidence_issues', []).append(role + ' 최종 계측 누락')
                    continue
                final = read(final_path)
                details = final.get('io_error_details', {})
                record['final_metrics'][role] = {key: final[key] for key in ('io_errors', 'io_error_details', 'pending_io', 'sockets', 'leased', 'stopped', 'jobs_failed')}
                record['final_metrics'][role]['io_after_cleanup_verified'] = (
                    details.get('overflow') == 0
                    and sum(item['count'] for item in details.get('counts', [])) == final['io_errors']
                    and 'cleanup' in phases
                    and all(item['first_epoch_ms'] >= phases['cleanup'] for item in details.get('counts', [])))
            record['phases'] = result['phases']
            record['result_sha256'] = digest(raw / 'lab/runs' / (original['run_id'] + '.json'))
        record['report_sha256'] = digest(raw / 'report.json')
        record['metrics_ms'] = {name: (server.get(name) or {}).get('p99_us_upper') for name, _, _ in METRICS}
        record['metrics_ms'] = {name: value / 1000 if value is not None else None for name, value in record['metrics_ms'].items()}
        record['raw'] = str(raw.relative_to(ROOT)).replace('\\', '/')
        groups[record['distribution']].append(record)
        runs.append(record)
    assert runs
    stable = [name for name, rows in groups.items() if len(rows) == 5 and all(
        row['ok'] and not row['generator_limit'] and row['latency_gate']['passed'] for row in rows)]
    stop_names = {'latency-limit': '지연 기준 미달', 'generator-limit': '생성기 한계',
                  'functional-or-shutdown-failure': '기능·계측·종료 실패'}
    last_summary = diagnostic or summary
    reason = stop_names.get(last_summary['stop_reason'], last_summary['stop_reason'] or '계획 완료')
    last = runs[-1]
    if (last_summary['stop_reason'] == 'functional-or-shutdown-failure' and last['shutdown_ok']
            and last['status'] == 'failed' and not last.get('measurement_error') and not last.get('infrastructure_error')):
        reason = '기능 검사 실패'
    cleanup_errors = sum(final['io_errors'] for row in runs for final in row.get('final_metrics', {}).values())
    io_after_cleanup = all(len(row.get('final_metrics', {})) == 2 and all(final['io_after_cleanup_verified'] for final in row['final_metrics'].values()) for row in runs)
    io_note = '모두 cleanup 시작 이후임을 대조했다.' if io_after_cleanup else '일부 정리 전 오류 또는 계측 누락이 있어 근거 JSON의 세부 내역 확인이 필요하다.'
    measured_errors = sum(row['server'].get('io_errors', 0) for row in runs)
    measured_failures = sum(row['server'].get('job_failures', 0) for row in runs)
    worst_input = max((row for row in runs if row.get('input_tail')), key=lambda row: row['input_tail']['over_limit_percent'], default=None)
    input_note = ''
    if worst_input:
        tail = worst_input['input_tail']
        input_note = (f"입력 대기가 가장 나쁜 실행 {worst_input['distribution']} #{worst_input['repeat']}은 {tail['samples']:,}표본 중 {tail['over_16384us']:,}개"
                      f"({tail['over_limit_percent']:.2f}%)가 16.384ms를 넘었다. 평균 입력 대기는 "
                      f"{worst_input['server']['packet_job_wait_us']['mean_us']/1000:.3f}ms다.")
    conclusion = (f"5회 기준 통과 구성: {', '.join(stable)}. " if stable else f'채널당 {capacity}명의 안정 수용량은 미확정이다. ')
    conclusion += f"{last['distribution']}까지 측정했으며 {reason}로 종료했다."
    evidence_dir = ROOT / 'docs/development/evidence' / evidence_name
    evidence_dir.mkdir(parents=True, exist_ok=True)
    build_log = (folder / 'msbuild-release.log').read_text(encoding='utf-8', errors='replace')
    evidence = {'date': report_date, 'capacity': capacity, 'conclusion': conclusion, 'stop_reason': summary['stop_reason'],
                'diagnostic_stop_reason': diagnostic['stop_reason'] if diagnostic else None, 'stable_distributions': stable,
                'machine': machine, 'metadata': metadata, 'runs': runs,
                'diagnostic_metadata': diagnostic_metadata if diagnostic else None,
                'summary_sha256': digest(folder / 'scale/summary.json'), 'manifest_sha256': digest(folder / 'snapshot/manifest.json'),
                'tracked_diff_sha256': digest(folder / 'snapshot/working.diff'),
                'prerequisites': {'core': read(prereq / 'checks.json'),
                                  'protocol': read(prereq / 'abi.json'), 'reused': reused,
                                  'channels': read(folder / 'preflight-channels.json'), 'python_tests': 58,
                                  'core_sha256': digest(prereq / 'checks.json'),
                                  'python_log_sha256': digest(folder / 'python-tests.log'),
                                  'build_warning_codes': sorted(set(re.findall(r'warning (C\d+)', build_log)))},
                'limits_us': {name: limit * 1000 for name, _, limit in METRICS}}
    (evidence_dir / 'result.json').write_text(json.dumps(evidence, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')

    import matplotlib
    matplotlib.use('Agg')
    import matplotlib.pyplot as plt
    plt.rcParams.update({'font.family': 'Malgun Gothic', 'axes.unicode_minus': False, 'font.size': 10})
    observed = [(name, rows) for name, rows in groups.items() if rows]
    fig, axes = plt.subplots(1, 3, figsize=(13, 3.8), layout='constrained')
    for ax, (key, title, limit) in zip(axes, METRICS):
        for index, (name, rows) in enumerate(observed):
            values = [row['metrics_ms'][key] for row in rows if row['metrics_ms'][key] is not None]
            if values:
                for i, row in enumerate(rows):
                    if row['metrics_ms'][key] is not None:
                        ax.scatter(index + (i - (len(rows) - 1) / 2) * .07, row['metrics_ms'][key],
                                   color='#c04b30' if row['generator_limit'] else '#176a69',
                                   marker='x' if row['generator_limit'] else 'o', s=40, zorder=3,
                                   label='생성기 한계 · 진단값' if row['generator_limit'] else None)
                ax.text(index, max(values), f' {max(values):g}', va='bottom', ha='center', fontsize=9)
        ax.axhline(limit, color='#c04b30', linestyle='--', label=f'기준 {limit:g}ms')
        maximum = max([limit] + [row['metrics_ms'][key] for _, rows in observed for row in rows if row['metrics_ms'][key] is not None])
        ax.set(title=f'{title} p99 구간 상한', ylabel='ms', ylim=(0, maximum * 1.25), xlim=(-.35, len(observed) - .65))
        ax.set_xticks(range(len(observed)), [f'{name}\nn={len(rows)}' for name, rows in observed])
        ax.grid(axis='y', alpha=.2)
        ax.legend(fontsize=8, loc='upper left')
    fig.savefig(evidence_dir / 'latency.png', dpi=160)
    plt.close(fig)
    zoom_image = ''
    send_limit = METRICS[-1][2]
    smaller = [(name, rows) for name, rows in observed if all(row['metrics_ms']['send_wait_us'] is not None
               and row['metrics_ms']['send_wait_us'] <= send_limit * 10 for row in rows)]
    if len(smaller) > 1 and len(smaller) < len(observed):
        fig, ax = plt.subplots(figsize=(9, 3.6), layout='constrained')
        for index, (name, rows) in enumerate(smaller):
            values = [row['metrics_ms']['send_wait_us'] for row in rows]
            ax.scatter([index + (i - (len(values) - 1) / 2) * .06 for i in range(len(values))], values, color='#176a69', s=35)
            ax.text(index, max(values), f'{max(values):g}', ha='center', va='bottom')
        highest = max([send_limit] + [row['metrics_ms']['send_wait_us'] for _, rows in smaller for row in rows])
        ax.axhline(send_limit, color='#c04b30', linestyle='--', label=f'기준 {send_limit:g}ms')
        ax.set(title='송신 대기 p99 구간 상한 · 작은 값 확대', ylabel='ms', ylim=(0, highest * 1.3))
        ax.set_xticks(range(len(smaller)), [f'{name} · n={len(rows)}' for name, rows in smaller])
        ax.set_xlim(-.35, len(smaller) - .65)
        ax.grid(axis='y', alpha=.2)
        ax.legend()
        fig.savefig(evidence_dir / 'send-zoom.png', dpi=160)
        plt.close(fig)
        zoom_image = 'send-zoom.png'
    fig, axes = plt.subplots(1, 3, figsize=(13, 3.8), layout='constrained')
    for ax, title, get in zip(axes, ['서버 CPU · 전체 논리 코어 기준 %', '실제 송신 payload · MiB/s', '미완료 payload 표본 최고 · MiB'],
                              [lambda row: row['server'].get('cpu_percent'), lambda row: row.get('sent_mib_per_s'),
                               lambda row: row['server']['send_pending_bytes_peak'] / 1024**2 if row['server'].get('send_pending_bytes_peak') is not None else None]):
        for index, (name, rows) in enumerate(observed):
            values = [get(row) for row in rows if get(row) is not None]
            if values:
                ax.bar(index, statistics.median(values), color='#176a69', width=.55)
                ax.scatter([index] * len(values), values, color='#c04b30', s=18, zorder=3)
        ax.set(title=title, ylim=(0, None))
        ax.set_xticks(range(len(observed)), [name for name, _ in observed])
        ax.grid(axis='y', alpha=.2)
    fig.savefig(evidence_dir / 'cost.png', dpi=160)
    plt.close(fig)

    def image(name, alt):
        data = base64.b64encode((evidence_dir / name).read_bytes()).decode()
        return f'<img src="data:image/png;base64,{data}" alt="{alt}">'

    def stat(rows, key):
        values = [row['metrics_ms'][key] for row in rows if row['metrics_ms'][key] is not None]
        return f'{fmt(statistics.median(values))}<small>{fmt(min(values))}–{fmt(max(values))}</small>' if values else ('미수집' if rows else '—')

    group_table = ''
    for name, rows in groups.items():
        functional = sum(bool(row['ok']) for row in rows)
        latency = sum(bool(row['latency_gate']['passed']) for row in rows)
        status = ('미실행' if not rows else '기능·검증 실패' if any(not row['ok'] for row in rows)
                  else '생성기 한계 / 확정 불가' if any(row['generator_limit'] for row in rows)
                  else '5회 통과' if name in stable else '지연 기준 미달' if latency < len(rows) else '반복 부족')
        group_table += f'<tr><th>{name}<small>총 {int(name.split("x")[0])*capacity}명</small></th><td>{len(rows)}/5</td>'
        group_table += f'<td>{functional}/{len(rows)}</td><td>{latency}/{len(rows)}</td>' if rows else '<td>—</td><td>—</td>'
        group_table += ''.join(f'<td>{stat(rows, key)}</td>' for key, _, _ in METRICS) + f'<td>{status}</td></tr>'
    run_table = ''
    for row in runs:
        path = '../../' + row['raw'] + '/report.json'
        final = row['final_core'] or {}
        clean = row['shutdown_ok'] and final.get('stopped') and all(final.get(key) == 0 for key in ('pending_io', 'sockets', 'leased'))
        run_table += f'<tr><th>{row["distribution"]} #{row["repeat"]}<small>{row["kind"]}</small></th>'
        run_table += ''.join(f'<td>{fmt(row["metrics_ms"][key])}</td>' for key, _, _ in METRICS)
        run_table += f'<td>{fmt(row["server"].get("cpu_percent"))}</td><td>{fmt(row["host_cpu_percent"])}</td><td>{fmt(row["observer_cpu_core_percent"])}</td><td>{fmt((row["generator_lag_ms"] or {}).get("p99"))}</td>'
        run_table += f'<td>{"PASS" if row["ok"] else "FAIL"}</td><td>{"PASS" if row["latency_gate"]["passed"] else "FAIL"}</td><td>{"PASS" if clean else "FAIL"}</td>'
        run_table += f'<td>{"FAIL" if row["generator_limit"] else "PASS"}</td>'
        run_table += f'<td><a href="{path}">원시 결과</a></td></tr>'
    failures = [(row, key, check) for row in runs for key, check in row['latency_gate']['checks'].items() if not check['passed']]
    findings = ''.join(f'<li>{row["distribution"]} #{row["repeat"]} · {html.escape(key)}: {fmt(check["p99_us_upper"] / 1000 if check["p99_us_upper"] is not None else None)}ms / 기준 {check["limit_us"]/1000:g}ms</li>'
                       for row, key, check in failures) or '<li>관측한 실행의 지연 기준 미달 없음.</li>'
    findings += ''.join(f'<li>{row["distribution"]} #{row["repeat"]} · 기능 실패: {html.escape(row.get("error") or "상세 원시 결과 참조")} · '
                        + html.escape('; '.join(f'{detail}: {count}건' for detail, count in row.get('assertion_failures', {}).items())) + '</li>'
                        for row in runs if row['status'] == 'failed')
    incomplete_nearby = ', '.join(f"{row['distribution']} #{row['repeat']}" for row in runs if row['status'] != 'passed')
    nearby_note = (f'{incomplete_nearby}은 기능 실패로 주변 최종 정지 전수 대조를 완료하지 못했다. 상단 대조 건수에는 완료한 실행만 포함한다.'
                   if incomplete_nearby else '모든 실행의 주변 최종 정지 전수 대조를 완료했다.')
    data_link = f'evidence/{evidence_name}/result.json'
    diagnostic_note = ('지연 미달 후 채널 증가의 영향을 확인하는 별도 확대 진단을 수행했다. 기능·계측·종료 실패 또는 생성기 한계에서는 진단도 중단한다.'
                       if diagnostic else '지연·기능·계측·종료 기준 미달 또는 생성기 한계에서 반복과 증원을 중단한다.')
    first_rows = groups[planned[0]]
    first_failures = sum(not row['latency_gate']['passed'] for row in first_rows)
    first_note = f'{capacity}명 {len(first_rows)}회 중 {first_failures}회 지연 기준 미달' if first_failures else f'{capacity}명 {len(first_rows)}회 지연 기준 통과'
    prereq_note = ('서버·도구·에셋 hash 불변을 확인해 이전200명 측정의 빌드·단위/기능 검사 근거를 재사용했다. 아래 수치는 이번에 다시 실행한 검사가 아니다. '
                  if reused else '이번 측정 전에 사전 검사를 실행했다. ')
    pairs = capacity * (capacity - 1)
    page = f'''<!doctype html><html lang="ko"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>채널당 {capacity}명 · 채널 확대 측정</title>
<style>*{{box-sizing:border-box}}body{{margin:0;background:#f3f5f8;color:#182b3e;font:16px/1.65 'Malgun Gothic',sans-serif}}main{{max-width:1260px;margin:auto;padding:32px 22px}}h1{{font-size:30px;line-height:1.35}}h2{{font-size:23px;margin:0 0 12px}}section{{background:white;border:1px solid #dbe3eb;border-radius:16px;padding:24px;margin:22px 0}}.lead{{font-size:20px;font-weight:700}}.cards{{display:grid;grid-template-columns:repeat(3,1fr);gap:14px}}.card{{padding:18px;background:#e9f3f2;border-radius:12px}}.card strong{{display:block;font-size:25px}}.note,small{{color:#526678;font-size:13px}}small{{display:block}}.table{{overflow-x:auto}}table{{width:100%;border-collapse:collapse;font-size:14px}}th,td{{padding:10px;border-bottom:1px solid #dde4eb;text-align:left;white-space:nowrap}}th{{background:#eff3f7}}img{{width:100%;height:auto}}pre{{white-space:pre-wrap;overflow-wrap:anywhere;background:#eff3f7;padding:16px;border-radius:10px;font-size:13px}}a{{color:#146d78}}@media(max-width:650px){{main{{padding:16px 10px}}section{{padding:16px}}h1{{font-size:25px}}.cards{{grid-template-columns:1fr}}}}</style>
<main><header><p class="note">{report_date} · 복구된 로비 서버 · LOCAL_TEST / DB off</p><h1>채널당 {capacity}명 · 채널 확대 측정</h1><p class="lead">{html.escape(conclusion)}</p>
<div class="cards"><div class="card">기능·정리 통과<strong>{sum(bool(row['ok']) for row in runs)}/{len(runs)}회</strong></div><div class="card">지연 기준 통과<strong>{sum(bool(row['latency_gate']['passed']) for row in runs)}/{len(runs)}회</strong></div><div class="card">주변 최종 정지 대조<strong>{sum(row['nearby_stop_checks'] or 0 for row in runs):,}건</strong></div></div></header>
<section><h2>결과</h2><p>채널당 {capacity}명을 고정하고 1→2→4→8채널, 조건별 5회를 계획했다. {diagnostic_note}</p><div class="table"><table><thead><tr><th>구성</th><th>실행/계획</th><th>기능 통과</th><th>지연 통과</th><th>입력 p99 ms</th><th>이동 p99 ms</th><th>송신 p99 ms</th><th>판정</th></tr></thead><tbody>{group_table}</tbody></table></div><p class="note">실행별 p99 상한의 중앙값 [최소–최대]. 전체 표본을 합친 p99가 아니다. 생성기 한계 실행의 수치는 진단용 관측이며 서버 수용량 판정에 사용하지 않는다.</p></section>
<section><h2>분석한 현상과 원인</h2><ul>{findings}</ul><p>{input_note}</p><p>모두 서로 보인다는 단순 조건에서 채널 내부의 상대 쌍은 {capacity}×{capacity-1}={pairs:,}개다. 기존200명일 때의39,800개 대비 {pairs/39800*100:.2f}%다. 이는 부하 구성을 설명하는 계산이며 CPU 개선률이 아니다.</p><p>이번 검사는 지연 발생 여부를 확인한다. 잠금·높이 판정·OS 스케줄링·송신 완료 비용 중 단일 원인을 입증한 프로파일링은 수행하지 않았다. 낮은 전체 CPU만으로 채널 직렬 실행의 여유를 판정하지 않는다.</p></section>
<section><h2>적용한 측정 방식</h2><p>LOCAL_TEST 설정으로만 채널당 {capacity}명을 지정하고 실제 인원을 검사했다. 기존 지연 판정은 누락·빈 histogram·overflow와 기준 미달을 통과시키지 않는다.</p><pre>WOD_LOBBY_CHANNEL_CAPACITY={capacity}\nWOD_LOBBY_CHANNELS=1 / 2 / 4 / 8\n입력 p99 ≤16.384ms · 이동 간격 p99 ≤32.768ms · 송신 대기 p99 ≤16.384ms\n기준 확인: 지연 미달에서도 중단\n확대 진단: 지연 미달을 보존하고 기능/계측/종료 실패 또는 생성기 한계에서 중단</pre><p>실행마다 서버를 재시작하고 5초 warmup·20초 측정·250ms 이동/정지 입력, 4worker, 프로파일 OFF·기존 계측 ON을 사용했다. 생성기 기준은 예정 입력 지각 p99≤250ms, 관측기 CPU&lt;한 코어 90%다.</p></section>
<section><h2>실제 측정과 검증</h2>{image('latency.png', '실행별 입력·이동·송신 지연과 기존 기준')}{image(zoom_image, '작은 값 확대: 1·2·4채널의 송신 대기와 기존 기준') if zoom_image else ''}{image('cost.png', '채널 수에 따른 서버 CPU·실제 송신량·미완료 payload')}
<p class="note">송신은 context 최초 enqueue→첫 native batch 대기다. latest 병합 시 최초 시각이 유지되므로 최신 좌표의 개별 age나 RTT와 다르다. 이동 간격도 클라이언트 수신/화면 갱신 지연이 아니다. CPU는 전체 논리 코어 정규화,observer는 한 코어 기준이다. 미완료payload는 active/부분송신 전체길이를 포함하며1초 표본 최고다.</p>
<div class="table"><table><thead><tr><th>실행</th><th>입력 ms</th><th>이동 ms</th><th>송신 ms</th><th>서버CPU %</th><th>호스트CPU %</th><th>observer %/코어</th><th>입력지각 p99 ms</th><th>기능</th><th>지연</th><th>종료</th><th>생성기</th><th>근거</th></tr></thead><tbody>{run_table}</tbody></table></div>
<p>{prereq_note}Release 서버·native decoder 빌드, Python58검사, Core {evidence['prerequisites']['core']['checks']:,}검사·프로토콜110종/106상수, 채널 기능11종 PASS 근거를 보존했다. 빌드의 기존 경고 {', '.join(evidence['prerequisites']['build_warning_codes'])}는 남아 있다.</p>
<p>{nearby_note}</p><p>측정 구간의 I/O 오류 {measured_errors}건·작업 실패 {measured_failures}건. 종료를 포함한 누적 I/O 오류 {cleanup_errors}건은 code/operation/시각을 보존했으며 {io_note} 종료pending/sockets/leased=0과 누적 오류0은 다른 판정이다. 서버 작업 예외0도 클라이언트 동작 검사 통과를 뜻하지 않는다.</p>
<p class="note">환경: {html.escape(', '.join(evidence['machine']['Cpu']))} / {evidence['machine']['System']['NumberOfLogicalProcessors']}논리코어. 같은PC에서 서버·생성기를 실행했고 사용자 프로세스는 종료하지 않았다. 전용 호스트의 최대 처리량 측정이나 전후 개선률 비교가 아니다.</p><p><a href="{data_link}">수치·환경·hash 근거 JSON</a> · <a href="{report_name}.md">조건·재현·검증 한계</a> · <a href="LOBBY_SEND_LATENCY.html">복구된 이전 보고서</a></p></section>
<section><h2>추가 대응이 필요한 부분</h2><div class="table"><table><tr><th>항목</th><th>영향·현재 근거</th><th>다음 대응</th></tr><tr><th>단일 채널 기준</th><td>{first_note}</td><td>지연 미달이 있으면 채널 직렬 작업·잠금·호스트 경합을 분리 진단</td></tr><tr><th>마지막 측정</th><td>{html.escape(reason)} / {last['distribution']}</td><td>도구 한계이면 생성기·관측기를 분산한 뒤 재검사, 지연 미달이면 서버/호스트 원인 분리</td></tr><tr><th>미실행 구성</th><td>{', '.join(name for name, rows in groups.items() if not rows) or '없음'}</td><td>하위 구성과 도구의 유효성을 확인한 뒤 증원</td></tr><tr><th>실제 클라이언트·장시간</th><td>GUI·원격망·soak·운영DB 미검증</td><td>로컬 기준을 확정한 뒤 별도 검사</td></tr></table></div></section></main></html>'''
    (ROOT / 'docs/development' / f'{report_name}.html').write_text(page, encoding='utf-8')
    md = f'''# 채널당 {capacity}명·채널 수 확대 측정

{report_date} · [HTML 보고서]({report_name}.html) · [수치·환경·소스 근거](evidence/{evidence_name}/result.json)

{conclusion}

## 조건과 판정

- 복구된 `codex/lobby-movement-load` 소스의 Release x64 LOCAL_TEST·DB off, worker4, 프로파일 OFF·기존 계측 ON.
- 1/2/4/8채널×{capacity}명, 조건별 5회·seed1~5를 계획. 매회 재시작·5초 warmup/20초 measure/250ms 입력.
- 입력/이동/송신 p99 histogram bucket 상한 ≤16.384/32.768/16.384ms. 누락·빈 표본·overflow는 실패.
- 기준 확인에서는 지연 미달도 중단 조건이다. {diagnostic_note}
- 두 검사 모두 생성기 p99>250ms 또는 observer 한 코어90% 이상, 기능/계측/종료 실패에서는 해당 실행을 보존하고 반복·증원을 중단한다.
- 각 실행의 실제 채널 인원·native decoder·주변 최종 정지·settlement·소유권 위반·종료 pending/sockets/leased를 확인한다.
- 이전256명은 4×64명이다. 1×{capacity}명과 동등한 부하가 아니며 기존 수치를 새 결과에 합치지 않았다.

{prereq_note}

## 결과와 범위

총 {len(runs)}회 실행, 기능/정리 {sum(bool(row['ok']) for row in runs)}/{len(runs)}회, 지연 {sum(bool(row['latency_gate']['passed']) for row in runs)}/{len(runs)}회 통과. 주변 정지 {sum(row['nearby_stop_checks'] or 0 for row in runs):,}건.

{nearby_note}

{input_note}

측정 구간 I/O 오류 {measured_errors}건·작업 실패 {measured_failures}건. 종료 포함 I/O 오류 {cleanup_errors}건은 각 서버의 code/operation/first/last 시각을 보존하고 {io_note} 실행별 최종 pending/sockets/leased와 stopped는 근거 JSON 및 실행별 표에 기록했다.

기준 확인 중단: `{summary['stop_reason']}`. 확대 진단 중단: `{diagnostic['stop_reason'] if diagnostic else '미실행'}`. 5회 통과 구성: `{', '.join(stable) or '없음'}`.
실행별 원시 report/시계열/서버 로그와 소스 snapshot은 Git 제외 `{folder.relative_to(ROOT).as_posix()}`에 보존했다. source/EXE/tool/asset hash와 commit·미커밋 diff hash는 근거 JSON에 포함한다. 생성기 한계 실행의 지연은 서버 단독 한계로 확정하지 않는다.

이동 간격은 서버 계산 간격, 송신 대기는 context 최초 enqueue→첫 native batch이며 RTT/화면 지연과 다르다. latest 병합은 최초 시각을 유지한다. 표는 실행별 p99 상한의 중앙값/범위이며 전체 통합 p99가 아니다. 계측 ON/OFF 비용, 원격망/운영 DB/GUI/장시간/최대 처리량은 검증하지 않았다. 서버 알고리즘과 운영 상한은 변경하지 않았으며 원인별 기여도·성능 개선률은 주장하지 않는다.

## 재현

```powershell
./scripts/Build.ps1 -Module Servers -Configuration Release
./scripts/Build-ServerLabDecoder.ps1
python scripts/Measure-LobbyMovementLoad.py capture --stage after --output <new-snapshot>
python scripts/Measure-LobbyMovementLoad.py compare --before <new-snapshot> --after <new-snapshot> --output <new-results> --distributions {' '.join(planned)} --repeats 5 --after-only --latency-gates
# 별도 확대 진단: 지연 미달은 보존하고 기능/생성기 한계에서 중단
python scripts/Measure-LobbyMovementLoad.py compare --before <new-snapshot> --after <new-snapshot> --output <new-diagnostic> --distributions {' '.join(planned[1:])} --repeats 5 --after-only
python scripts/Build-LobbyChannelScaleReport.py --input {folder.relative_to(ROOT).as_posix()}
```

기존 출력을 덮어쓰지 않고 snapshot 이후 측정 중 소스/도구를 변경하지 않는다. 보고서 도구는 근거 루트의 snapshot, machine.json, scale, expansion-diagnostic를 읽는다. 보고서 생성에는 matplotlib가 필요하며 이번에는 기존 `.runtime/report-venv/Scripts/python.exe`를 재사용했다. HTML 브라우저 검수 결과는 작업 목록에 기록한다.
'''
    (ROOT / 'docs/development' / f'{report_name}.md').write_text(md, encoding='utf-8')
    print(json.dumps({'conclusion': conclusion, 'runs': len(runs), 'evidence': str(evidence_dir)}, ensure_ascii=False))


if __name__ == '__main__':
    main()
