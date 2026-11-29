"""로비 이동 부하의 실제 전후 결과를 간결한 HTML·상세 Markdown으로 재생성한다."""
import argparse
import base64
from collections import defaultdict
import hashlib
import html
import io
import json
from pathlib import Path
import statistics

ROOT = Path(__file__).resolve().parents[1]


def read(path):
    return json.loads(path.read_text(encoding='utf-8-sig'))


def value(row, key):
    data = row.get('servers', {}).get('LobbyServer', {})
    if key == 'packet_p99':
        number = data.get('packet_job_wait_us', {}).get('p99_us_upper')
        return None if number is None else number / 1000
    if key == 'gap_p99':
        number = data.get('lobby_movement_gap_us', {}).get('p99_us_upper')
        return None if number is None else number / 1000
    if key == 'observer':
        return row.get('observer_cpu_core_percent')
    if key == 'coalesced_per_s':
        replaced = row.get('network_delta', {}).get('coalesced')
        return replaced / data['seconds'] if replaced is not None and data.get('seconds') else None
    if key == 'private_mib':
        number = data.get('private_bytes_peak_sampled')
        return None if number is None else number / 1024**2
    if key == 'movement_updates_per_s':
        samples = data.get('lobby_movement_gap_us', {}).get('samples')
        return samples / data['seconds'] if samples is not None and data.get('seconds') else None
    return data.get(key)


def numbers(rows, key):
    return [number for row in rows if (number := value(row, key)) is not None]


def median(rows, key):
    values = numbers(rows, key)
    return statistics.median(values) if values else None


def fmt(number, digits=2):
    return '미수집' if number is None else f'{number:,.{digits}f}'


def pair(groups, distribution, key, digits=2):
    return ' → '.join(fmt(median(groups[distribution][stage], key), digits) for stage in ('before', 'after'))


def draw(groups):
    import matplotlib
    matplotlib.use('Agg')
    import matplotlib.pyplot as plt
    from matplotlib import font_manager
    font_path = Path('C:/Windows/Fonts/malgun.ttf')
    if font_path.exists():
        font_manager.fontManager.addfont(str(font_path))
        plt.rcParams['font.family'] = font_manager.FontProperties(fname=str(font_path)).get_name()
    plt.rcParams['axes.unicode_minus'] = False
    specifications = [('cpu_percent', '서버 CPU · 낮을수록 좋음', '% / 전체 논리 코어'),
                      ('packet_p99', '패킷 대기 p99 · 낮을수록 좋음', 'ms · histogram bucket 상한'),
                      ('gap_p99', '이동 갱신 간격 p99', 'ms · histogram bucket 상한'),
                      ('send_frames_per_s', '실제 native 배치에 포함된 프레임', 'frames/s · 고정 입력 부하'),
                      ('send_queue_peak', '송신 대기 표본 최고', 'contexts · 실행별 최고 중앙값'),
                      ('observer', '더미·관측기 CPU', 'core % · 100%=한 코어')]
    figure, axes = plt.subplots(3, 2, figsize=(13.2, 10), layout='constrained')
    figure.set_facecolor('#f7fafc')
    distributions = list(groups)
    for ax, (key, title, unit) in zip(axes.flat, specifications):
        ax.set_title(title, fontsize=12, loc='left', fontweight='bold', pad=18)
        ax.set_ylabel(unit, fontsize=9)
        for offset, stage, color, label in [(-.19, 'before', '#697b90', '수정 전'), (.19, 'after', '#14857c', '수정 후')]:
            for index, distribution in enumerate(distributions):
                values = numbers(groups[distribution][stage], key)
                if not values:
                    continue
                center = statistics.median(values)
                bar = ax.bar(index + offset, center, .34, color=color, label=label if index == 0 else None)
                ax.errorbar(index + offset, center, yerr=[[center - min(values)], [max(values) - center]], fmt='none', color='#334155', capsize=3, linewidth=1)
                ax.bar_label(bar, labels=[f'{center:,.1f}' if center < 1000 else f'{center:,.0f}'], padding=4, fontsize=8,
                             bbox={'facecolor': 'white', 'edgecolor': 'none', 'alpha': .85, 'pad': 1})
        ax.set_xticks(range(len(distributions)), [d.replace('x', '채널×') + '명' for d in distributions], fontsize=9)
        maximum = max((max(numbers(groups[d][s], key), default=0) for d in distributions for s in ('before', 'after')), default=0)
        ax.set_ylim(0, maximum * 1.3 if maximum else 1)
        ax.spines[['top', 'right']].set_visible(False)
        ax.grid(axis='y', alpha=.16)
        ax.set_axisbelow(True)
        ax.legend(frameon=False, fontsize=8)
    stream = io.BytesIO()
    figure.savefig(stream, format='png', dpi=150, facecolor=figure.get_facecolor())
    plt.close(figure)
    return stream.getvalue()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--results', type=Path, required=True)
    parser.add_argument('--supplement', type=Path)
    parser.add_argument('--density-results', type=Path)
    parser.add_argument('--profile', type=Path)
    parser.add_argument('--baseline-profile', type=Path)
    parser.add_argument('--exclude-primary-first-pair', action='store_true')
    parser.add_argument('--output', type=Path, default=ROOT / 'docs/development/LOBBY_MOVEMENT_LOAD.html')
    args = parser.parse_args()
    args.results = args.results.resolve()
    raw = read(args.results / 'summary.json')
    excluded, rows = [], []
    for row in raw['runs']:
        if (args.exclude_primary_first_pair and row['distribution'] == '4x32' and row['repeat'] == 1) or (args.density_results and row['distribution'] == '4x64'):
            excluded.append(row)
        else:
            rows.append(row)
    if args.supplement:
        rows.extend(read(args.supplement / 'summary.json')['runs'])
    density_metadata = None
    if args.density_results:
        density_metadata = read(args.density_results / 'metadata.json')
        primary_metadata = read(args.results / 'metadata.json')
        for stage in ('before', 'after'):
            assert density_metadata['manifests'][stage]['executables'] == primary_metadata['manifests'][stage]['executables'], '분포별 EXE 불일치'
            assert density_metadata['manifests'][stage]['assets'] == primary_metadata['manifests'][stage]['assets'], '분포별 데이터 불일치'
        rows.extend(read(args.density_results / 'summary.json')['runs'])
    grouped_pairs = defaultdict(list)
    for row in rows:
        grouped_pairs[(row['distribution'], row['repeat'])].append(row)
    comparable = [row for pair_rows in grouped_pairs.values()
                  if len(pair_rows) == 2 and {r['stage'] for r in pair_rows} == {'before', 'after'}
                  and all(r['ok'] and not r.get('generator_limit') for r in pair_rows) for row in pair_rows]
    comparable_keys = {(row['distribution'], row['repeat'], row['stage']) for row in comparable}
    diagnostics = [row for row in rows if (row['distribution'], row['repeat'], row['stage']) not in comparable_keys]
    groups = defaultdict(lambda: defaultdict(list))
    for row in comparable:
        groups[row['distribution']][row['stage']].append(row)
    groups = dict(groups)
    total = len(rows)
    failures = sum(not row['ok'] for row in rows)
    limited = sum(row.get('generator_limit', False) for row in rows)
    all_ok = not failures and not limited
    first_case = next(iter(groups))
    first = groups[first_case]
    complete = all(len(stages[stage]) >= 5 for stages in groups.values() for stage in ('before', 'after')) and all_ok
    first_complete = all(len(first[stage]) >= 5 for stage in ('before', 'after'))
    conclusion = f'{first_case.replace("x","채널×")}명에서 CPU와 패킷 대기를 줄였다.' if first_complete else '확보한 전후 결과와 중단·검증 한계를 함께 표시한다.'
    metadata = read(args.results / 'metadata.json')
    profiles = read(args.profile / 'summary.json')['runs'] if args.profile else []
    if args.baseline_profile:
        probe = read(args.baseline_profile / 'report.json')
        assert probe['ok'] and probe['observer_cpu_core_percent'] < 90 and probe['generator_lag_ms']['p99'] <= 250
        captured = read(args.baseline_profile / 'lab/runs' / (probe['run_id'] + '.json'))
        phases = {phase['phase']: phase['timestamp_ms'] for phase in captured['phases']}
        captured_rows = [r for sample in captured['samples'] if phases['measure'] <= sample['timestamp_ms'] <= phases['verify']
                         for r in sample['servers'] if r['role'] == 'LobbyServer']
        left, right = captured_rows[0]['tick_profile']['stages'], captured_rows[-1]['tick_profile']['stages']
        profiles = [{'stage': '초기 기준 단독 진단(1회)', 'profile_delta': {key: {field: right[key][field] - left[key][field]
                        for field in ('calls', 'wall_ns', 'cycles', 'work')} for key in left}}]
    profile_note = '구간별 profile은 별도 진단이며 기본 성능 측정과 합산하지 않는다.'
    profile_lines = []
    if profiles:
        for row in profiles:
            stages = row.get('profile_delta', {})
            total_wall = stages.get('total', {}).get('wall_ns', 0)
            if total_wall:
                lock = stages['send_lock']['wall_ns'] / total_wall * 100
                view = stages['lobby_view']['wall_ns'] / total_wall * 100
                profile_lines.append(f'{row["stage"]}: 이동 profile 내 시야 {view:.1f}%, 송신 잠금 대기 {lock:.1f}%')
        profile_note = ' / '.join(profile_lines) + '. 잠금 대기는 시야 안에 포함되므로 합산하지 않는다. 개선 후 동일 조건의 profile 비교로 해석하지 않는다.'
    chart = draw(groups)
    image = base64.b64encode(chart).decode('ascii')
    passed_count = sum(row.get('nearby_stop_checks', 0) for row in rows)
    table_rows, details_rows = [], []
    for distribution, stages in groups.items():
        status = ' / '.join(f'{sum(r["ok"] for r in stages[s])}/{len(stages[s])}' for s in ('before', 'after'))
        table_rows.append(f'<tr><th>{distribution.replace("x", "채널 × ")}명</th><td>{status}</td><td>{pair(groups, distribution, "cpu_percent")}</td><td>{pair(groups, distribution, "packet_p99", 3)}</td><td>{pair(groups, distribution, "packets_per_s", 1)}</td><td>{pair(groups, distribution, "send_queue_peak", 0)}</td><td>{pair(groups, distribution, "private_mib", 1)}</td></tr>')
    for row in rows:
        data = row.get('servers', {}).get('LobbyServer', {})
        eligible = (row['distribution'], row['repeat'], row['stage']) in comparable_keys
        details_rows.append(f'| {row["distribution"]} | {row["stage"]} | {row["repeat"]} | {row["ok"]} | {fmt(data.get("cpu_percent"))} | {fmt(value(row,"packet_p99"),3)} | {fmt(data.get("packets_per_s"),1)} | {fmt(data.get("send_queue_peak"),0)} | {row.get("nearby_stop_checks",0)} | {row.get("generator_limit")} | {eligible} |')
    before_cpu, after_cpu = [median(first[s], 'cpu_percent') for s in ('before', 'after')]
    cpu_change = ((after_cpu / before_cpu - 1) * 100) if before_cpu and after_cpu is not None else None
    extra_note = '' if args.density_results or not raw.get('stop_reason') else f'측정 중단: {html.escape(raw["stop_reason"])}. 이후 미실행 부하는 성과로 표시하지 않는다.'
    if args.density_results and read(args.density_results / 'summary.json').get('stop_reason'):
        extra_note = '256명은3번째 before에서 발행 p99=4.64초로 중단했다. 유효 비교는2페어이며 최대 동접은 미확정이다.'
    unchanged_tails = [dist for dist, stage_rows in groups.items() if median(stage_rows['before'], 'packet_p99') == median(stage_rows['after'], 'packet_p99')]
    unchanged_note = ' · '.join(dist.replace('x', '채널×') + '명은 패킷 대기 p99 상한이 동일하다' for dist in unchanged_tails)
    unchanged_note = unchanged_note + '. ' if unchanged_note else ''
    worse_cpu = [dist for dist, stage_rows in groups.items()
                 if median(stage_rows['before'], 'cpu_percent') is not None and median(stage_rows['after'], 'cpu_percent') is not None
                 and median(stage_rows['after'], 'cpu_percent') > median(stage_rows['before'], 'cpu_percent')]
    worse_note = ' '.join(dist.replace('x', '채널×') + '명은 CPU가 ' + pair(groups, dist, 'cpu_percent') + '%로 증가했다.' for dist in worse_cpu)
    worse_queues = [dist for dist, stage_rows in groups.items()
                    if median(stage_rows['after'], 'send_queue_peak') > median(stage_rows['before'], 'send_queue_peak')]
    queue_note = ' '.join(dist.replace('x', '채널×') + '명 송신 대기 표본 최고 중앙값은 ' + pair(groups, dist, 'send_queue_peak', 0) + '건이다.' for dist in worse_queues)
    prototype_note = '초기 후보의 64명/채널 실행은 송신 큐 표본 최고4,729,451건·private bytes2.85GB·20초 정리 실패였다. 해당 후보는 최종 결과와 합산하지 않았다.'
    cost_callout = (f'<p><strong>남은 비용: {worse_note}</strong></p>' if worse_note else '') + (f'<p class="muted">{queue_note} 최종 정리 검사는 모두 통과했다.</p>' if queue_note else '')
    exclusion_note = (f'128명 두 분포는 각각5페어다. 256명은 수신기 한계 실행{len(excluded)}회를 별도 보존한 뒤 chunk 수신·compact 진행 조회로 재검사했으나 발행 지연으로 중단해2페어만 비교한다. 각 행의 전후 도구는 동일하며 행간 절대값은 직접 비교하지 않는다.' if args.density_results
                      else f'구조도 생성과 겹칠 수 있었던 최초 {len(excluded)}회는 예비 실행으로 별도 보존하고 같은 seed로 재측정했다.' if excluded else '예비 실행과 공식 반복을 합산하지 않는다.')
    css = '''body{margin:0;background:#eef3f7;color:#193046;font:16px/1.65 "Segoe UI","Malgun Gothic",sans-serif}main{max-width:1160px;padding:36px 24px;margin:auto}h1{font-size:30px;margin:0 0 18px}h2{font-size:23px;margin:0 0 12px}section{background:white;border:1px solid #d9e2ec;border-radius:16px;padding:25px;margin:20px 0}p{margin:10px 0}.cards{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:15px}.card{border-radius:12px;background:#f1f7fa;padding:17px}.card strong{display:block;font-size:25px;color:#087b70;line-height:1.4;margin:7px 0}.muted{color:#52677a;font-size:14px}.comparison{display:grid;grid-template-columns:1fr 1fr;gap:20px}pre{font:14px/1.7 Consolas,monospace;white-space:pre-wrap;overflow-wrap:anywhere;background:#eff4f8;padding:15px;border-radius:10px}img{display:block;max-width:100%;height:auto;margin:18px auto}table{width:100%;border-collapse:collapse;font-size:14px}th,td{text-align:left;border-bottom:1px solid #dce5ec;padding:10px 8px}a{color:#126d9a}code{overflow-wrap:anywhere}.scroll{overflow-x:auto}@media(max-width:760px){.cards,.comparison{grid-template-columns:1fr}main{padding:20px 12px}section{padding:18px}h1{font-size:25px}.card strong{font-size:22px}}'''
    page = f'''<!doctype html><html lang="ko"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>로비 이동 부하 개선</title><style>{css}</style></head><body><main>
<h1>로비 이동 부하 개선</h1>
<p class="muted">후속 변경: 시야 락·복사 제거 후 채널별 Cell 배치를 적용했다. 아래 성능 수치는 두 후속 변경 전 실행이다. <a href="../diagrams/lobby-movement-load/README.md#시야-잠금-제거--후속-변경">소유권 계약·검증</a></p>
<section id="result"><h2>1. 결과</h2><p><strong>{conclusion}</strong></p><div class="cards">
<div class="card">{first_case.replace('x','채널×')}명 · 서버 CPU<strong>{pair(groups,first_case,'cpu_percent')}%</strong><span class="muted">상대 변화 {fmt(cpu_change,1)}% · 전체 코어 정규화</span></div>
<div class="card">패킷 대기 p99 상한<strong>{pair(groups,first_case,'packet_p99',3)}ms</strong><span class="muted">네트워크 RTT와 구분</span></div>
<div class="card">기능·정상 종료 · 중단 진단 포함<strong>{total-failures}/{total}회</strong><span class="muted">유효 비교 {len(comparable)}회 · 발행 한계 {limited}회</span></div></div>
{cost_callout}<p class="muted">{unchanged_note}같은 입력에서도 실제 갱신·전송량은 달라진다. 아래 표에 모든 분포를 함께 표시했다. 최대 동접이나 화면 보간 품질 개선을 입증한 측정은 아니다. {extra_note}</p></section>
<section id="cause"><h2>2. 분석한 원인</h2><p>이동할 때마다 채널 목록과 시야 집합을 복사하고, 가까운 수신자마다 공용 송신 잠금을 다시 획득했다. 밀집된 인원이 모두 움직이면 방송량도 N×(N−1)에 비례해 늘어난다.</p>
<pre>// 수정 전 경로 · 개념 코드
채널 목록 복사 → near/old 집합 생성
for (관찰자) {{
    packet 생성 → pool 임대 → 공용 송신 잠금 → 큐 등록
}}</pre><p class="muted">{html.escape(profile_note)}</p>
<p>초기 후보는 본인 주기 좌표를 일반 송신으로 남겨 병합 색인을 매 tick 비웠고, 64명/채널에서 적체가 악화됐다. 최종 구현은 입력 ACK와 주기 상태를 구분한다.</p><p class="muted">{prototype_note}</p></section>
<section id="solution"><h2>3. 해결 방식</h2><div class="comparison"><div><strong>조회·시야 갱신</strong><pre>채널 소유 구간에서 span 순회
3D 거리 제곱으로 판정
시야 집합·수신자 목록 재사용
이탈 양쪽 REMOVE / ADD 뒤 좌표</pre></div><div><strong>송신 제출·대기 상태</strong><pre>수신자별 packet/context 준비
주기 본인+주변 SendMany → 제출 잠금 한 번
미제출 · 같은 객체 이동만 최신 값 병합
일반 패킷은 병합 경계 / native 버퍼 불변</pre></div></div>
<p>15ms 단일 예약, 본인 입력 응답, 최종 정지, 수신자별 시간 보정과 wire 형식을 유지했다. WSASend의 기존 native 배치는 별도 경로다.</p><p><a href="../diagrams/lobby-movement-load/movement.html">구현 흐름도</a> · <a href="../diagrams/lobby-movement-load/README.md">설계 선택 이유·경계</a></p></section>
<section id="measurement"><h2>4. 실제 측정</h2><p class="muted">x64 Release · LOCAL_TEST/DB 없음 · worker4 · 5초 워밍업/20초 측정 · 250ms 고정 입력 · headless · 매회 재시작 · 동일 seed 전후 교대. 기본 비교는 세부 profile OFF이며 기존 지표 계측은 ON이다.</p>
<img alt="같은 분포의 전후 CPU, 패킷 대기, 갱신 간격, 실제 송신 프레임, 큐 최고, 생성기 CPU 비교" src="data:image/png;base64,{image}"><p class="muted">게이트를 통과한 전후 페어만 그래프에 사용한다. 128명 두 분포는각5회,256명은각2회다. 막대는 실행별 중앙값, 선은 최솟값~최댓값이며 축은0부터다. p99는 누적 histogram 차분의 bucket 상한이다. 중단 실행은 상세 표에 별도 표시한다.</p>
<div class="scroll"><table><thead><tr><th>분포</th><th>통과/전체 · 전/후</th><th>CPU % · 전→후</th><th>대기 p99 ms</th><th>입력 처리 packets/s</th><th>송신 큐 최고 중앙값</th><th>Private 최고 MiB</th></tr></thead><tbody>{''.join(table_rows)}</tbody></table></div>
<p class="muted">{exclusion_note} 동일 입력에서도 지연된 이동 적분으로 실제 배치가 달라질 수 있어, 주변 검사 분모는 최종 좌표로 계산했다. 빌드·Core/ABI·Python·실제 회귀와 실행별 수치는 <a href="LOBBY_MOVEMENT_LOAD.md">상세 근거</a>에 연결했다. 중간 좌표의 화면 품질은 검사 범위 밖이다.</p></section>
<section id="followup"><h2>5. 추가 결함·대응 필요 요소</h2><div class="scroll"><table><thead><tr><th>항목</th><th>영향·상태</th><th>다음 대응</th></tr></thead><tbody>
<tr><td>정지한 관찰자의 이탈 통지·초기 좌표</td><td>기존 시야 처리에서 발견해 이번에 수정</td><td>이탈 양쪽 REMOVE와 재진입 좌표 회귀 유지</td></tr>
<tr><td>근거리 방송량·큰 제출 묶음</td><td>후보 전체 순회와 밀집 N² 방송은 남음</td><td>상태 동기화 주기/범위·공정성의 별도 비교</td></tr>
<tr><td>느린 수신자·전체 송신 상한</td><td>최신 이동 병합은 일반 패킷 사이에만 적용</td><td>bytes 상한·backpressure·연결 종료 정책 설계</td></tr>
<tr><td>병합 전 임대·복사</td><td>최신 값으로 합칠 후보도 context를 미리 준비함</td><td>선행 병합 조회·지연 임대와 CPU 비용 분해</td></tr>
<tr><td>입력 지연과 이동 적분</td><td>같은 입력에서도 실제 근거리 인원이 달라질 수 있음</td><td>입력 시각/sequence·고정 시뮬레이션·클라이언트 보간 검토</td></tr>
<tr><td>256명 발행 지연</td><td>CPU가 낮아도 발행 p99=4.64초로 중단</td><td>발행/수신·잠금·OS 대기 분해, 별도 부하 발생기</td></tr>
<tr><td>검증 범위</td><td>동일 PC 더미 · 짧은 고정 부하</td><td>전용 발생기·장시간·GUI 이동 품질·운영 DB는 별도 검증</td></tr>
</tbody></table></div></section></main></body></html>'''
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(page, encoding='utf-8')
    baseline = metadata['manifests']['before']['executables']
    optimized = metadata['manifests']['after']['executables']
    summary = {'groups': {dist: {stage: {'runs': len(stage_rows), 'passed': sum(r['ok'] for r in stage_rows),
                   'values': {key: {'median': median(stage_rows,key), 'min': min(numbers(stage_rows,key)) if numbers(stage_rows,key) else None,
                                    'max': max(numbers(stage_rows,key)) if numbers(stage_rows,key) else None}
                              for key in ('cpu_percent','packet_p99','gap_p99','packets_per_s','send_queue_peak','send_frames_per_s','observer','coalesced_per_s','private_mib','pending_io_peak','movement_updates_per_s')}}
                            for stage, stage_rows in stages.items()} for dist, stages in groups.items()},
               'runs': total, 'failed': failures, 'generator_limited': limited, 'comparable_runs': len(comparable), 'diagnostic_runs': len(diagnostics), 'excluded_preliminary_runs': len(excluded), 'nearby_final_checks': passed_count,
               'html_sha256': hashlib.sha256(args.output.read_bytes()).hexdigest()}
    write_to = args.results.parent / 'report-analysis.json'
    write_to.write_text(json.dumps(summary,ensure_ascii=False,indent=2),encoding='utf-8')
    (args.results.parent / 'report-chart.png').write_bytes(chart)
    traffic_rows = []
    for dist, stage_rows in groups.items():
        for stage in ('before', 'after'):
            group_rows = stage_rows[stage]
            nearby = [row.get('nearby_stop_checks', 0) for row in group_rows]
            traffic_rows.append(f'| {dist} | {stage} | {fmt(median(group_rows,"movement_updates_per_s"),1)} | {fmt(median(group_rows,"send_frames_per_s"),1)} | {fmt(median(group_rows,"coalesced_per_s"),1)} | {fmt(median(group_rows,"private_mib"),1)} | {fmt(median(group_rows,"pending_io_peak"),0)} | {min(nearby,default=0):,}~{max(nearby,default=0):,} |')
    markdown = f'''# 로비 이동 부하 개선 · 구현과 실측 근거

2026-10-22 · `codex/lobby-movement-load` · 기준 `main@54bc0a32` · [HTML 요약](LOBBY_MOVEMENT_LOAD.html) · [구현도와 설계 이유](../diagrams/lobby-movement-load/README.md)

후속 변경으로 시야 락·`GetView()` 복사를 제거한 뒤 채널별 Cell 배치를 적용했다. **이 문서의 성능 수치는 두 후속 변경 전 실행**이며, Cell/락 제거 효과를 재측정한 결과가 아니다. 현재 소유권 계약과 Cell 배치의 후속 기능 회귀는 [현재 구현 문서](../diagrams/lobby-movement-load/README.md#시야-잠금-제거--후속-변경)에 구분한다.

## 결과와 비교 계약

{conclusion} 선택한 실행{total}회 중 기능/종료 실패{failures}회, 생성기 한계{limited}회다. 유효 전후 비교{len(comparable)}회와 중단 진단{len(diagnostics)}회를 구분한다. 주변 최종 정지 좌표 대조는{passed_count:,}건이다. 단위는 CPU=전체 논리 코어 정규화%, 대기 p99=histogram bucket 상한ms다. 각 실행의20초 측정 구간 안 reporter 표본의 누적 차분을 사용한다. 샘플 양끝의 간격은 정확히20초가 아닐 수 있으며 각 report의 seconds/sample_count를 보존한다. 성공 실행만 조용히 걸러 통계를 만들지 않는다.

| 분포 | 단계 | seed | 기능·정상 종료 | CPU % | 대기 p99 ms | packets/s | 송신 큐 표본 최고 | 주변 좌표 검사 | 생성기 한계 | 비교에 사용 |
|---|---|---:|---|---:|---:|---:|---:|---:|---|---|
{chr(10).join(details_rows)}

| 분포 | 단계 | 서버 이동 갱신/s | native 배치 포함 frames/s | 병합/s | Private 최고 MiB | pending I/O 최고 | 최종 근거리 검사쌍 범위 |
|---|---|---:|---:|---:|---:|---:|---:|
{chr(10).join(traffic_rows)}

이 표의 수치는 실행별 중앙값이며 최종 근거리 검사쌍은 최솟값~최댓값이다. 이동 갱신/s는 lobby_movement_gap_us의 표본 수를 측정 초로 나눈 서버 측 지표이며 수신 화면 갱신율이 아니다. 구버전에는 병합 계수가 없으므로0으로 만들지 않았다. Native에 포함된 frame 수도 성공한 애플리케이션 상태 처리의 ACK와 다르다.

{exclusion_note} 제외된 예비 결과도 원본 summary에 남아 있으며 실패를 숨기기 위한 제외가 아니다. {extra_note}

별도 예비 실행 `comparison/`21회는 초기 도구/후보이며64명/채널의 첫 before에서 관측기0.903코어 한계를 기록하고 중단했다. 수신 카운터의 동일 시점 두 잠금을 하나로 합치고 유한 좌표 검사에서 중간 generator 할당을 제거한 현재 도구를 전후에 동일 적용해 최종 반복을 새로 실행했다. packet/bytes 카운트·유한 좌표/실패 검사·32frame마다 실행권 양보는 유지했으며 Python54검사를 통과했다. `receiver-probe/`2회 중 before의 실제 시나리오는 통과했지만 주변 인원을 정원²로 가정한 도구가15118건을16128건과 비교해 잘못 실패로 분류했다. 최종 도구는 실제 좌표/채널의 근거리 쌍 수로 분모를 계산한다. 이 잘못된 판정도 원본에 그대로 남겼다.

`comparison-final/`의128명 두 분포는 기존 readexactly 기반 수신기로 전후 각5회 완료했다. 256명에서는 after 두 번째 실행의 생성기 한계로 멈춰 해당 분포의3회는 진단으로만 보존했다. `comparison-64-buffered/`는64KiB chunk 수신으로 바꾼7회 진단이며 마지막 after4의 발행 p99=422ms로 중단했다. `comparison-64-compact/`는 같은 서버 EXE/데이터/시나리오/worker/seed에서 chunk 수신과 compact /api/progress 조회를 양쪽에 동일 적용한 독립 비교다. 2페어 완료 뒤 before3의 발행 p50=3.468초·p99/max=4.640초·관측기 CPU0.412코어로 중단했다. 해당5회 중4회만 유효하게 짝지어 비교하며 마지막1회는 실패 게이트 진단으로 표에 남긴다. 뒤의5회와 추가 증원은 실행하지 않았다.

수신기 변경은 미완성 frame 하나 이월·byte/packet 계수·길이·유한 좌표 검사·32frame 실행권 양보를 유지한다. progress 조회는 매초 전체시계열을 CLI에 직렬화하는 불필요한 비용을 없앤다. 이 조치가 발행 지연의 단일 원인을 입증했다는 뜻은 아니다. 마지막 중단은 낮은 프로세스 CPU에서도 발생해 GIL/잠금·socket drain·OS 스케줄링/외부 부하별 원인 분해가 남는다. 다른 버전의256명 실행을 섞어5회를 채우거나 같은 단계의 실패를 숨기지 않는다. 표본2페어의 중앙값·범위는 제한된 진단이며 안정적인256명 수용이나 최대 동접의 입증이 아니다. 128명과256명의 도구 버전이 다르므로 행간 절대 CPU를 하나의 확장 곡선으로 해석하지 않는다.

{prototype_note} 원본 after report의 coalesced=0으로 본인 주기 송신이 병합을 끊는 것을 확인하고 CClient::PublishMovement의 주기 본인 상태를 주변과 같은 SendMany로 옮겼다. 입력 즉시 ACK는 변경하지 않았다. `probe-final/`은 이 수정의 별도 사전 검사이며 최종5회 반복에 합산하지 않는다. 초기 후보와 최종 후보, 수신기 변경 전후의 수치를 하나의 성능 집단으로 합치지 않는다.

## 원인과 구현 경계

{profile_note}

구간 분해의 근거는 별도 `diagnostic-before/`의 유효1회다. 후속 `profile-final/`은 before부터 발행 한계를 넘어 중단했고 개선 효과 비교에 사용하지 않았다. 새 Core 누적 계수는 기본 송신 경로에 포함된 비용이며 독립 enable/disable A/B로 분리하지 않았다. 계측 비용을0으로 가정하지 않으며 새 계수의 비용도 전후 CPU에 포함된다.

`CUserMgr::GetChannelClients`는 같은 채널 callback 또는 전역 배타 구간에서만 span을 빌린다. 소속 변경은 기존 전역 배타 구간, 슬롯 구조의 크기는 초기화 후 고정이다. 호출5곳의 로그인/채널 채팅/채널 이동/부가 전역 기능과 시야 갱신 경계를 검토했다. span을 다른 작업에 저장하지 않는다. `CViewList`는 임시 near/old 집합 대신 기존 membership을 읽고 바꾸며 재사용 수신자 vector를 구성한다. 거리30·3D 판정을 유지하고 불필요한 pow/sqrt를 제거했다. 별도 공간 분할과 전체 후보 순회의 제거를 완료한 것은 아니다.

`CPacketSender::SendMovePackets`는 관찰자별 move_time을 유지한 frame 목록을 준비한다. `BasicSession::SendMany`는 pool에서 context를 준비한 뒤 `IocpService::SendMany`에 한 묶음으로 넘긴다. 제출된 context는 worker만 반환하고, 거부/병합 후보만 호출자가 반환한다. pending이 이미false가 되었더라도 명시적 submitted 상태를 기준으로 중복 반환을 피한다.

`QueueSend`는 같은 연결·key의 아직 native 배치에 들어가지 않은 이동만 대체한다. 주기 본인·주변 좌표는 같은 상태 묶음이며, 입력 즉시 응답·방향0·일반 송신은 병합 색인을 비우는 경계다. `IssueSend`는 native 배치에 포함되는 context를 색인에서 제거하고 기존 부분 송신·배치 완료·실패·취소를 유지한다. `move A1 → REMOVE → ADD → move A2`는 서로 병합하지 않는다. 현재 게임 서버는 일반 Send 경로를 유지하며 최신 상태 병합을 사용하지 않는다. wire layout·서버 권위·기존15ms 예약/입력 FIFO·generation 정책은 유지한다.

추가 Core 관측 `send_queue.submissions/submit_locks/coalesced`는 각각 거부 전의 유효 논리 제출 시도/실제 제출 잠금 획득/미제출 상태 대체의 프로세스 누적 수다. context count와 별개이고 native 완료 bytes/frames와도 다르다. reporter→API→저장 원시 snapshot의 기존 선택 필드로 전달한다. 재시작 시0으로 시작하며 구버전의 누락은 미수집으로 남긴다. `coalesced=0`인 구간의 개선을 병합 효과로 설명하지 않는다. 결합 변경의 각 요소에 대한 독립 A/B 기여도는 미측정이다.

## 조건·재현·식별

Release x64 LOCAL_TEST·DB 없음·worker4·headless·매회 서버 재시작·5초 워밍업/20초 측정·250ms 고정 입력·seed1~5의 전후 교대다. 실제 channel_population과 소유권 위반을 확인한다. `perf-lobby-load`의 입력은 기존 perf-lobby와 같고, 측정 구간 뒤 기존20초 settle 한도와 주변 최종 좌표 대조만 추가한다. 대기열 정리는 입력 처리 수·미실행 패킷0·송신 큐0인 서로 다른 reporter3표본을 요구한다. 전체 중간 상태에 대한 애플리케이션 ACK나 GUI 렌더링 확인은 아니다.

동일한 입력/배정/seed가 동일한 실제 월드 좌표·방송 프레임 수를 뜻하지 않는다. 현재 이동은 실행 시각의 경과 시간으로 적분하므로 지연에 따라 최종 근거리 쌍 수가 달라질 수 있다. 실제 nearby_stop_checks와 전송 frames/s를 함께 보존한다. 낮은 CPU만으로 동일한 시뮬레이션 작업량이 더 빨라졌다고 해석하지 않는다. 입력 sequence/timestamp·클라이언트 예측/보간과 네트워크 상태 발행 주기 분리는 후속이다.

더미 p99 발행 지연>250ms 또는 CPU≥0.9코어는 발생기 한계다. 기능/종료 실패 시 상위 부하 증원을 멈추고 실패 원본을 보존한다. 운영 입장 상한은 기존 LOCAL_TEST 설정으로 풀고 측정용 채널 수/정원으로 실제 분포를 고정한다. 더 많은 인원과 장시간의 최대 수용량을 이번 고정 부하 검사로 확정하지 않는다.

```powershell
python scripts/Measure-LobbyMovementLoad.py capture --stage before --output artifacts/logs/<새 경로>/before
# 구현 후 Release 빌드와 기능 검사
python scripts/Measure-LobbyMovementLoad.py capture --stage after --output artifacts/logs/<새 경로>/after
python scripts/Measure-LobbyMovementLoad.py compare --before artifacts/logs/<새 경로>/before --after artifacts/logs/<새 경로>/after --output artifacts/logs/<새 경로>/comparison --distributions 4x32 1x128 4x64 --repeats 5
```

현재 근거는 Git 제외 `{args.results.relative_to(ROOT)}`와 선택한 supplement/profile 경로다. metadata에 입력 데이터35파일·코드/도구 snapshot·EXE SHA256·기준 commit·diff를 보존하고 실행 중 변화를 검사했다. before는 변경 전 별도 보존 실행 파일이며 동일한 현재 관측 도구/시나리오로 실행했다. before manifest의 과거 Python 소스를 실행했다는 뜻은 아니다. 비교용 tool-snapshot이 양쪽에 공통이다.

| 실행 파일 | before SHA256 | after SHA256 |
|---|---|---|
| Lobby_Server.exe | `{baseline['Lobby_Server.exe']}` | `{optimized['Lobby_Server.exe']}` |
| Game_Server.exe | `{baseline['Game_Server.exe']}` | `{optimized['Game_Server.exe']}` |

## 검증과 남은 문제

실제 환경은 Ryzen5 7500F(6코어/12논리 코어), Windows11 Home10.0.26200, 균형 전원, 물리 RAM 약32GiB이며 `machine.json`에 보존한다. 외부 프로세스 부하를 전용 장비로 격리한 측정은 아니다. 발행 지연을 특정 잠금/OS/외부 부하 하나로 단정하지 않는다.

Debug/Release 서버 증분 빌드와 각 Core1764검사·Protocol110종/106상수 ABI, Python54검사, 에이전트 환경 정적229소스 검사를 통과했다. 증분 빌드 결과를 전체 rebuild의 경고0이나 전체 GUI 플레이 검증으로 확대하지 않는다. Release 실제 통합은 기존 네트워크12종·4인 매칭/로딩 전환(보스4/5)·초기화 실패4종을 통과했다. 로그는 `lobby-load-final-{{build,core,debug-build,debug-core,integration,python}}-20261022.log` 및 관련 통합 요약에 보존한다.

`final-functional/`의 이동 회귀는 분할 입력·본인/관찰자 최종 정지·200개 입력 응답 순서·이동 중 재접속10회, 시야 회귀는 정지 이웃 초기 좌표·정지 관찰자 이탈 REMOVE·재진입 ADD/위치/정지를 통과했다. `final-channels/`의9종 회귀는 채널 경계/정원·종료·이동 중 채널 전환13회·두 채널 동시200입력·전체 채팅·DB 없는 요청·교차 채널 매칭/취소·잘못된 역할·legacy dummy 정책을 확인했다. 레거시 dummy 추가 frame은 기존 일반 송신을 유지한다.

`before-visibility/visibility.json`은 보존 before EXE에서 정지 이웃 초기 좌표 누락을 실제 재현한 의도된 실패다. 새 시야 회귀를 준비할 때의 `new-functional/`·`new-functional-retry/` 실패는 X축 경로가 지형에 막힌 것과 테스트 subclass의 배정 조회 누락이었다. NavMesh의 통행 가능한 Z축 경로와 실제 SC_CHANGE_CHANNEL 응답을 사용해 수정한 뒤 최종 회귀에 통과했고 원본도 보존했다. 서버 timeout이나 거리 기준을 완화하지 않았다.

`final-functional/backpressure.json`의17명 검사에서 관찰자 한 명의 수신을15초 멈췄다. 전체 Core coalesced가3177건 증가했고 송신 대기 표본 최고17건·socket별 최고17건, 재개 후 가까운16명의 최종 좌표/정지가 일치했다. 이는 제한된 실패 경로 회귀이며 실제 최대 동접이나 느린 모든 연결의 안전한 상한을 입증하지 않는다.

정상 종료는 로그의 pending=0/sockets=0/leased=0과 프로세스 종료 성공을 함께 검사했다. 레이스 검출기로 전체 공유 데이터의 무경합을 증명한 검사는 아니다. 현재 채택한25회는 기능/종료 모두 통과했지만, 중단된1회는 성능 비교에 포함하지 않는다. 개선 요소들의 독립 A/B 기여도는 측정하지 않았다.

측정 당시 Archify 구현도는 showcase9/9·오류/경고0,4개 viewport containment와 작은/큰 화면의 light/dark PNG4장을 직접 확인했다. 후속 시야 잠금 제거를 반영한 현재 구현도는 별도 validate/deliver를 수행하며 최신 receipt와 시각 검수 범위를 README에 기록한다. HTML 보고서의 전체 브라우저 검수는 browser URL 보안 정책이 file://를 차단해 미수행이다. 우회 접속은 하지 않았다. 보고서의 생성 그래프는 직접 확인했고 HTML 구조·로컬 링크·그림 byte와 원시 수치의 일치를 별도 정적 검사한다. GUI 가로 넘침/배치 검수를 통과했다고 주장하지 않는다.

정지 관찰자 REMOVE 누락과 정지 이웃 초기 좌표 미전달은 기존 코드에서 확인해 수정하고 실제 회귀로 확인한다. 전체 슬롯 순회는 후속 Cell 변경에서 대체했다. 밀집 N² 방송·큰 묶음의 공정성·일반 제어 패킷을 포함한 전체 송신 bytes 상한/느린 연결 정책은 후속이다. 프로파일 켬/끔 비교는 별도 조건으로 구분하며 전용 부하 발생기·장시간 안정성·운영 DB/블록체인·클라이언트 보간/화면 품질은 미검증이다.
'''
    args.output.with_suffix('.md').write_text(markdown, encoding='utf-8')
    print(json.dumps({'output': str(args.output), 'runs': total, 'failed': failures, 'excluded': len(excluded)},ensure_ascii=False))


if __name__ == '__main__':
    main()
