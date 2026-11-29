"""셀 쌍 순회 후속 개선의 실제 반복 측정을 HTML·JSON·MD로 정리한다."""
import argparse
import base64
from collections import defaultdict
import hashlib
import html
import importlib.util
import json
from pathlib import Path
import statistics

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('metrics_report', ROOT / 'scripts/Build-LobbyMovementLoadReport.py')
metrics = importlib.util.module_from_spec(spec)
spec.loader.exec_module(metrics)


def read(path):
    return json.loads(path.read_text(encoding='utf-8-sig'))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--results', type=Path, required=True)
    parser.add_argument('--profile', type=Path)
    parser.add_argument('--supplement', type=Path)
    args = parser.parse_args()
    args.results = args.results.resolve().relative_to(ROOT)
    raw = read(args.results / 'summary.json')
    metadata = read(args.results / 'metadata.json')
    sources = [(args.results, raw)]
    if args.supplement:
        args.supplement = args.supplement.resolve().relative_to(ROOT)
        extra_meta = read(args.supplement / 'metadata.json')
        assert metadata['manifests'] == extra_meta['manifests'] and metadata['tool_hashes'] == extra_meta['tool_hashes']
        sources.append((args.supplement, read(args.supplement / 'summary.json')))
    rows = [dict(row, result_directory=str(folder), batch_index=index) for index,(folder,summary) in enumerate(sources) for row in summary['runs']]
    grouped_trials = defaultdict(dict)
    for row in rows:
        grouped_trials[row['batch_index'], row['distribution'], row['repeat']][row['stage']] = row
    groups = {}
    for (_, distribution, _), trial in grouped_trials.items():
        if set(trial) == {'before', 'after'} and all(row['ok'] and not row.get('generator_limit') for row in trial.values()):
            group = groups.setdefault(distribution, {'before': [], 'after': []})
            for stage in group:
                group[stage].append(trial[stage])
    assert groups, '유효 전후 페어 없음'
    fields = ('cpu_percent', 'packet_p99', 'gap_p99', 'movement_updates_per_s', 'send_frames_per_s', 'send_queue_peak', 'packets_per_s', 'private_mib', 'observer')
    analysis = {}
    for dist, group in groups.items():
        analysis[dist] = {}
        for key in fields:
            analysis[dist][key] = {}
            for stage in ('before', 'after'):
                values = metrics.numbers(group[stage], key)
                analysis[dist][key][stage] = None if not values else {'median': statistics.median(values), 'min': min(values), 'max': max(values), 'n': len(values)}
    output = ROOT / 'docs/development/LOBBY_CELL_PROCESS.html'
    evidence = args.results.parent
    graph = metrics.draw(groups)
    (evidence / 'performance.png').write_bytes(graph)
    (evidence / 'analysis.json').write_text(json.dumps(analysis, ensure_ascii=False, indent=2), encoding='utf-8')
    table = lambda keys: ''.join('<tr><td>'+d+'</td><td>'+str(len(g['before']))+'쌍</td>'+''.join('<td>'+metrics.pair(groups,d,key,3 if key in ('packet_p99','gap_p99') else 2)+'</td>' for key in keys)+'</tr>' for d,g in groups.items())
    io_counts = defaultdict(int)
    io_outside_cleanup = 0
    for row in rows:
        run_dir = Path(row['result_directory']) / f"{row['distribution']}-{row['repeat']:02d}-{row['stage']}"
        final = read(run_dir / 'lab/metrics/LobbyServer.json')
        details = final['io_error_details']
        assert details['overflow'] == 0 and sum(x['count'] for x in details['counts']) == final['io_errors']
        result = read(run_dir / 'lab/runs' / (row['run_id']+'.json'))
        cleanup = next(x['timestamp_ms'] for x in result['phases'] if x['phase']=='cleanup')
        for item in details['counts']:
            io_counts[(item['code'],item['operation'],item['origin'],item['service_stopping'])] += item['count']
            if item['first_epoch_ms'] < cleanup:
                io_outside_cleanup += item['count']
    io_table = ''.join(f'<tr><td>{code} / {op}</td><td>{origin}</td><td>{stopping}</td><td>{count}</td></tr>' for (code,op,origin,stopping),count in sorted(io_counts.items()))
    io_html = f'<p>종료 포함 누적 I/O 오류를 숨기지 않고 원시 code/연산으로 구분했다. cleanup 시작 전 오류 {io_outside_cleanup}건.</p><table><tr><th>code / 연산</th><th>출처</th><th>서비스 종료 중</th><th>전체 합계</th></tr>{io_table}</table><p class="muted">995 Accept는 서비스 종료 중 취소 완료다. 64 Receive가 있으면 실제 cleanup 시각 이후인지 대조했다. 앞서 수정한 10057 Send 제출 오류와 구분하며, 자원 회수 성공만으로 오류0을 주장하지 않는다.</p>'
    changes = {d: (analysis[d]['cpu_percent']['after']['median'] / analysis[d]['cpu_percent']['before']['median'] - 1) * 100 for d in groups}
    paired = {d: {'cpu_lower_pairs':sum(metrics.value(a,'cpu_percent') < metrics.value(b,'cpu_percent') for b,a in zip(g['before'],g['after'])), 'pairs':len(g['before'])} for d,g in groups.items()}
    (evidence / 'paired.json').write_text(json.dumps(paired,ensure_ascii=False,indent=2),encoding='utf-8')
    conclusion = '셀별 직접 쌍 순회와 관찰자 참조 재사용을 적용했다. 실제 처리량·지연과 CPU를 함께 비교한다.'
    if all(v < 0 for v in changes.values()):
        conclusion = f'반복 후보 구성·사용자 재조회를 제거했다. CPU 중앙값은 {min(-v for v in changes.values()):.1f}~{max(-v for v in changes.values()):.1f}% 낮아졌지만 실질 이득은 제한적이다.'
    elif any(v > 0 for v in changes.values()):
        conclusion = '반복 순회·재조회는 제거했지만 CPU 효과는 조건별로 다르다. 악화 조건과 실제 처리량을 함께 제시한다.'
    failures = sum(r.get('status') != 'passed' or not r.get('shutdown_ok') for r in rows)
    measurement_failures = sum(bool(r.get('measurement_error') or r.get('infrastructure_error')) for r in rows)
    limited = sum(bool(r.get('generator_limit')) for r in rows)
    coverage = f"실행 {len(rows)}회(목표 유효30회) · 기능/종료 실패 {failures}회 · 계측 실패 {measurement_failures}회 · 생성기 한계 {limited}회 · 유효 전후 {sum(len(g['before']) for g in groups.values())}페어"
    if raw.get('stop_reason'):
        coverage += ' · 최초 중단 기록: '+raw['stop_reason']
    supplement_link = '' if not args.supplement else f'<a href="../../{args.supplement.as_posix()}/summary.json">동일 조건 재측정 원시 요약</a>'
    profile_html = '<p>별도 세부 프로파일 비교는 미수행.</p>'
    if args.profile:
        profile = read(args.profile / 'summary.json')
        profile_rows = []
        for r in profile['runs']:
            if not r.get('ok'):
                profile_rows.append(f"<tr><td>{r['stage']}</td><td colspan=4>실패: {html.escape(str(r.get('error')))}</td></tr>")
                continue
            stages = r.get('profile_delta', {})
            player_count = r.get('visibility_delta', {}).get('players', 0)
            values = [stages.get(key,{}).get('wall_ns',0)/player_count/1000 if player_count else None for key in ('lobby_view','send_lock','send_body','native_send')]
            profile_rows.append('<tr><td>'+r['distribution']+' '+r['stage']+'</td>'+''.join('<td>'+metrics.fmt(v)+'</td>' for v in values)+'</tr>')
        profile_html = '<p>WOD_TICK_PROFILE=1, 1x128 전후1페어의 별도 진단 실행(반복 성능 결론용 아님). μs/dirty 유저이며 실제 비계측 CPU와 합산하지 않는다. lobby_view는 전체 flush, send_lock/body/native_send는 중첩 범위이므로 서로 더하지 않는다.</p><div class="table"><table><tr><th>실행</th><th>flush/dirty</th><th>send lock/dirty</th><th>send body/dirty</th><th>native/dirty</th></tr>'+''.join(profile_rows)+'</table></div>'
    cards = ''.join(f'<article><span>{d} · CPU 중앙값</span><strong>{metrics.pair(groups,d,"cpu_percent")}%</strong><b>{v:+.1f}% 상대 변화</b><p class="muted">CPU 감소 {paired[d]["cpu_lower_pairs"]}/{paired[d]["pairs"]}페어</p></article>' for d,v in changes.items())
    css='''body{margin:0;background:#edf3f7;color:#18324b;font:16px/1.65 "Segoe UI","Malgun Gothic",sans-serif}main{max-width:1160px;margin:auto;padding:30px 22px}h1{font-size:30px}h2{font-size:23px;margin-top:0}section{background:white;border:1px solid #d8e3ed;border-radius:16px;padding:25px;margin:22px 0}p{margin:10px 0}.cards{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:12px}article{background:#eaf2f6;padding:16px;border-radius:12px}strong{display:block;font-size:25px;margin:9px 0}.table{overflow:auto}table{border-collapse:collapse;width:100%;font-size:14px}th,td{text-align:left;padding:10px;border-bottom:1px solid #dce4ec}pre{background:#edf2f7;padding:16px;border-radius:9px;white-space:pre-wrap;overflow-wrap:anywhere;font:14px/1.6 Consolas,monospace}svg,img{display:block;width:100%;height:auto;margin:15px auto}a{color:#126685}.muted{color:#52677c;font-size:14px}details{margin:15px 0}summary{cursor:pointer;color:#126685}b{font-weight:600}svg text{font:17px "Malgun Gothic",sans-serif}@media(max-width:700px){.cards{grid-template-columns:1fr}main{padding:20px 12px}section{padding:16px}h1{font-size:25px}}'''
    before_svg='''<svg viewBox="0 0 1060 185" role="img" aria-label="이전 Cell 구현의 유저별 반복"><defs><marker id="arrow" markerWidth="8" markerHeight="8" refX="7" refY="4" orient="auto"><path d="M0 0L8 4L0 8" fill="#60778f"/></marker></defs><g fill="#edf2f7" stroke="#adc1d3"><rect x="10" y="30" width="255" height="110" rx="10"/><rect x="390" y="30" width="260" height="110" rx="10"/><rect x="780" y="30" width="270" height="110" rx="10"/></g><g fill="#18324b" text-anchor="middle"><text x="137" y="65">셀 후보 캐시</text><text x="137" y="100">A/B마다 다시 합집합</text><text x="520" y="65">중복 분기 → 거리 판정</text><text x="520" y="100">실제 쌍은 이미 한 번</text><text x="915" y="65">개인 시야의 socket</text><text x="915" y="100">전역 map 재조회 → 송신</text></g><g stroke="#60778f" stroke-width="2" marker-end="url(#arrow)"><path d="M265 85H380"/><path d="M650 85H770"/></g></svg>'''
    partition_svg='''<svg viewBox="0 0 1060 330" role="img" aria-label="Cell dirty 구간과 직접 쌍 순회"><g fill="#18324b"><text x="20" y="28">Cell A 멤버 배열 · 위치와 ID는 그대로, 배열 순서만 정리</text></g><g stroke="#adc1d3"><rect x="20" y="50" width="500" height="65" fill="#d4eee9"/><rect x="520" y="50" width="500" height="65" fill="#edf2f7"/></g><g fill="#18324b" text-anchor="middle"><text x="145" y="89">D1</text><text x="395" y="89">D2</text><text x="645" y="89">S1</text><text x="895" y="89">S2</text><text x="270" y="148">dirty 구간 [0, dirtyCount)</text><text x="770" y="148">비dirty 구간 [dirtyCount, size)</text></g><g fill="#f4f7fa" stroke="#adc1d3"><rect x="20" y="180" width="310" height="110" rx="10"/><rect x="370" y="180" width="310" height="110" rx="10"/><rect x="720" y="180" width="310" height="110" rx="10"/></g><g fill="#18324b" text-anchor="middle"><text x="175" y="216">D ↔ D</text><text x="175" y="251">D1–D2 한 번</text><text x="525" y="216">D ↔ S</text><text x="525" y="251">2 × 2 = 4쌍</text><text x="875" y="216">S ↔ S</text><text x="875" y="251">이번 배치에서 생략</text></g></svg>'''
    flow_svg='''<svg viewBox="0 0 1060 180" role="img" aria-label="현재 이탈 정리 판정 발행 순서"><g fill="#e9f4f0" stroke="#8cb8ac"><rect x="10" y="25" width="275" height="110" rx="10"/><rect x="390" y="25" width="275" height="110" rx="10"/><rect x="770" y="25" width="280" height="110" rx="10"/></g><g text-anchor="middle" fill="#18324b"><text x="147" y="65">1. 옛 시야 이탈 정리</text><text x="147" y="100">비인접 쌍 양쪽 REMOVE</text><text x="527" y="65">2. Cell 쌍 직접 판정</text><text x="527" y="100">거리·높이·가시 상태 반영</text><text x="910" y="65">3. dirty 전체 발행</text><text x="910" y="100">저장된 관찰자 참조 사용</text></g><g stroke="#60778f" stroke-width="2" marker-end="url(#arrow)"><path d="M285 80H380"/><path d="M665 80H760"/></g></svg>'''
    hashes=''.join(f'<tr><td>{s}</td><td><code>{m["executables"]["Lobby_Server.exe"]}</code></td></tr>' for s,m in metadata['manifests'].items())
    page=f'''<!doctype html><html lang="ko"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>로비 Cell 쌍 처리 개선</title><style>{css}</style></head><body><main><h1>로비 시야 · Cell 쌍 처리 개선</h1>
<section id="result"><h2>1. 결과</h2><p><b>{conclusion}</b></p><div class="cards">{cards}</div><p>{coverage}</p><p>1x128은 실제 이동 갱신이 늘고 이동 간격 p99 상한이 감소했다. 4x32는 갱신 수가 감소했고, 세 조건의 송신 큐 표본 최고는 증가했다. CPU 감소만으로 처리량 개선을 주장하지 않는다.</p><p class="muted">비교 전에도 Cell·dirty·중복 쌍 제거와 연결 종료 결함 수정이 적용되어 있다. 후보 목록 복사와 반복 사용자 조회를 제거한 후속 변경만 비교한다.</p></section>
<section id="cause"><h2>2. 분석한 원인</h2><p>Cell 검색 후에도 유저별 후보 합집합과 socket→client 조회가 반복되었다. 이전에도 실제 거리 판정은 각 쌍에 한 번이었다.</p>{before_svg}<div class="table"><table><tr><th>128명 모두 같은 셀·전원 dirty 예시</th><th>이전</th><th>현재</th></tr><tr><td>개인별 후보 합집합</td><td>128회 구성</td><td>없음 · Cell 구간 직접 순회</td></tr><tr><td>실제 가시 쌍 판정</td><td>8,128쌍</td><td>8,128쌍 · 유지</td></tr><tr><td>이전 시야·이동 발행의 사용자 조회</td><td>socket으로 전역 map 조회</td><td>개인 시야에 저장한 참조</td></tr><tr><td>밀집 방송 수신 대상</td><td>본인 포함 최대16,384</td><td>동일 · 이번 범위에서 줄이지 않음</td></tr></table></div><p class="muted">위 표는 완전히 연결된 상태의 계산 예시다. 실제 실행의 batch 크기·송신 병합량과 다르다.</p></section>
<section id="solution"><h2>3. 해결 방식</h2>{partition_svg}<p>D는 dirty, S는 비dirty다. S도 입력 처리에서 위치를 적분했을 수 있어 실제 좌표·Cell 소속은 즉시 갱신한다. 다른 Cell의 D-D 쌍은 좌표 순서 한 방향으로만 평가한다.</p>{flow_svg}<p>개인 시야는 유지한다. 새 주변 셀 밖의 옛 관찰자를 먼저 정리하고, 가까운 후보에는 Y축을 포함한 실제 거리30과 가시 상태를 적용한다.</p><details><summary>핵심 흐름 · 개념 코드와 수명 계약</summary><pre>// 개념 코드: 실제 구현은 ProcessPairs / FlushVisibility
partitionDirtyMembers();
retireOldViewsOutsideNeighborCells();
forEachDirtyCellPair(updateExactVisibility);
forEachDirtyPlayer(publishMovement);</pre><p>GetView는 socket→CClient*의 const map 참조다. CClient는 서버 수명 동안 유지되며, 채널 전환/Reset 전에 양쪽 시야를 지운다. 참조는 채널 직렬 작업 또는 전역 배타 구간에서만 사용한다. 시야 반영 전 이동 발행과 slot 재사용 후 옛 참조 사용을 방지한다.</p><p><a href="../diagrams/lobby-cell-process/README.md">선택 이유·대안의 한계·예외 계약</a> · <a href="../diagrams/lobby-cell-process/process.html">확대 가능한 Archify 흐름도</a></p></details></section>
<section id="measurement"><h2>4. 실제 측정</h2><p>Windows x64 Release · LOCAL_TEST/DB off · worker4 · 5초 warmup/20초 측정 · 250ms 이동 입력 · 조건별 교대5페어. 동일 도구/자산·seed·입장 분포, 실행마다 재시작. 기본 비교는 TickProfile OFF.</p><div class="table"><table><tr><th>채널×인원</th><th>반복</th><th>CPU % ↓</th><th>패킷 대기 p99 ms ↓</th><th>이동 간격 p99 ms ↓</th></tr>{table(('cpu_percent','packet_p99','gap_p99'))}</table></div><img src="data:image/png;base64,{base64.b64encode(graph).decode()}" alt="실제 반복 측정 중앙값과 최소 최대 범위"><div class="table"><table><tr><th>채널×인원</th><th>반복</th><th>이동 갱신/s</th><th>native 프레임/s</th><th>송신 큐 표본 최고</th><th>메모리 MiB</th></tr>{table(('movement_updates_per_s','send_frames_per_s','send_queue_peak','private_mib'))}</table></div><p class="muted">표는 실행별 중앙값, 그래프 오차막대는 최소~최대다. CPU는 전체 논리 코어 정규화 %, p99는 histogram bucket 상한이며 네트워크 RTT가 아니다. 고정 입력이어도 실제 수행 갱신/병합량은 달라진다. 실측 범위의 중첩과 페어별 편차가 있어 작은 CPU 차이를 보편적인 성능 향상으로 확정하지 않는다. 로그인 주변 밀집 부하이며 공간 분산·최대 동접 검사가 아니다.</p><details><summary>세부 프로파일·식별값·재현 근거</summary>{profile_html}{io_html}<p>{supplement_link}</p><table><tr><th>버전</th><th>Lobby EXE SHA-256</th></tr>{hashes}</table><p><a href="../../{evidence.as_posix()}/analysis.json">수치 집계 JSON</a> · <a href="../../{args.results.as_posix()}/summary.json">실행별 원시 요약</a> · <a href="../../{args.results.as_posix()}/metadata.json">조건·소스/도구/자산 hash</a></p><pre>python scripts/Measure-LobbyMovementLoad.py compare --before {evidence.as_posix()}/before --after {evidence.as_posix()}/after --output NEW_OUTPUT --distributions 4x32 1x128 4x64 --repeats 5</pre></details><p>Debug/Release 단위 검사 각231,068개 및 패킷 ABI110종/106상수 통과. 실제 서버 시야4·이동3·채널11종은 두 구성에서 통과했고 종료 pending/sockets/leased=0을 확인했다. Python54검사 통과. 성능 실행의 실패·생성기 제한은 위 분모에 포함한다.</p></section>
<section id="followup"><h2>5. 추가 대응 요소</h2><table><tr><th>항목</th><th>영향·상태</th><th>다음 대응</th></tr><tr><td>밀집 시 이동 방송</td><td>가시 쌍·수신 대상 O(N²) 유지</td><td>관심 영역의 갱신 빈도·수신자별 송신 처리 비용을 별도 검토</td></tr><tr><td>CPU와 실제 갱신량 차이</td><td>덜 처리해서 CPU가 낮아진 것인지 함께 확인 필요</td><td>표의 갱신/s·간격·송신량으로 평가, 단독 CPU 수치로 결론 금지</td></tr><tr><td>텔레메트리 파일 교체 실패</td><td>최초256명 기준 실행에서 GameServer 표본 약4초 stale, 성능 비교 제외</td><td>실패 페어 보존·같은 조건 재측정. Windows 오류 코드·교체 재시도/읽기 공유 모드 후속 조사</td></tr><tr><td>관찰자 참조 수명</td><td>현재 서버 수명·채널 소유권에 의존</td><td>CClient 개별 해제 구조 변경 시 재설계</td></tr><tr><td>검증 범위</td><td>분산 위치·장시간·운영 DB·GUI 전체·race detector 미검증</td><td>현재 결과를 해당 환경으로 확대하지 않음</td></tr></table><p class="muted">HTML/SVG/수치·링크와 독립 PNG는 검사했다. 기존 파일 접근 정책 차단을 우회하지 않아 전체 HTML의 브라우저 배치/상호작용 검수는 미수행이다. Archify의 고정 Viewer UI는 영어다.</p></section></main></body></html>'''
    output.write_text(page,encoding='utf-8')
    md=f'''# 로비 Cell 쌍 처리 개선 · 근거

{conclusion}

- {coverage}
- [HTML 보고서](LOBBY_CELL_PROCESS.html), [설계 이유](../diagrams/lobby-cell-process/README.md)
- 원시 자료: `{evidence.as_posix()}` (Git 제외)
- 비교: 최초 Cell + 연결 종료 수정 → 셀 쌍 직접 순회 + 관찰자 참조 재사용
- 정확한 거리/시간/wire·동시성 경계 유지. 기존 관찰자 순회와 밀집 방송은 남는다.

| 조건 | CPU % | 패킷 대기 p99 ms | 이동 간격 p99 ms | 이동 갱신/s | native 프레임/s |
|---|---|---|---|---|---|
'''+''.join('| '+d+' | '+' | '.join(metrics.pair(groups,d,k) for k in ('cpu_percent','packet_p99','gap_p99','movement_updates_per_s','send_frames_per_s'))+' |\n' for d in groups)+'''
표는 실행별 중앙값이다. p99는 bucket 상한. 실제 갱신량은 고정되지 않으므로 CPU 단독 절감률을 처리 효율/최대 동접으로 해석하지 않는다. 원시 JSON에는 실패와 생성기 제한도 남는다.

재생성: `.runtime/report-venv/Scripts/python.exe scripts/Build-LobbyCellProcessReport.py --results artifacts/logs/lobby-cell-process-20261023/comparison --supplement artifacts/logs/lobby-cell-process-20261023/comparison-4x64-retry --profile artifacts/logs/lobby-cell-process-20261023/profile`

정적 HTML/SVG/수치·링크/독립 PNG를 검사하되 전체 HTML 브라우저 검수는 기존 정책 차단으로 미수행이다. 회귀 로그·소스/EXE hash·검증 manifest는 위 근거 디렉터리에 보존한다. 새 빌드 경고는 빌드 로그에서 구분하며 운영 DB·전체 GUI·장시간·race detector를 검증했다고 주장하지 않는다.
'''
    output.with_suffix('.md').write_text(md,encoding='utf-8')
    print(json.dumps({'output':str(output),'sha256':hashlib.sha256(output.read_bytes()).hexdigest(),'runs':len(rows),'failures':failures,'measurement_failures':measurement_failures,'generator_limits':limited,'cpu_changes_percent':changes},ensure_ascii=False))


if __name__ == '__main__':
    main()
