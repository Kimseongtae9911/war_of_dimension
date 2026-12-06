"""Cell 직전/이후 교대 실측과 별도 I/O 원인 진단을 기존 HTML 보고서에 반영한다."""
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
source = importlib.util.spec_from_file_location('initial_report', ROOT / 'scripts/Build-LobbyMovementLoadReport.py')
initial = importlib.util.module_from_spec(source)
source.loader.exec_module(initial)


def read(path):
    return json.loads(path.read_text(encoding='utf-8-sig'))


def describe(rows, field):
    if field == 'tick_delay_p99_ms':
        values = [r['servers']['LobbyServer']['tick_delay_us']['p99_us_upper'] / 1000 for r in rows if r['servers']['LobbyServer']['tick_delay_us'].get('p99_us_upper') is not None]
    else:
        values = initial.numbers(rows, field)
    return None if not values else {'median': statistics.median(values), 'min': min(values), 'max': max(values), 'n': len(values)}


def metric(groups, dist, field, digits=2):
    return ' → '.join(initial.fmt(initial.median(groups[dist][stage], field), digits) for stage in ('before', 'after'))


def diagnose(folder):
    cases = []
    for name in ('one-leave', 'bulk-close'):
        result = read(folder / name / 'result.json')
        assert result['ok']
        assert sum(row['count'] for row in result['counts']) == result['io_errors_delta']
        result['final'] = read(folder / name / 'lab/metrics/LobbyServer.json')
        cases.append(result)
    return cases


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--results', type=Path, required=True)
    parser.add_argument('--diagnostics', type=Path, required=True)
    parser.add_argument('--output', type=Path, default=ROOT / 'docs/development/LOBBY_MOVEMENT_LOAD.html')
    args = parser.parse_args()
    args.results = args.results.resolve()
    args.diagnostics = args.diagnostics.resolve()
    raw = read(args.results / 'summary.json')
    rows = raw['runs']
    metadata = read(args.results / 'metadata.json')
    assert metadata['manifests']['before']['assets'] == metadata['manifests']['after']['assets']
    trials = defaultdict(dict)
    for row in rows:
        trial = trials[(row['distribution'], row['repeat'])]
        assert row['stage'] not in trial
        trial[row['stage']] = row
    groups, comparable = {}, []
    for (dist, _), trial in trials.items():
        if set(trial) == {'before', 'after'} and all(r['ok'] and not r.get('generator_limit') for r in trial.values()):
            group = groups.setdefault(dist, {'before': [], 'after': []})
            for stage in ('before', 'after'):
                group[stage].append(trial[stage])
                comparable.append(trial[stage])
    assert groups
    diagnostics = diagnose(args.diagnostics)
    bulk = next(case for case in diagnostics if case['mode'] == 'bulk-close')
    live = next(case for case in diagnostics if case['mode'] == 'one-leave')
    fixed_cases = diagnose(args.diagnostics / 'fixed')
    fixed_bulk = next(case for case in fixed_cases if case['mode'] == 'bulk-close')
    bad_sends = lambda case: sum(row['count'] for row in case['counts'] if row['code'] == 10057 and row['operation'] == 'send' and row['frame_type'] == case['remove_packet_type'])
    rejected = fixed_bulk['snapshots'][-1]['snapshot']['send_queue']['rejected_ended'] - fixed_bulk['snapshots'][0]['snapshot']['send_queue']['rejected_ended']
    total = len(rows)
    failures = sum(not r['ok'] for r in rows)
    limited = sum(bool(r.get('generator_limit')) for r in rows)
    graph = initial.draw(groups)
    analysis = {dist: {field: {stage: describe(group[stage], field) for stage in ('before', 'after')}
                      for field in ('cpu_percent', 'packet_p99', 'gap_p99', 'tick_delay_p99_ms', 'movement_updates_per_s', 'send_frames_per_s', 'send_queue_peak', 'private_mib', 'packets_per_s', 'jobs_per_s', 'coalesced_per_s', 'observer')}
                for dist, group in groups.items()}
    conclusion = 'Cell 배치의 CPU 절감은 확인되지 않았다. 지연·실제 갱신량과 증가한 CPU·송신 비용을 함께 판단해야 한다.'
    main_table = ''.join(f'<tr><td>{dist}</td><td>{len(group["before"])}쌍</td><td>{metric(groups,dist,"cpu_percent")}</td><td>{metric(groups,dist,"packet_p99",3)}</td><td>{metric(groups,dist,"gap_p99",3)}</td><td>{metric(groups,dist,"send_queue_peak",0)}</td></tr>' for dist, group in groups.items())
    traffic_table = ''.join(f'<tr><td>{dist}</td><td>{metric(groups,dist,"packets_per_s",1)}</td><td>{metric(groups,dist,"movement_updates_per_s",1)}</td><td>{metric(groups,dist,"send_frames_per_s",1)}</td><td>{metric(groups,dist,"private_mib",1)}</td></tr>' for dist in groups)
    error_table = ''.join(f'<tr><td>{label} · {case["mode"]}</td><td>{case["clients"]}</td><td>{case["io_errors_delta"]:,}</td><td>{case.get("live_observers_removed") if case.get("live_observers_removed") is not None else "동시 종료"}</td></tr>' for label, case in [*[("수정 전", c) for c in diagnostics], *[("수정 후", c) for c in fixed_cases]])
    error_detail = ''.join(f'<tr><td>{row["code"]}</td><td>{html.escape(row["operation"])}</td><td>{html.escape(row["origin"])}</td><td>{row["frame_type"]}</td><td>{row["count"]:,}</td></tr>' for row in bulk['counts'])
    provenance = 'Cell 전(before)은 시야 락 제거까지 반영한 보존 EXE, 후(after)는 Cell+dirty 배치 EXE다. 기존 초기 송신 개선 전후 수치와 별개다.'
    stopped = raw.get('stop_reason')
    missing = ' / '.join(f'{dist}: {len(groups.get(dist,{}).get("before",[]))}/5쌍' for dist in ('4x32','1x128','4x64'))
    caution = f'요청 30회 중 실행 {total}회 · 기능/종료 실패 {failures}회 · 생성기 한계 {limited}회 · 유효 비교 {len(comparable)}회. {missing}.'
    if stopped:
        caution += ' 중단 사유: ' + stopped
    cpu_increased = [dist for dist in groups if initial.median(groups[dist]['after'],'cpu_percent') > initial.median(groups[dist]['before'],'cpu_percent')]
    if not cpu_increased:
        conclusion = 'Cell 전후 결과를 실제 갱신량·지연·CPU와 함께 비교했다. 동접 한계나 개별 Cell 최적화의 독립 기여도로 확대하지 않는다.'
    css = '''body{margin:0;background:#edf2f7;color:#1d3349;font:16px/1.65 "Segoe UI","Malgun Gothic",sans-serif}main{max-width:1160px;margin:auto;padding:32px 24px}h1{font-size:30px;margin:0 0 15px}h2{font-size:23px;margin:0 0 12px}section{background:white;border:1px solid #d9e2eb;border-radius:15px;padding:24px;margin:20px 0}p{margin:10px 0}.cards,.compare{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:16px}.card{background:#f0f5f9;padding:17px;border-radius:12px}.card strong{display:block;font-size:24px;color:#174e6e;margin:7px 0}.muted{color:#52657a;font-size:14px}pre{white-space:pre-wrap;overflow-wrap:anywhere;font:14px/1.7 Consolas,monospace;background:#f0f5f9;padding:16px;border-radius:10px}table{border-collapse:collapse;width:100%;font-size:14px}td,th{text-align:left;padding:10px 8px;border-bottom:1px solid #dce4ed}img{display:block;max-width:100%;height:auto;margin:20px auto}a{color:#11688e}.table{overflow-x:auto}.cost{color:#9b3d20}code{overflow-wrap:anywhere}@media(max-width:750px){main{padding:20px 12px}.cards,.compare{grid-template-columns:1fr}section{padding:18px}h1{font-size:25px}}'''
    first = next(iter(groups))
    page = f'''<!doctype html><html lang="ko"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>로비 Cell 전후 성능과 I/O 정리 분석</title><style>{css}</style></head><body><main>
<h1>로비 Cell 전후 성능과 I/O 정리 분석</h1>
<section id="result"><h2>1. 결과</h2><p><strong>{conclusion}</strong></p><div class="cards"><div class="card">{first} · CPU 중앙값<strong>{metric(groups,first,'cpu_percent')}%</strong>전체 논리 코어 정규화 · 전 → 후</div><div class="card">종료된 연결의 REMOVE 송신 실패<strong>{bad_sends(bulk):,} → {bad_sends(fixed_bulk):,}건</strong>별도 진단 · 10057 / 제출 실패 · 수정 전 → 후</div></div>
<p class="cost">CPU가 증가한 조건: {', '.join(cpu_increased) or '없음'}. 송신 큐 표본 최고도 세 조건 모두 증가했다. 실제 갱신/전송량 차이와 함께 본다.</p><p class="muted">{provenance}</p><p class="muted">{caution}</p><div class="table"><table><thead><tr><th>채널×명</th><th>비교</th><th>CPU %</th><th>패킷 대기 p99 ms</th><th>이동 간격 p99 ms</th><th>송신 큐 표본 최고</th></tr></thead><tbody>{main_table}</tbody></table></div></section>
<section id="cause"><h2>2. 분석한 원인</h2><div class="compare"><div><strong>밀집 구간의 Cell 비용</strong><pre>기존: 이동 유저마다 채널 전체 조회
Cell: dirty 등록 → 채널 flush 추가
      셀 후보 + 기존 시야 합치기
      쌍 판정 → 실제 상태 방송</pre><p>모두 가까우면 Cell 후보가 거의 줄지 않는다. 큐·후보 합치기 비용이 생기며 실제 갱신 수가 증가하면 송신 부하도 커진다. 이 항목들의 독립 CPU 기여도는 분리하지 않았다.</p></div><div><strong>정리 오류의 발생·확대 경로</strong><pre>DisconnectEx 완료 · 핸들 재사용 대기
  → m_disconnecting=false
  → 뒤늦은 REMOVE가 Send 검사 통과
  → WSASend 즉시 실패(10057)
  → 실패 context마다 io_errors 증가</pre><p>재현 1,952건 중 1,950건이 REMOVE의 즉시 송신 실패였다. 전송 중 상태가 해제돼도 연결이 끝났다는 상태가 남지 않던 결함이다. 취소·배치 확대도 가능한 집계 단위지만 이번 주원인은 아니었다.</p></div></div><p class="muted">과거 1,955건은 원인별 기록이 없어 소급 분류하지 않는다. 별도 재현에서 코드를 분류하고 종료 상태 차단 전후를 대조했다.</p></section>
<section id="solution"><h2>3. 구현·관측 방식</h2><div class="compare"><div><strong>Cell 배치 · 현재 적용</strong><pre>XZ Cell 30 / 주변 8셀 후보
이전 개인 시야와 합집합
두 dirty 유저의 쌍은 한 번 판정
3D 거리 ≤ 30 / ADD·REMOVE 먼저
입력 ACK·최종 정지·IOCP 수명 유지</pre></div><div><strong>I/O 원인별 계측 · 후속 진단</strong><pre>code + operation + origin
frame_type / teardown / service_stopping
개별 완료 수·첫/마지막 발생 시각
연결 종료 표식을 재사용 성공까지 유지
종료 소켓은 OS 호출 전에 거부
기존 io_errors·별도 거부 계수 유지</pre></div></div><p>성능 비교 중 소스/도구를 고정했다. 오류 계측과 종료 소켓 송신 차단은 그 뒤 별도 빌드에 추가했다. 아래 CPU 표는 이 두 변경 이전이며, 최종 빌드의 독립 오버헤드를 다시 측정한 결과가 아니다.</p><p><a href="../diagrams/lobby-movement-load/README.md">Cell 설계 이유·수명 계약</a> · <a href="../diagrams/lobby-io-cleanup/README.md">정리 오류 흐름과 계측 계약</a></p></section>
<section id="measurement"><h2>4. 실제 측정</h2><p>Ryzen 5 7500F · 6코어/12스레드 · Windows · Release x64 · LOCAL_TEST · DB 없음 · worker4 · 5초 워밍업/20초 측정 · 250ms 입력 · 같은 도구/자산/seed · 매회 재시작·전후 순서 교대. 막대는 실행별 중앙값, 오차선은 최소~최대다. p99는 histogram bucket 상한이며 RTT가 아니다.</p><img alt="Cell 전후 서버 CPU·대기·갱신 간격·발행 프레임·송신 큐·관측기 CPU 비교" src="data:image/png;base64,{base64.b64encode(graph).decode()}"><div class="table"><table><thead><tr><th>채널×명</th><th>입력 처리/s</th><th>실제 이동 갱신/s</th><th>발행 frames/s</th><th>private MiB 표본 최고</th></tr></thead><tbody>{traffic_table}</tbody></table></div><p class="muted">갱신은 서버 실제 실행 간격에 따라 적분된다. 고정 입력 비교이며 동일한 시뮬레이션 작업량의 최대 처리량 비교가 아니다. Cell의 전체 슬롯 조회/쌍 판정 효과와 발행 증가를 구분한다.</p><h3>별도 원인 진단</h3><table><thead><tr><th>상황</th><th>참가자</th><th>관측 구간 오류 완료</th><th>살아 있는 관찰자의 REMOVE</th></tr></thead><tbody>{error_table}</tbody></table><div class="table"><table><thead><tr><th>오류 코드</th><th>연산</th><th>출처</th><th>packet type</th><th>완료 수</th></tr></thead><tbody>{error_detail}</tbody></table></div><p class="muted">수정 전 동시 종료의 분류다. 수정 후 10057 송신 실패는 {bad_sends(fixed_bulk)}건, 전체 관측 오류 완료는 {fixed_bulk["io_errors_delta"]}건이었다. 종료된 연결에 대한 {rejected:,}개 송신 요청을 OS 호출 전에 거부했다. 비동기 종료 순서에 따라 건수는 달라지므로 수정 전과 같은 개별 프레임이라는 뜻은 아니다.</p><p class="muted">10057은 미연결 소켓, 64는 네트워크 이름을 사용할 수 없다는 오류다. <a href="https://learn.microsoft.com/en-us/windows/win32/winsock/windows-sockets-error-codes-2">Winsock 오류 정의</a> · <a href="https://learn.microsoft.com/en-us/windows/win32/debug/system-error-codes--0-499-">Win32 64 정의</a> · <a href="https://learn.microsoft.com/en-us/windows/win32/api/ioapiset/nf-ioapiset-cancelioex">취소도 실제 완료 결과로 구분</a>.</p><p class="muted">최종 수정 검증: Debug/Release 빌드·Core 각13,586검사·ABI110종/106상수, Python54검사, Release 실제 시야4·이동3·채널11·네트워크12종·boss4/5 매칭/로딩·초기화 실패4종 통과. 종료 자원0을 확인했다.</p></section>
<section id="followup"><h2>5. 추가 발견·대응 필요</h2><table><thead><tr><th>항목</th><th>영향·근거</th><th>다음 대응</th></tr></thead><tbody><tr><td>밀집 구간 CPU·송신량</td><td>128명에서는 갱신/송신량·CPU 증가, 256명에서는 갱신 감소</td><td>이동 적분·시야 갱신·상태 발행 주기 분리의 A/B 검토</td></tr><tr><td>Cell의 분산 배치 효과</td><td>이번 실서버 조건은 로그인 주변의 밀집 이동</td><td>검증된 지형 경로로 공간 분산한 별도 조건 측정</td></tr><tr><td>정리 중 오류 계수</td><td>종료된 연결을 재사용 대기 중에 연결 가능으로 간주하던 결함</td><td>종료 표식·송신 거부 추가 · 남은 수신 오류도 원인별 감시</td></tr><tr><td>검증 범위</td><td>최대 동접·장시간·운영 DB·GUI·추가 계측의 독립 비용 미검증</td><td>목적별 별도 검사</td></tr></tbody></table><p><a href="LOBBY_MOVEMENT_LOAD.md">모든 실행·정확한 수치·재현·검증 근거</a> · <a href="LOBBY_MOVEMENT_LOAD_INITIAL.html">이전 송신 개선 보고서</a></p><p class="muted">기존 file:// 브라우저 정책 차단을 우회하지 않아 전체 페이지의 실제 배치 검수는 미수행이다. 수치·그래프·HTML 구조·링크는 별도 검사한다.</p></section></main></body></html>'''
    args.output.parent.mkdir(parents=True, exist_ok=True)
    archive = args.output.with_name('LOBBY_MOVEMENT_LOAD_INITIAL.html')
    if not archive.exists() and args.output.exists():
        archive.write_bytes(args.output.read_bytes())
        original = args.output.with_suffix('.md')
        if original.exists():
            archive.with_suffix('.md').write_bytes(original.read_bytes())
    args.output.write_text(page, encoding='utf-8')
    (args.results.parent / 'cell-comparison-chart.png').write_bytes(graph)
    valid_keys = {(r['distribution'], r['repeat'], r['stage']) for r in comparable}
    report_rows = []
    for row in rows:
        in_pair = (row['distribution'], row['repeat'], row['stage']) in valid_keys
        report_rows.append(f'| {row["distribution"]} | {row["repeat"]} | {row["stage"]} | {in_pair} | {row["ok"]} | {row.get("generator_limit")} | {initial.fmt(initial.value(row,"cpu_percent"))} | {initial.fmt(initial.value(row,"packet_p99"),3)} | {row.get("nearby_stop_checks")} | {row.get("final_core",{}).get("io_errors")} |')
    details = []
    for dist, group in groups.items():
        for field in analysis[dist]:
            details.append(f'| {dist} | {field} | ' + ' | '.join('미수집' if (v := analysis[dist][field][stage]) is None else f'{v["median"]:.9g} [{v["min"]:.9g}, {v["max"]:.9g}] n={v["n"]}' for stage in ('before','after')) + ' |')
    error_rows = [f'| {row["code"]} | {row["operation"]} | {row["origin"]} | {row["frame_type"]} | {row["teardown"]} | {row["service_stopping"]} | {row["count"]} | {row["first_epoch_ms"]} | {row["last_epoch_ms"]} |' for row in bulk['counts']]
    manifest_text = json.dumps({stage: doc['executables'] for stage, doc in metadata['manifests'].items()}, ensure_ascii=False, indent=2)
    markdown = f'''# 로비 Cell 전후 실측·I/O 정리 원인 근거

[HTML 보고서](LOBBY_MOVEMENT_LOAD.html) · [이전 송신 개선 수치](LOBBY_MOVEMENT_LOAD_INITIAL.md) · [Cell 구현 이유](../diagrams/lobby-movement-load/README.md) · [I/O 계측/정리 흐름](../diagrams/lobby-io-cleanup/README.md)

## 1. 결과

{conclusion}

{provenance}

{caution}

## 2. 원인과 해석

Cell의 실제 CPU 비용은 후보 재사용·쌍 판정 감소만으로 결정되지 않는다. 전원 근거리인 이번 조건에서는 후보가 거의 줄지 않고 dirty 큐/셀 캐시/이전 시야 합치기 비용이 생긴다. 동시에 실제 갱신 수와 발행 프레임 수도 달라진다. 지연 감소·갱신 증가와 CPU 증가를 함께 표시하며, 특정 요소의 CPU 기여도를 분리했다고 주장하지 않는다. Cell 자체가 항상 느리거나 분산 배치에서도 항상 빠르다고 일반화하지 않는다.

정리 재현의 주원인은 완료된 DisconnectEx 소켓의 연결 상태 누락이다. `m_disconnecting`은 native 연산 완료 때 false가 되지만 핸들은 재사용용으로 유효하다. 기존 Send 검사는 이를 연결 가능한 상태로 오인해 REMOVE를 WSASend에 제출했고 10057로 즉시 실패했다. 코드·원인 계측·수정 후 대조와 실제 핸들 재수락 회귀로 확인했다.

관측 한계로는 `io_errors`가 오류 **개별 context 완료**를 세는 점도 있다. Disconnect/Close는 대기 중 Send를 ERROR_OPERATION_ABORTED로 완료시키고, native batch의 나머지도 개별 완료로 전달한다. 관찰자 정리의 REMOVE가 상대의 동시 종료와 겹치는지는 별도 계측의 frame_type/origin/시각으로 확인한다. 과거1,955건은 코드별 기록이 없어 소급 분류 불가다. 이번 재현의 실제 표를 근거로 원인을 설명한다. 모든 reset을 정상으로 분류하거나 기존 합계를 낮추지 않는다.

## 3. 구현·계측 계약

Cell은 채널 소유30크기 XZ 셀·주변8셀·최종3D≤30·이전 시야 합집합·dirty 쌍 한 번 판정이다. 추가 고정 타이머를 넣지 않고 채널 큐의 후속 flush 하나로 모은다. 상태 적분·입력 ACK·일반 패킷 경계·부분 Send·context 수명을 유지한다. 모든 유저가 가까우면 방송량 N²는 남는다.

I/O 분류는 성능 측정 종료 후 별도 진단 빌드에 추가했다. 새 `io_error_details`는 code/operation/origin/frame_type/teardown/service_stopping/count/first_epoch_ms/last_epoch_ms, 최대64조합과 overflow다. 오류 경로만 상세 집계하고 기존 `io_errors`는 유지한다. source origin은 native / submission / queued_cancel / batch_fanout / local_rule다. frame_type은 Send 길이 prefix가 맞는 공개 header byte만 읽고 수신 payload·이름·socket 식별자는 기록하지 않는다. teardown은 완료를 전달하는 시점의 로컬 상태로 원격 종료 시작 시각을 뜻하지 않는다.

수정은 `m_connectionEnded`를 Disconnect 시작에 설정하고 완료 뒤에도 유지한다. 새 Accept/Connect 성공 때만 해제하며, Send/Receive/중복 Disconnect는 그 전까지 거부한다. `send_queue.rejected_ended`는 기존 유효성 검사는 통과했지만 완료된 종료 연결이라 거부한 Send 수다. in-flight disconnect 때의 기존 거부는 여기에 포함하지 않는다. context의 완료/풀 반환과 wire는 유지한다.

두 EXE는 새 상세 계측과 종료 상태 수정 이전의 보존본이다. 새 계측의 독립 CPU 비용은 이 성능 표에 포함하지 않았다. 비교 중 코드/관측 도구/자산 hash를 매 실행 후 확인하고 이후 변경과 섞지 않았다.

## 4. 실제 측정

Release x64 LOCAL_TEST·DB off·worker4·headless·5초 warmup/20초 measure/250ms 입력·매회 재시작·seed1~5·전후 교대. CPU는 전체 논리 코어 정규화%, 지연은 각 실행 histogram p99 bucket 상한ms, peak는 reporter 표본 최고이며 절대 최고가 아니다. 표는 실행별 중앙값[최소,최대]이며 percentile 자체를 합성한 전체 percentile이 아니다. 실제 집계 구간은 reporter uptime 차분으로20초와 약간 다를 수 있다.

실측 호스트는 AMD Ryzen 5 7500F 6코어/12논리 프로세서·Windows다. `cpu.json`과 metadata의 platform을 보존했다. 전원 계획은 측정 후 관측만 보존했으며 전체 구간 고정을 증명하지 않는다. 외부 부하 발생기로 분리한 결과가 아니다.

실제 동작 분포·입력 처리·final stop/nearby·3개 clean reporter 표본·종료 자원을 검사한다. 생성기 p99>250ms 또는 한 코어90% 이상이면 중단하며 실패/미실행을 숨기지 않는다. 같은 PC의 생성기/관측기 영향을 완전히 분리한 최대 처리량 측정이 아니다. 동일 입력/seed라도 시간 적분 때문에 실제 좌표·최종 근거리 쌍·발행량은 다를 수 있다.

| 조건 | 지표 | before 중앙값 [최소,최대] | after 중앙값 [최소,최대] |
|---|---|---|---|
{chr(10).join(details)}

| 조건 | seed | stage | 유효 페어 | 기능/종료 | 생성기 한계 | CPU % | 패킷 p99 ms | 주변 정지 대조 | 최종 raw io_errors |
|---|---|---|---|---|---|---|---|---|---|
{chr(10).join(report_rows)}

원시 실행/실패/phase/자산/도구/source snapshot은 Git 제외 `{args.results.relative_to(ROOT)}`에 보존했다. before의 보존 EXE와 변경 전 원본 파일은 시야 락 제거 단계 fingerprint로 검증했다. 테스트/프로젝트의 Cell 전용 선언만 제거해 snapshot을 복원했고 해당 변경은 서버 성능 로직이 아니다. 원래 전체 Git diff를 재구성했다고 주장하지 않는다.

```json
{manifest_text}
```

재현:

```powershell
python scripts/Measure-LobbyMovementLoad.py compare --before artifacts/logs/lobby-cell-comparison-20261022/before --after artifacts/logs/lobby-cell-comparison-20261022/after --output <새 결과 폴더> --distributions 4x32 1x128 4x64 --repeats 5
python scripts/Build-LobbyCellReport.py --results artifacts/logs/lobby-cell-comparison-20261022/comparison --diagnostics artifacts/logs/lobby-cell-comparison-20261022/diagnostics
```

### 별도 I/O 원인 재현

one-leave: 참가자{live['clients']}명, 살아 있는 관찰자{live.get('live_observers_removed')}명 REMOVE 검증, 해당 구간 오류 완료{live['io_errors_delta']}건.

bulk-close: 참가자{bulk['clients']}명, 수정 전 오류 완료{bulk['io_errors_delta']}건(10057 Send/REMOVE={bad_sends(bulk)}), 수정 후 오류 완료{fixed_bulk['io_errors_delta']}건(10057 Send/REMOVE={bad_sends(fixed_bulk)}), 종료 연결 Send 사전 거부{rejected}건. 원본 pre/post snapshot과 클라이언트 종료 시작 시각은 `{args.diagnostics.relative_to(ROOT)}`의 각 result.json에 있다. 이 진단 빌드는 Cell A/B 성능 수치에 합산하지 않는다.

비동기 종료 순서에 따라 발생 수가 달라지므로 사전 거부{rejected}개와 수정 전 실패{bad_sends(bulk)}개가 같은 개별 프레임이라는 뜻은 아니다. 전후 one-leave는 모두7명의 살아 있는 관찰자가 REMOVE를 받고 오류0이었다.

| code | operation | origin | frame_type | teardown | service_stopping | count | first_epoch_ms | last_epoch_ms |
|---|---|---|---|---|---|---|---|---|
{chr(10).join(error_rows)}

오류 의미의 공식 근거: [Microsoft CancelIoEx](https://learn.microsoft.com/en-us/windows/win32/api/ioapiset/nf-ioapiset-cancelioex), [Winsock 오류 정의](https://learn.microsoft.com/en-us/windows/win32/winsock/windows-sockets-error-codes-2), [Win32 64 정의](https://learn.microsoft.com/en-us/windows/win32/debug/system-error-codes--0-499-). 취소 요청은 완료가 아니며 취소·성공·다른 실패를 실제 완료 결과로 구분한다.

재현은 DB 없는 실제 서버를 시작한 뒤 `python tools/server_lab/tests/lobby_cleanup.py --mode one-leave --output <결과 경로>` 또는 `--mode bulk-close`로 실행한다. 상세 계측이 없는 서버를0으로 처리하지 않고 실패한다. worker4·4채널×32명 bulk-close,8명 one-leave에서3개 clean reporter 표본을 확인한 후 종료한다. 두 단계 EXE의 실제 진단 로그·서버 최종 raw·원본 snapshot을 보존했다.

### 최종 수정 빌드와 회귀

- Debug/Release 서버 빌드·Core 각각13,586검사·Protocol ABI110종/106상수 PASS. 종료 후 소켓 재수락·송수신, 오류 원인 구분·64조합 상한과 overflow·기존 개별 완료 합계 보존을 포함한다.
- Release 실제 TCP 시야4종·이동3종·채널11종, 네트워크12종·boss4/5 매칭/로딩·초기화 실패4종 PASS. 관련 실행 모두 pending/sockets/leased=0이다.
- Python54검사·정적 에이전트 환경230소스 PASS. 로그는 상위 경로의 final-*와 checks-*.json에 보존했다.
- 새 재사용 회귀의 최초 구성은 상대 소켓을 열린 채 DisconnectEx 완료를 기다려30초 timeout이었다. 실제 로비 종료 순서대로 상대 Close를 먼저 수행하도록 테스트를 고쳤고 기존 제한시간에서 통과했다. 임시 추적은 제거했다. 런타임 timeout을 완화하거나 실패를 성능 표에서 제외한 것이 아니다.
- 이번 증분 빌드 로그에 새 경고가 없지만, 기존 프로젝트/외부 코드 경고를 모두 해소했다고 주장하지 않는다. Debug 실제 서버 기능 회귀는 앞선 Cell 단계 이력이며, 최종 종료 상태 수정은 Debug Core와 Release 실제 TCP로 확인했다.

Cell 후(after)의 visibility_delta는 배치/dirty 처리/셀 주변 조회/후보 방문/쌍 평가의 측정 구간 누적 차분이며 각 report.json에 보존했다. before에는 이 키가 없으며0으로 보정하지 않는다. 실제 tick_delay_p99_ms는15ms 목표 대비 초과 분포이고 gap_p99는 갱신 간격이다. 개별 클라이언트의 상태 도착 지연이나 별도 flush 대기는 직접 계측하지 않았으므로 tick 지연을 종단 응답 지연으로 해석하지 않는다.

## 5. 추가 발견·검증 제한

밀집 구간의 CPU/발행 증가, 큰 송신 묶음의 공정성·큐 상한, 적분/관측/발행 주기 분리, 분산 위치의 별도 실제 서버 조건을 후속 검토한다. 현재 측정만으로 Cell rollback/채택을 자동 실행하지 않는다. 최대 동접·장시간·GUI·운영 DB·클라이언트 보간 품질·원인 계측의 독립 오버헤드는 미검증이다.

Cell의 TickProfile.lobby_view는 독립 flush Frame이므로 이전 Move 안의 total frame 수와 귀속을 섞지 않는다. 본 비교는 profile OFF다. 추가 profile 진단이 있으면 별도 조건으로 기록한다.

기존 file:// 접근 정책 차단을 우회하지 않아 최신 HTML/구조도의 전체 브라우저 배치 검수는 미수행이다. 그림/수치/단위/로컬 링크/HTML 구조는 별도 정적 검사한다. 커밋/push는 요청받지 않았다.
'''
    args.output.with_suffix('.md').write_text(markdown, encoding='utf-8')
    write_to = args.results.parent / 'cell-report-analysis.json'
    write_to.write_text(json.dumps({'runs': total, 'comparable_runs': len(comparable), 'failures': failures, 'generator_limits': limited, 'groups': analysis, 'diagnostics': [{k:v for k,v in case.items() if k not in ('snapshots','final')} for case in diagnostics], 'fixed_diagnostics': [{k:v for k,v in case.items() if k not in ('snapshots','final')} for case in fixed_cases], 'rejected_ended': rejected, 'html_sha256': hashlib.sha256(page.encode()).hexdigest()},ensure_ascii=False,indent=2)+'\n',encoding='utf-8')
    print(json.dumps({'output':str(args.output),'runs':total,'comparable':len(comparable),'failures':failures,'generator_limits':limited},ensure_ascii=False))


if __name__ == '__main__':
    main()
